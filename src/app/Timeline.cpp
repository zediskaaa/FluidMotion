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
#include <tuple>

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
QRectF Timeline::lane() const { return { kMargin, kRuler + kStrip + 10, width() - 2 * kMargin, 30 }; }
double Timeline::xAt(double t) const { return strip().left() + (t - m_viewStart) / m_viewSpan * strip().width(); }
double Timeline::timeAt(double x) const { return std::clamp(m_viewStart + (x - strip().left()) / strip().width() * m_viewSpan, 0.0, m_info.duration); }
double Timeline::minimumTrim() const { return std::min(m_info.duration, std::max(0.05, 2 / std::max(m_info.frameRate, 1.0))); }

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

    if (m_ramp) paintLane(p);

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

/// Neutral at normal speed, more purple the slower it gets.
static QColor speedColor(double speed) {
    const double slow = std::log(speed) / std::log(TimeMap::kMinSpeed);
    const auto mix = [&](int a, int b) { return int(a + (b - a) * slow); };
    return slow < 0.005 ? theme::kRaised : QColor(mix(0x3b, 0x8a), mix(0x33, 0x5c), mix(0x5e, 0xf0));
}

void Timeline::paintLane(QPainter& p) const {
    if (m_keys.empty()) return;
    const QRectF l = lane();
    const int last = int(m_keys.size()) - 1;
    QPainterPath frame;
    frame.addRoundedRect(l, 6, 6);
    p.save();
    p.setClipPath(frame);
    p.setPen(Qt::NoPen);
    const auto block = [&](double x0, double x1, const QBrush& brush) { if (x1 > x0) p.fillRect(QRectF(x0, l.top(), x1 - x0, l.height()), brush); };
    // Before the first and after the last keyframe the speed is held.
    const auto held = [&](double x0, double x1, double speed) {
        block(x0, x1, speedColor(speed));
        if (x1 - x0 < p.fontMetrics().horizontalAdvance(formatSpeed(speed)) + 22) return;
        p.setPen(theme::kText);
        p.drawText(QRectF(x0, l.top(), x1 - x0, l.height()), Qt::AlignCenter, formatSpeed(speed));
    };
    held(l.left(), std::min(l.right(), xAt(m_keys[0].time)), m_keys[0].speed);
    held(std::max(l.left(), xAt(m_keys[last].time)), l.right(), m_keys[last].speed);
    for (int i = 0; i < last; ++i) {
        const double x0 = xAt(m_keys[i].time), x1 = xAt(m_keys[i + 1].time);
        if (x1 < l.left() || x0 > l.right()) continue;
        QLinearGradient colors(x0, 0, x1, 0);
        for (int k = 0; k <= 8; ++k) colors.setColorAt(k / 8.0, speedColor(TimeMap::speedFromKeys(m_keys, m_keys[i].time + (m_keys[i + 1].time - m_keys[i].time) * k / 8)));
        block(x0, x1, colors);
        const QPointF c = partCentre(i);
        if (level(i)) {
            const QString text = formatSpeed(m_keys[i].speed);
            if (x1 - x0 < p.fontMetrics().horizontalAdvance(text) + 22) continue;
            p.setPen(theme::kText);
            p.drawText(QRectF(x0, l.top(), x1 - x0, l.height()), Qt::AlignCenter, text);
        } else if (x1 - x0 >= 48) {
            // The shape of the ramp, small. Clicking it opens the large graph.
            const QRectF chip(c.x() - 14, c.y() - 9, 28, 18), g = chip.adjusted(6, 5, -6, -5);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(12, 12, 15, 170));
            p.drawRoundedRect(chip, 5, 5);
            const bool faster = m_keys[i + 1].speed > m_keys[i].speed;
            const auto at = [&](double x, double y) { return QPointF(g.left() + x * g.width(), faster ? g.bottom() - y * g.height() : g.top() + y * g.height()); };
            const Ease& e = m_keys[i].ease;
            QPainterPath curve(at(0, 0));
            curve.cubicTo(at(e.x1, e.y1), at(e.x2, e.y2), at(1, 1));
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(theme::kText, 1.5));
            p.drawPath(curve);
        }
    }
    p.fillRect(QRectF(l.left(), l.top(), std::max(0.0, xAt(m_in) - l.left()), l.height()), QColor(12, 12, 15, 170));
    p.fillRect(QRectF(xAt(m_out), l.top(), std::max(0.0, l.right() - xAt(m_out)), l.height()), QColor(12, 12, 15, 170));
    p.restore();

    p.save();
    p.setClipRect(QRectF(l.left() - 9, l.top() - 4, l.width() + 18, height() - l.top() + 4));
    if (m_part >= 0 && m_part < last) {
        p.setBrush(QColor(255, 255, 255, 22));
        p.setPen(QPen(theme::kAccent, 2));
        p.drawRoundedRect(QRectF(QPointF(xAt(m_keys[m_part].time), l.top()), QPointF(xAt(m_keys[m_part + 1].time), l.bottom())), 3, 3);
    }
    const auto diamond = [&](int i) {
        const bool active = i == m_point;
        const QPointF c = keyframePosition(i);
        const double r = active ? 8 : 6.5;
        p.setPen(QPen(theme::kWindow, 1.5));
        p.setBrush(active ? theme::kAccent : theme::kText);
        p.drawPolygon(QPolygonF{ { c.x(), c.y() - r }, { c.x() + r, c.y() }, { c.x(), c.y() + r }, { c.x() - r, c.y() } });
    };
    for (int i = 0; i <= last; ++i) if (i != m_point) diamond(i);
    if (m_point >= 0) diamond(m_point);

    // Speeds below the keyframes, unless a level part beside them already shows it. The selected one always fits.
    const auto labelled = [&](int i) { return level(i) && xAt(m_keys[i + 1].time) - xAt(m_keys[i].time) >= p.fontMetrics().horizontalAdvance(formatSpeed(m_keys[i].speed)) + 22; };
    const auto label = [&](int i) {
        const double w = p.fontMetrics().horizontalAdvance(formatSpeed(m_keys[i].speed));
        QRectF box(xAt(m_keys[i].time) - w / 2, l.bottom() + 3, w, 14);
        box.moveLeft(std::clamp(box.left(), l.left(), l.right() - w));
        return box;
    };
    const QRectF reserved = m_point >= 0 ? label(m_point).adjusted(-6, 0, 6, 0) : QRectF();
    double end = -1e9;
    for (int i = 0; i <= last; ++i) {
        const double x = xAt(m_keys[i].time);
        if (x < l.left() - 1 || x > l.right() + 1) continue;
        const QRectF box = label(i);
        if (i != m_point && (labelled(i - 1) || labelled(i) || box.left() < end + 6 || box.intersects(reserved))) continue;
        p.setPen(i == m_point ? theme::kText : theme::kMuted);
        p.drawText(box, Qt::AlignCenter | Qt::TextDontClip, formatSpeed(m_keys[i].speed));
        end = box.right();
    }
    p.restore();
}

QPointF Timeline::keyframePosition(int key) const { return { xAt(m_keys[key].time), lane().center().y() }; }

void Timeline::resizeEvent(QResizeEvent*) { requestThumbnails(); }

// ---------------------------------------------------------------- speed keyframes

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

std::optional<int> Timeline::keyframeAtPlayhead() const {
    // Closer than this no second keyframe fits.
    std::optional<int> found;
    for (int i = 0; i < int(m_keys.size()); ++i)
        if (const double d = std::abs(m_keys[i].time - m_position); d <= kMinGap && (!found || d < std::abs(m_keys[*found].time - m_position))) found = i;
    return found;
}

void Timeline::toggleKeyframe() {
    if (!m_ramp || m_info.path.isEmpty() || m_drag != None) return;
    if (const auto here = keyframeAtPlayhead()) {
        select(*here, -1);
        removeSelected();
        return;
    }
    remember();
    const auto at = std::upper_bound(m_keys.begin(), m_keys.end(), m_position, [](double t, const SpeedKey& k) { return t < k.time; });
    const int index = int(at - m_keys.begin());
    SpeedKey key{ m_position, TimeMap::speedFromKeys(m_keys, m_position) };
    if (index > 0 && level(index - 1)) {
        key.ease = m_keys[index - 1].ease;
    } else if (index > 0 && index < int(m_keys.size())) {      // cut the ramp in two that together look like before
        SpeedKey& before = m_keys[index - 1];
        std::tie(before.ease, key.ease) = before.ease.split((m_position - before.time) / (m_keys[index].time - before.time));
    }
    m_keys.insert(m_keys.begin() + index, key);
    m_point = index;
    m_part = -1;
    emit selectionChanged();
    emit keysChanged();
    update();
}

std::optional<int> Timeline::neighbour(int direction) const {
    std::optional<int> found;
    for (int i = 0; i < int(m_keys.size()); ++i) {
        if (direction > 0 && m_keys[i].time > m_position + 0.005) return i;
        if (direction < 0 && m_keys[i].time < m_position - 0.005) found = i;
    }
    return found;
}

void Timeline::stepKeyframe(int direction) {
    const auto to = neighbour(direction);
    if (!m_ramp || !to || m_drag != None) return;
    select(*to, -1);
    emit seekRequested(m_keys[*to].time);
}

std::optional<int> Timeline::selectedRamp() const {
    return m_part >= 0 && m_part + 1 < int(m_keys.size()) && !level(m_part) ? std::optional(m_part) : std::nullopt;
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

void Timeline::setEase(const Ease& ease, bool dragging) {
    const auto parts = easedParts();
    if (parts.empty() || this->ease() == ease) return;
    remember(dragging ? "ease" : "");
    for (const int i : parts) m_keys[i].ease = ease;
    emit keysChanged();
    update();
}

bool Timeline::removeSelected() {
    if (!m_ramp || m_drag != None) return false;
    if (m_point >= 0) {
        if (m_keys.size() <= 1) return false;
        remember();
        if (m_point > 0 && m_point + 1 < int(m_keys.size())) {
            SpeedKey& a = m_keys[m_point - 1];
            const SpeedKey &k = m_keys[m_point], &b = m_keys[m_point + 1];
            if (std::abs(a.speed - b.speed) > 0.005)
                a.ease = Ease::join(a.ease, k.ease, (k.time - a.time) / (b.time - a.time), std::log(k.speed / a.speed) / std::log(b.speed / a.speed));
        }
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
    Hit hit;
    double best = 8;
    for (int i = 0; i < int(m_keys.size()); ++i)
        if (const double d = std::abs(keyframePosition(i).x() - pt.x()); d <= best) { best = d; hit = { Point, i }; }
    if (hit.kind != Seek) return hit;
    for (int i = 0; i + 1 < int(m_keys.size()); ++i)
        if (pt.x() > xAt(m_keys[i].time) && pt.x() < xAt(m_keys[i + 1].time)) return { Part, i };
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
    m_lastEdit.clear();
    if (m_drag == Point) select(m_hit.index, -1);
    else if (m_drag == Part) select(-1, m_hit.index);
    else if (m_drag == Seek && pt.y() > strip().bottom()) select(-1, -1);
    if (m_drag == Seek) emit seekRequested(timeAt(pt.x()));
    else if (m_drag == Point) emit seekRequested(m_keys[m_point].time);     // shows the frame it belongs to
    update();
}

/// A slow part takes its ramps along. A ramp moves with both its keyframes.
void Timeline::dragPart(QPointF pt) {
    if (m_keys == m_pressKeys && std::abs(pt.x() - m_press.x()) < 4) return;
    const bool whole = dip(m_part);
    if (!whole && level(m_part)) return;
    auto keys = m_pressKeys;
    const int first = whole ? m_part - 1 : m_part, last = whole ? m_part + 2 : m_part + 1;
    const double low = first > 0 ? keys[first - 1].time + kMinGap : 0, high = last + 1 < int(keys.size()) ? keys[last + 1].time - kMinGap : m_info.duration;
    double by = (pt.x() - m_press.x()) / lane().width() * m_viewSpan;
    by = std::max(std::min(by, high - keys[last].time), low - keys[first].time);
    for (int i = first; i <= last; ++i) keys[i].time += by;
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
        const bool sideways = over.kind == TrimIn || over.kind == TrimOut || (over.kind == Part && (dip(over.index) || !level(over.index)));
        setCursor(sideways ? Qt::SizeHorCursor : over.kind == Point || over.kind == Part ? Qt::PointingHandCursor : Qt::ArrowCursor);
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
        // Keyframes keep their order.
        if (m_point < 0 || (m_keys == m_pressKeys && std::abs(pt.x() - m_press.x()) < 3)) break;
        const double low = m_point > 0 ? m_keys[m_point - 1].time + kMinGap : 0;
        const double high = m_point + 1 < int(m_keys.size()) ? m_keys[m_point + 1].time - kMinGap : m_info.duration;
        const double wanted = timeAt(xAt(m_pressKeys[m_point].time) + pt.x() - m_press.x());
        remember("drag");
        m_keys[m_point].time = std::clamp(wanted, low, std::max(low, high));
        emit keysChanged();
        emit seekRequested(m_keys[m_point].time);
        break;
    }
    case Part: dragPart(pt); break;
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
    if (!m_ramp || m_info.path.isEmpty() || e->button() != Qt::LeftButton || hitTest(e->position()).kind == Point || !lane().contains(e->position())) return;
    m_drag = None;
    emit seekRequested(timeAt(e->position().x()));
    if (!keyframeAtPlayhead()) toggleKeyframe();
}

void Timeline::contextMenuEvent(QContextMenuEvent* e) {
    if (!m_ramp || m_info.path.isEmpty()) return;
    const Hit hit = hitTest(e->pos());
    if (hit.kind == Point) select(hit.index, -1);
    else if (hit.kind == Part) select(-1, hit.index);
    else return;
    if (hit.kind == Part && !dip(hit.index)) return;
    QMenu menu(this);
    QAction* remove = menu.addAction(hit.kind == Point ? tr("Remove keyframe") : tr("Remove slow part"));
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
