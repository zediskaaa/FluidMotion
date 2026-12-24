#include "Timeline.h"
#include "Theme.h"
#include "ThreadPool.h"
#include "VideoReader.h"

#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

using namespace fm;

// ---------------------------------------------------------------- ThumbnailLoader

ThumbnailLoader::ThumbnailLoader(QObject* parent) : QObject(parent) { m_thread = std::thread([this] { run(); }); }

ThumbnailLoader::~ThumbnailLoader() {
    {
        std::lock_guard lock(m_mutex);
        m_quit = m_interrupt = true;
    }
    m_wake.notify_one();
    m_thread.join();
}

void ThumbnailLoader::request(const QString& path, QSize size, std::vector<qint64> times, bool exact) {
    {
        std::lock_guard lock(m_mutex);
        m_request = Request{ path, size, std::move(times), exact };
        m_interrupt = true;
    }
    m_wake.notify_one();
}

void ThumbnailLoader::run() {
    lowerCurrentThreadPriority();
    std::unique_ptr<VideoReader> reader;
    QString openPath;
    QSize openSize;
    bool openExact = false;
    for (;;) {
        Request r;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this] { return m_quit || m_request; });
            if (m_quit) return;
            r = std::move(*m_request);
            m_request.reset();
            m_interrupt = false;
        }
        try {
            if (!reader || openPath != r.path || openSize != r.size || openExact != r.exact) {
                reader.reset();
                openPath = r.path;
                openSize = r.size;
                openExact = r.exact;
                if (r.path.isEmpty()) continue;
                VideoReaderOptions o;
                o.width = r.size.width();
                o.height = r.size.height();
                o.hardware = false;
                o.forceEightBit420 = true;
                o.keyframesOnly = !r.exact;
                o.threads = 4;
                reader = std::make_unique<VideoReader>(r.path, o);
            }
            FramePtr frame;
            SwsPtr sws;
            for (const qint64 ms : r.times) {
                if (m_interrupt) break;
                const double t = ms / 1000.0;
                if (r.exact && frame && t >= frame->pts && t - frame->pts < 3) {
                    while (!m_interrupt && frame->pts < t - 0.02) {
                        auto following = reader->next();
                        if (!following) break;
                        frame = following;
                    }
                } else {
                    reader->seek(t);
                    if (auto f = reader->next()) frame = f;
                }
                if (!frame || m_interrupt) continue;
                QImage image(frame->width, frame->height, QImage::Format_RGB32);
                if (!sws) sws.reset(sws_getContext(frame->width, frame->height, frame->layout.avFormat(), frame->width, frame->height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr));
                if (!sws) break;
                const uint8_t* data[4] = { frame->plane[0].data, frame->plane[1].data, frame->plane[2].data, nullptr };
                const int stride[4] = { int(frame->plane[0].step), int(frame->plane[1].step), int(frame->plane[2].step), 0 };
                uint8_t* out[4] = { image.bits(), nullptr, nullptr, nullptr };
                const int outStride[4] = { int(image.bytesPerLine()), 0, 0, 0 };
                sws_scale(sws.get(), data, stride, 0, frame->height, out, outStride);
                emit loaded(r.path, ms, image);
            }
        } catch (const std::exception&) {
            reader.reset();   // the preview reports unreadable files, thumbnails stay blank
        }
    }
}

// ---------------------------------------------------------------- Timeline

namespace {
constexpr double kMargin = 14, kRuler = 22, kHandle = 9, kStrip = 98, kMinGap = 0.02;
constexpr int kMaxCached = 600;
}

Timeline::Timeline(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(tr("Timeline"));
    connect(&m_loader, &ThumbnailLoader::loaded, this, [this](const QString& path, qint64 time, const QImage& image) {
        if (path != m_info.path) return;
        if (m_thumbnails.size() > kMaxCached) m_thumbnails.clear();
        m_thumbnails[time] = image;
        update();
    });
}

void Timeline::setSource(const MediaInfo& info) {
    m_info = info;
    m_thumbnails.clear();
    m_in = m_position = 0;
    m_out = info.duration;
    m_viewStart = 0;
    m_viewSpan = std::max(info.duration, 0.05);
    m_point = m_part = -1;
    requestThumbnails();
    update();
}

void Timeline::clear() {
    m_info = {};
    m_thumbnails.clear();
    m_loader.request({}, {}, {}, false);
    update();
}

QRectF Timeline::strip() const { return { kMargin, kRuler, width() - 2 * kMargin, kStrip }; }
QRectF Timeline::graph() const { return { kMargin, kRuler + kStrip + 10, width() - 2 * kMargin, height() - kRuler - kStrip - 18 }; }
double Timeline::xAt(double t) const { return strip().left() + (t - m_viewStart) / m_viewSpan * strip().width(); }
double Timeline::timeAt(double x) const { return std::clamp(m_viewStart + (x - strip().left()) / strip().width() * m_viewSpan, 0.0, m_info.duration); }
double Timeline::minimumTrim() const { return std::min(m_info.duration, std::max(0.05, 2 / std::max(m_info.frameRate, 1.0))); }

// The speed axis is logarithmic, so 0.05x to 0.1x gets as much room as 0.5x to 1x.
double Timeline::yForSpeed(double speed) const {
    const double f = std::log(speed / TimeMap::kMinSpeed) / std::log(TimeMap::kMaxSpeed / TimeMap::kMinSpeed);
    return graph().bottom() - 12 - f * (graph().height() - 24);
}
double Timeline::speedForY(double y) const {
    const double f = std::clamp((graph().bottom() - 12 - y) / (graph().height() - 24), 0.0, 1.0);
    return TimeMap::kMinSpeed * std::pow(TimeMap::kMaxSpeed / TimeMap::kMinSpeed, f);
}

void Timeline::setPosition(double seconds) {
    m_position = seconds;
    // Follow the playhead while zoomed in, unless the user is dragging.
    if (m_drag == None && m_viewSpan < m_info.duration * 0.999 && (seconds < m_viewStart || seconds > m_viewStart + m_viewSpan))
        setView(seconds - m_viewSpan * 0.1, m_viewSpan);
    update();
}

void Timeline::setTrim(double in, double out) { m_in = in; m_out = out; update(); }
void Timeline::setRampVisible(bool visible) {
    if (m_ramp == visible) return;   // called on every edit: a point being dragged stays selected
    m_ramp = visible;
    if (!visible) select(-1, -1);
    updateGeometry();
    update();
}

void Timeline::setView(double start, double span) {
    m_viewSpan = std::clamp(span, std::min(0.5, m_info.duration), std::max(m_info.duration, 0.05));
    m_viewStart = std::clamp(start, 0.0, std::max(0.0, m_info.duration - m_viewSpan));
    requestThumbnails();
    update();
}

static int thumbnailWidth(const MediaInfo& info, double height) {
    return std::clamp(int(height * info.width / std::max(1, info.height)), 24, 200);
}

/// Spacing snapped to powers of two, so zooming and panning reuse pictures.
static double thumbnailStep(double span, double pixels, int width) {
    return std::pow(2.0, std::ceil(std::log2(span / (pixels / width))));
}

void Timeline::requestThumbnails() {
    if (m_info.path.isEmpty() || strip().width() < 10) return;
    const int w = thumbnailWidth(m_info, strip().height());
    const double step = thumbnailStep(m_viewSpan, strip().width(), w);
    std::vector<qint64> times;
    for (double t = std::floor(m_viewStart / step) * step; t < m_viewStart + m_viewSpan; t += step) {
        const qint64 ms = std::llround(t * 1000);
        if (!m_thumbnails.count(ms)) times.push_back(ms);
    }
    const double scale = devicePixelRatioF();
    const int h = int(strip().height() * scale) & ~1;
    m_loader.request(m_info.path, { std::max(2, int(double(h) * m_info.width / m_info.height) & ~1), std::max(2, h) }, times, step < 3);
}

void Timeline::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), theme::kPanel);
    if (m_info.path.isEmpty()) return;
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF s = strip();

    // Ruler
    QFont small = font();
    small.setPixelSize(11);
    p.setFont(small);
    static const double steps[] = { 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800, 3600 };
    double major = 7200;
    for (double c : steps) if (c / m_viewSpan * s.width() >= 76) { major = c; break; }
    p.setPen(theme::kMuted);
    for (double t = std::ceil(m_viewStart / major) * major; t <= m_viewStart + m_viewSpan + 1e-9; t += major) {
        const double x = xAt(t);
        p.drawLine(QPointF(x, kRuler - 5), QPointF(x, kRuler - 1));
        if (x + 60 < width()) p.drawText(QRectF(x + 4, 2, 70, kRuler - 4), Qt::AlignLeft | Qt::AlignVCenter, major < 1 ? QString::number(t, 'f', 1) : formatTime(t, false));
    }

    // Thumbnails
    QPainterPath clip;
    clip.addRoundedRect(s, 6, 6);
    p.save();
    p.setClipPath(clip);
    p.fillRect(s, theme::kRaised);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const int w = thumbnailWidth(m_info, s.height());
    const double step = thumbnailStep(m_viewSpan, s.width(), w);
    for (double t = std::floor(m_viewStart / step) * step; t < m_viewStart + m_viewSpan; t += step) {
        const auto it = m_thumbnails.find(std::llround(t * 1000));
        const QRectF cell(xAt(t), s.top(), step / m_viewSpan * s.width(), s.height());
        if (it == m_thumbnails.end()) continue;
        // Fill the cell, cropping the picture rather than stretching it.
        const QImage& image = it->second;
        QSizeF source = cell.size().scaled(image.size(), Qt::KeepAspectRatio);
        p.drawImage(cell, image, QRectF(QPointF((image.width() - source.width()) / 2, (image.height() - source.height()) / 2), source));
    }
    p.fillRect(QRectF(s.left(), s.top(), std::max(0.0, xAt(m_in) - s.left()), s.height()), QColor(12, 12, 15, 205));
    p.fillRect(QRectF(xAt(m_out), s.top(), std::max(0.0, s.right() - xAt(m_out)), s.height()), QColor(12, 12, 15, 205));

    p.restore();

    if (m_ramp) paintGraph(p);

    // Trim range
    const double left = xAt(m_in), right = xAt(m_out);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(theme::kAccent, 1.5));
    p.save();
    p.setClipRect(s.adjusted(-kHandle - 1, -2, kHandle + 1, 2));
    p.drawLine(QPointF(left, s.top()), QPointF(right, s.top()));
    p.drawLine(QPointF(left, s.bottom()), QPointF(right, s.bottom()));
    for (const bool start : { true, false }) {
        const QRectF grip(start ? left - kHandle : right, s.top() - 1, kHandle, s.height() + 2);
        p.setPen(Qt::NoPen);
        p.setBrush(theme::kAccent);
        p.drawRoundedRect(grip, 3, 3);
        p.setPen(QPen(QColor(0x14, 0x10, 0x1f), 1.5));
        p.drawLine(QPointF(grip.center().x(), grip.center().y() - 7), QPointF(grip.center().x(), grip.center().y() + 7));
    }
    p.restore();

    const double x = xAt(m_position);
    if (x >= s.left() - 1 && x <= s.right() + 1) {
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::white);
        p.drawRect(QRectF(x - 1, kRuler - 4, 2, height() - kRuler));
        p.drawPolygon(QPolygonF{ { x - 6, kRuler - 12 }, { x + 6, kRuler - 12 }, { x + 6, kRuler - 7 }, { x, kRuler - 1 }, { x - 6, kRuler - 7 } });
    }
}

void Timeline::paintGraph(QPainter& p) const {
    const QRectF g = graph();
    QPainterPath frame;
    frame.addRoundedRect(g, 6, 6);
    p.save();
    p.setClipPath(frame);
    p.fillRect(g, theme::kWindow);
    for (const double v : { 1.0, 0.5, 0.25, 0.1, 0.05 }) {
        const double y = yForSpeed(v);
        p.setPen(QPen(theme::kLine, 1));
        p.drawLine(QPointF(g.left(), y), QPointF(g.right(), y));
    }
    if (m_part >= 0 && m_part + 1 < int(m_keys.size()))
        p.fillRect(QRectF(QPointF(xAt(m_keys[m_part].time), g.top()), QPointF(xAt(m_keys[m_part + 1].time), g.bottom())), QColor(157, 123, 245, 30));

    QPainterPath curve;
    for (double x = g.left(); x <= g.right(); x += 1) {
        const QPointF pt(x, yForSpeed(TimeMap::speedFromKeys(m_keys, m_viewStart + (x - g.left()) / g.width() * m_viewSpan)));
        x == g.left() ? curve.moveTo(pt) : curve.lineTo(pt);
    }
    QPainterPath area = curve;
    area.lineTo(g.bottomRight());
    area.lineTo(g.bottomLeft());
    area.closeSubpath();
    QLinearGradient fill(g.topLeft(), g.bottomLeft());
    fill.setColorAt(0, QColor(157, 123, 245, 70));
    fill.setColorAt(1, QColor(157, 123, 245, 12));
    p.fillPath(area, fill);
    p.setPen(QPen(theme::kAccent, 2));
    p.setBrush(Qt::NoBrush);
    p.drawPath(curve);

    p.setPen(theme::kMuted);
    for (const double v : { 1.0, 0.5, 0.25, 0.1 })
        p.drawText(QRectF(g.left() + 6, yForSpeed(v) + 1, 60, 14), Qt::AlignLeft | Qt::AlignVCenter, QString::number(v) + QChar(0x00D7));
    // Level parts carry their speed, except where the axis already says it.
    p.setPen(theme::kText);
    for (int i = 0; i + 1 < int(m_keys.size()); ++i) {
        const double x0 = xAt(m_keys[i].time), x1 = xAt(m_keys[i + 1].time), y = yForSpeed(m_keys[i].speed);
        if (!level(i) || x1 - x0 < 44) continue;
        p.drawText(QRectF(x0, y > g.center().y() ? y - 19 : y + 4, x1 - x0, 15), Qt::AlignCenter, formatSpeed(m_keys[i].speed));
    }
    p.fillRect(QRectF(g.left(), g.top(), std::max(0.0, xAt(m_in) - g.left()), g.height()), QColor(12, 12, 15, 170));
    p.fillRect(QRectF(xAt(m_out), g.top(), std::max(0.0, g.right() - xAt(m_out)), g.height()), QColor(12, 12, 15, 170));
    p.setClipRect(g.adjusted(-8, 0, 8, 0));     // points at the very start and end stay whole

    if (hasSelection())
        for (const int i : easedParts())
            for (const bool second : { false, true }) {
                const QPointF from = pointPosition(second ? i + 1 : i), to = handlePosition(i, second);
                p.setPen(QPen(theme::kMuted, 1));
                p.drawLine(from, to);
                p.setPen(Qt::NoPen);
                p.setBrush(theme::kWarning);
                p.drawEllipse(to, 4, 4);
            }
    for (int i = 0; i < int(m_keys.size()); ++i) {
        const bool active = i == m_point || (m_part >= 0 && (i == m_part || i == m_part + 1));
        p.setPen(QPen(theme::kAccent, 2));
        p.setBrush(active ? theme::kAccent : theme::kText);
        p.drawEllipse(pointPosition(i), active ? 6 : 5, active ? 6 : 5);
    }
    if (m_point >= 0) {
        const QPointF c = pointPosition(m_point);
        const QString text = formatSpeed(m_keys[m_point].speed);
        QRectF box(0, 0, p.fontMetrics().horizontalAdvance(text) + 12, 18);
        box.moveCenter({ std::clamp(c.x(), g.left() + box.width() / 2, g.right() - box.width() / 2), c.y() < g.center().y() ? c.y() + 19 : c.y() - 19 });
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 190));
        p.drawRoundedRect(box, 4, 4);
        p.setPen(theme::kText);
        p.drawText(box, Qt::AlignCenter, text);
    }
    p.restore();
}

QPointF Timeline::pointPosition(int key) const { return { xAt(m_keys[key].time), yForSpeed(m_keys[key].speed) }; }

QPointF Timeline::handlePosition(int part, bool second) const {
    const QPointF a = pointPosition(part), b = pointPosition(part + 1);
    const Ease& e = m_keys[part].ease;
    return { a.x() + (b.x() - a.x()) * (second ? e.x2 : e.x1), a.y() + (b.y() - a.y()) * (second ? e.y2 : e.y1) };
}

void Timeline::resizeEvent(QResizeEvent*) { requestThumbnails(); }

// ---------------------------------------------------------------- speed graph

bool Timeline::level(int i) const { return i >= 0 && i + 1 < int(m_keys.size()) && std::abs(m_keys[i].speed - m_keys[i + 1].speed) < 0.005; }
bool Timeline::dip(int i) const {
    return level(i) && i > 0 && i + 2 < int(m_keys.size()) && m_keys[i - 1].speed > m_keys[i].speed && m_keys[i + 2].speed > m_keys[i].speed;
}

std::vector<int> Timeline::easedParts() const {
    std::vector<int> parts;
    const auto add = [&](int i) { if (i >= 0 && i + 1 < int(m_keys.size()) && !level(i)) parts.push_back(i); };
    if (m_point >= 0) { add(m_point - 1); add(m_point); }
    else if (m_part >= 0 && level(m_part)) { add(m_part - 1); add(m_part + 1); }
    else if (m_part >= 0) add(m_part);
    else for (int i = 0; i < int(m_keys.size()); ++i) add(i);
    return parts;
}

void Timeline::select(int point, int part) {
    if (m_point == point && m_part == part) return;
    m_point = point;
    m_part = part;
    m_lastEdit.clear();
    emit selectionChanged();
    update();
}

void Timeline::clearSelection() { select(-1, -1); }

void Timeline::remember(const QString& edit) {
    if (!edit.isEmpty() && edit == m_lastEdit) return;
    m_lastEdit = edit;
    m_undo.push_back(m_keys);
    if (m_undo.size() > 100) m_undo.erase(m_undo.begin());
    m_redo.clear();
}

void Timeline::restore(std::vector<std::vector<SpeedKey>>& from, std::vector<std::vector<SpeedKey>>& to) {
    if (!m_ramp || from.empty() || m_drag != None) return;
    to.push_back(std::move(m_keys));
    m_keys = std::move(from.back());
    from.pop_back();
    m_lastEdit.clear();
    m_point = m_part = -1;
    emit selectionChanged();
    emit keysChanged();
    update();
}
void Timeline::undo() { restore(m_undo, m_redo); }
void Timeline::redo() { restore(m_redo, m_undo); }

void Timeline::setKeys(std::vector<SpeedKey> keys) {
    m_keys = std::move(keys);
    m_undo.clear();
    m_redo.clear();
    m_lastEdit.clear();
    m_point = m_part = -1;
    emit selectionChanged();
    update();
}

void Timeline::applyPreset(SpeedPreset preset) {
    if (m_info.path.isEmpty()) return;
    if (!m_keys.empty()) remember();
    m_keys = presetKeys(preset, m_in, m_out);
    m_point = m_part = -1;
    // The slow part is what gets adjusted next.
    for (int i = 0; i < int(m_keys.size()) && m_part < 0; ++i) if (level(i) && m_keys[i].speed < 1) m_part = i;
    emit selectionChanged();
    emit keysChanged();
    update();
}

bool Timeline::addSlowPart(double speed) {
    auto keys = m_keys;
    const auto slow = fm::addSlowPart(keys, m_in, m_out, m_position, speed);
    if (!slow) return false;
    remember();
    m_keys = std::move(keys);
    m_point = -1;
    m_part = *slow;
    emit selectionChanged();
    emit keysChanged();
    update();
    return true;
}

std::optional<double> Timeline::selectedSpeed() const {
    if (m_point >= 0) return m_keys[m_point].speed;
    if (level(m_part)) return m_keys[m_part].speed;
    return {};
}

void Timeline::setSelectedSpeed(double speed) {
    if (!selectedSpeed() || *selectedSpeed() == speed) return;
    remember("speed");
    if (m_point >= 0) m_keys[m_point].speed = speed;
    else m_keys[m_part].speed = m_keys[m_part + 1].speed = speed;
    emit keysChanged();
    update();
}

std::optional<Ease> Timeline::ease() const {
    const auto parts = easedParts();
    for (const int i : parts) if (!(m_keys[i].ease == m_keys[parts[0]].ease)) return {};
    return parts.empty() ? std::nullopt : std::optional(m_keys[parts[0]].ease);
}

void Timeline::setEase(const Ease& ease) {
    const auto parts = easedParts();
    if (parts.empty() || this->ease() == ease) return;
    remember();
    for (const int i : parts) m_keys[i].ease = ease;
    emit keysChanged();
    update();
}

bool Timeline::removeSelected() {
    if (!m_ramp || m_drag != None) return false;
    if (m_point >= 0) {
        if (m_keys.size() <= 1) return false;
        remember();
        m_keys.erase(m_keys.begin() + m_point);
    } else if (dip(m_part)) {
        remember();
        const int first = m_part;       // becomes the point after the removed part
        m_keys.erase(m_keys.begin() + first, m_keys.begin() + first + 2);
        // Points left over in the middle of a level stretch would only be in the way.
        for (int i = std::min(first, int(m_keys.size()) - 2); i >= std::max(1, first - 1); --i)
            if (level(i - 1) && level(i)) m_keys.erase(m_keys.begin() + i);
    } else return false;
    m_point = m_part = -1;
    emit selectionChanged();
    emit keysChanged();
    update();
    return true;
}

Timeline::Hit Timeline::hitTest(QPointF pt) const {
    if (pt.y() < kRuler - 1) return {};
    if (!m_ramp || pt.y() <= strip().bottom() + 5) {
        if (std::abs(pt.x() - (xAt(m_in) - kHandle / 2)) <= kHandle) return { TrimIn };
        if (std::abs(pt.x() - (xAt(m_out) + kHandle / 2)) <= kHandle) return { TrimOut };
        return {};
    }
    const auto near = [&](QPointF c) { return std::hypot(c.x() - pt.x(), c.y() - pt.y()); };
    Hit hit;
    double best = 10;
    for (int i = 0; i < int(m_keys.size()); ++i)
        if (const double d = near(pointPosition(i)); d <= best) { best = d; hit = { Point, i }; }
    if (hasSelection())     // handles may lie close to a point: the nearer one wins
        for (const int i : easedParts())
            for (const bool second : { false, true })
                if (const double d = near(handlePosition(i, second)); d < best) { best = d; hit = { Handle, i, second }; }
    if (hit.kind != Seek) return hit;
    // The curve itself. Steep ramps are hard to hit vertically, so a few pixels to either side count too.
    for (int i = 0; i + 1 < int(m_keys.size()); ++i) {
        if (pt.x() < xAt(m_keys[i].time) - 4 || pt.x() > xAt(m_keys[i + 1].time) + 4) continue;
        double low = 1e9, high = -1e9;
        for (int dx = -4; dx <= 4; ++dx) {
            const double y = yForSpeed(TimeMap::speedFromKeys(m_keys, m_viewStart + (pt.x() + dx - graph().left()) / graph().width() * m_viewSpan));
            low = std::min(low, y);
            high = std::max(high, y);
        }
        if (pt.y() >= low - 7 && pt.y() <= high + 7) return { Part, i };
    }
    return {};
}

void Timeline::mousePressEvent(QMouseEvent* e) {
    if (m_info.path.isEmpty()) return;
    const QPointF pt = e->position();
    if (e->button() == Qt::MiddleButton) {
        m_drag = Pan;
        m_panStart = m_viewStart;
        m_panX = pt.x();
        return;
    }
    if (e->button() != Qt::LeftButton) return;
    m_hit = hitTest(pt);
    m_drag = m_hit.kind;
    m_press = pt;
    m_pressKeys = m_keys;
    m_axis = {};
    m_lastEdit.clear();
    if (m_drag == Point) select(m_hit.index, -1);
    else if (m_drag == Part) select(-1, m_hit.index);
    else if (m_drag == Seek && pt.y() > strip().bottom()) select(-1, -1);
    if (m_drag == Seek) emit seekRequested(timeAt(pt.x()));
    update();
}

/// Hundredths, and the round speeds are easy to hit.
static double roundSpeed(double speed) {
    for (const double v : { 1.0, 0.5, 0.25, 0.1 }) if (std::abs(std::log(speed / v)) < 0.05) return v;
    return std::round(speed * 100) / 100;
}

void Timeline::dragPart(QPointF pt) {
    const QPointF moved = pt - m_press;
    if (!m_axis) {      // one direction per drag, so changing the speed never shifts the part
        if (std::hypot(moved.x(), moved.y()) < 4) return;
        const bool sideways = std::abs(moved.x()) > std::abs(moved.y());
        if (!level(m_part)) m_axis = Qt::Horizontal;
        else m_axis = sideways && dip(m_part) ? Qt::Horizontal : Qt::Vertical;
    }
    auto keys = m_pressKeys;
    if (m_axis == Qt::Vertical) {
        keys[m_part].speed = keys[m_part + 1].speed = roundSpeed(speedForY(yForSpeed(m_pressKeys[m_part].speed) + moved.y()));
    } else {
        // A slow part takes its ramps along. A ramp moves with both its points.
        const bool whole = dip(m_part);
        const int first = whole ? m_part - 1 : m_part, last = whole ? m_part + 2 : m_part + 1;
        const double low = first > 0 ? keys[first - 1].time + kMinGap : 0, high = last + 1 < int(keys.size()) ? keys[last + 1].time - kMinGap : m_info.duration;
        double by = moved.x() / graph().width() * m_viewSpan;
        by = std::max(std::min(by, high - keys[last].time), low - keys[first].time);
        for (int i = first; i <= last; ++i) keys[i].time += by;
    }
    if (keys == m_keys) return;
    remember("drag");
    m_keys = std::move(keys);
    emit keysChanged();
}

void Timeline::mouseMoveEvent(QMouseEvent* e) {
    if (m_info.path.isEmpty()) return;
    const QPointF pt = e->position();
    const double t = timeAt(pt.x());
    switch (m_drag) {
    case None: {
        const Hit over = hitTest(pt);
        const auto partCursor = [&] { return !level(over.index) ? Qt::SizeHorCursor : dip(over.index) ? Qt::SizeAllCursor : Qt::SizeVerCursor; };
        setCursor(over.kind == TrimIn || over.kind == TrimOut ? Qt::SizeHorCursor : over.kind == Point || over.kind == Handle ? Qt::PointingHandCursor
                  : over.kind == Part ? partCursor() : Qt::ArrowCursor);
        break;
    }
    case Seek: emit seekRequested(t); break;
    case TrimIn:
        m_in = std::clamp(t, 0.0, m_out - minimumTrim());
        emit trimChanged(m_in, m_out);
        emit seekRequested(m_in);
        break;
    case TrimOut:
        m_out = std::clamp(t, m_in + minimumTrim(), m_info.duration);
        emit trimChanged(m_in, m_out);
        emit seekRequested(std::max(m_in, m_out - 1 / std::max(m_info.frameRate, 1.0)));
        break;
    case Point: {
        // Points keep their order.
        if (pt == m_press || m_point < 0) break;
        const double low = m_point > 0 ? m_keys[m_point - 1].time + kMinGap : 0;
        const double high = m_point + 1 < int(m_keys.size()) ? m_keys[m_point + 1].time - kMinGap : m_info.duration;
        remember("drag");
        m_keys[m_point].time = std::clamp(t, low, std::max(low, high));
        m_keys[m_point].speed = roundSpeed(speedForY(pt.y()));
        emit keysChanged();
        break;
    }
    case Part: dragPart(pt); break;
    case Handle: {
        if (pt == m_press) break;
        remember("drag");
        const QPointF a = pointPosition(m_hit.index), b = pointPosition(m_hit.index + 1);
        const double x = std::clamp((pt.x() - a.x()) / (b.x() - a.x()), 0.0, 1.0), y = std::clamp((pt.y() - a.y()) / (b.y() - a.y()), 0.0, 1.0);
        Ease& ease = m_keys[m_hit.index].ease;
        (m_hit.second ? ease.x2 : ease.x1) = x;
        (m_hit.second ? ease.y2 : ease.y1) = y;
        emit keysChanged();
        break;
    }
    case Pan: setView(m_panStart - (pt.x() - m_panX) / strip().width() * m_viewSpan, m_viewSpan); break;
    }
    update();
}

void Timeline::mouseReleaseEvent(QMouseEvent*) {
    m_drag = None;
    m_lastEdit.clear();
    update();
}

void Timeline::mouseDoubleClickEvent(QMouseEvent* e) {
    const QPointF pt = e->position();
    if (!m_ramp || m_info.path.isEmpty() || e->button() != Qt::LeftButton || !graph().contains(pt)) return;
    const Hit hit = hitTest(pt);
    if (hit.kind == Point || hit.kind == Handle) return;
    // On the curve the shape stays as it is until the point is dragged.
    const double time = timeAt(pt.x()), speed = hit.kind == Part ? std::round(TimeMap::speedFromKeys(m_keys, time) * 100) / 100 : roundSpeed(speedForY(pt.y()));
    const auto at = std::upper_bound(m_keys.begin(), m_keys.end(), time, [](double t, const SpeedKey& k) { return t < k.time; });
    if ((at != m_keys.end() && at->time - time < kMinGap) || (at != m_keys.begin() && time - (at - 1)->time < kMinGap)) return;
    remember();
    const int index = int(at - m_keys.begin());
    m_keys.insert(at, { time, speed, index > 0 ? m_keys[index - 1].ease : kEaseSmooth });
    select(index, -1);
    m_drag = Point;
    m_press = pt;
    emit keysChanged();
    update();
}

void Timeline::contextMenuEvent(QContextMenuEvent* e) {
    if (!m_ramp || m_info.path.isEmpty()) return;
    const Hit hit = hitTest(e->pos());
    if (hit.kind == Point) select(hit.index, -1);
    else if (hit.kind == Part) select(-1, hit.index);
    else return;
    if (hit.kind == Part && !dip(hit.index)) return;
    QMenu menu(this);
    QAction* remove = menu.addAction(hit.kind == Point ? tr("Remove point") : tr("Remove slow part"));
    remove->setEnabled(hit.kind == Part || m_keys.size() > 1);
    if (menu.exec(e->globalPos()) == remove) removeSelected();
}

void Timeline::wheelEvent(QWheelEvent* e) {
    if (m_info.path.isEmpty()) return;
    const double d = e->angleDelta().y() ? e->angleDelta().y() : e->angleDelta().x();
    if (e->modifiers() & Qt::ShiftModifier || e->angleDelta().y() == 0) {
        setView(m_viewStart - d / 1200.0 * m_viewSpan, m_viewSpan);
    } else {
        const double anchor = timeAt(e->position().x());
        const double span = std::clamp(m_viewSpan * std::pow(0.85, d / 120.0), std::min(0.5, m_info.duration), m_info.duration);
        setView(anchor - (anchor - m_viewStart) * span / m_viewSpan, span);
    }
    e->accept();
}

void Timeline::leaveEvent(QEvent*) { unsetCursor(); }
