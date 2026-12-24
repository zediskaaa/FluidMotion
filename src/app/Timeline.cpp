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
constexpr double kMargin = 14, kRuler = 22, kHandle = 9, kStrip = 98;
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
    setCurve(SpeedCurve(info.duration));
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
    const QRectF l = lane();
    const auto& marks = m_curve.marks();
    const auto& parts = m_curve.parts();
    const auto active = activePart();
    QPainterPath frame;
    frame.addRoundedRect(l, 6, 6);
    p.save();
    p.setClipPath(frame);
    p.setRenderHint(QPainter::Antialiasing, false);
    const auto keys = m_curve.keys();
    for (double x = l.left(); x < l.right(); x += 2) p.fillRect(QRectF(x, l.top(), 2, l.height()), speedColor(TimeMap::speedFromKeys(keys, timeAt(x + 1))));
    p.setRenderHint(QPainter::Antialiasing);

    for (int i = 0; i < int(parts.size()); ++i) {
        const double x0 = std::max(l.left(), xAt(m_curve.start(i))), x1 = std::min(l.right(), xAt(m_curve.end(i)));
        const QRectF part(x0, l.top(), x1 - x0, l.height());
        if (marks.empty()) {
            p.setPen(theme::kMuted);
            p.drawText(part, Qt::AlignCenter, tr("No keyframes yet"));
            break;
        }
        const QString text = formatSpeed(parts[i].speed);
        const double width = p.fontMetrics().horizontalAdvance(text);
        if (part.width() < width + 20) continue;
        p.setPen(parts[i].speed < 1 ? theme::kText : theme::kMuted);
        const auto [in, out] = m_curve.ramps(i);
        if (!m_curve.enclosed(i) || parts[i].speed == 1 || part.width() < width + 70) {
            p.drawText(part, Qt::AlignCenter, text);
            continue;
        }
        // The shape of the part, small, in front of its speed. The large graph is beside the preview.
        const double total = 28 + 6 + width, left = part.center().x() - total / 2;
        p.drawText(QRectF(left + 34, l.top(), width + 2, l.height()), Qt::AlignVCenter, text);
        const QRectF chip(left, l.center().y() - 9, 28, 18), g = chip.adjusted(5, 5, -5, -5);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(12, 12, 15, 150));
        p.drawRoundedRect(chip, 5, 5);
        const double a = g.left() + g.width() * in / m_curve.length(i), b = g.right() - g.width() * out / m_curve.length(i);
        QPainterPath shape(QPointF(g.left(), in > 0 || out > 0 ? g.top() : g.bottom()));
        shape.cubicTo((g.left() + a) / 2, g.top(), (g.left() + a) / 2, g.bottom(), a, g.bottom());
        shape.lineTo(b, g.bottom());
        shape.cubicTo((g.right() + b) / 2, g.bottom(), (g.right() + b) / 2, g.top(), g.right(), g.top());
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(theme::kText, 1.5));
        p.drawPath(shape);
    }
    p.fillRect(QRectF(l.left(), l.top(), std::max(0.0, xAt(m_in) - l.left()), l.height()), QColor(12, 12, 15, 170));
    p.fillRect(QRectF(xAt(m_out), l.top(), std::max(0.0, l.right() - xAt(m_out)), l.height()), QColor(12, 12, 15, 170));
    if (active) {
        p.setBrush(QColor(255, 255, 255, 18));
        p.setPen(QPen(theme::kAccent, 2));
        const double x0 = std::max(l.left() + 1, xAt(m_curve.start(*active))), x1 = std::min(l.right() - 1, xAt(m_curve.end(*active)));
        if (x1 > x0) p.drawRoundedRect(QRectF(x0, l.top() + 1, x1 - x0, l.height() - 2), 5, 5);
    }
    p.restore();

    p.save();
    p.setClipRect(QRectF(l.left() - 10, l.top() - 4, l.width() + 20, l.height() + 8));
    const auto here = keyframeAtPlayhead();
    const auto diamond = [&](int i) {
        const bool current = here == i;
        const QPointF c = keyframePosition(i);
        const double r = current ? 9 : 7;
        p.setPen(QPen(theme::kWindow, 1.5));
        p.setBrush(current ? theme::kWarning : theme::kText);
        p.drawPolygon(QPolygonF{ { c.x(), c.y() - r }, { c.x() + r, c.y() }, { c.x(), c.y() + r }, { c.x() - r, c.y() } });
    };
    for (int i = 0; i < int(marks.size()); ++i) if (here != i) diamond(i);
    if (here) diamond(*here);
    p.restore();
}

QPointF Timeline::keyframePosition(int mark) const { return { xAt(m_curve.marks()[mark]), lane().center().y() }; }
QPointF Timeline::partCentre(int part) const { return { (xAt(m_curve.start(part)) + xAt(m_curve.end(part))) / 2, lane().center().y() }; }

void Timeline::resizeEvent(QResizeEvent*) { requestThumbnails(); }

// ---------------------------------------------------------------- speed keyframes

std::optional<int> Timeline::activePart() const {
    const int part = m_curve.partAt(m_position);
    return m_curve.enclosed(part) ? std::optional(part) : std::nullopt;
}

bool Timeline::movable(int part) const { return m_curve.enclosed(part) && m_curve.parts()[part].speed < 1; }

void Timeline::remember(const QString& edit) {
    if (!edit.isEmpty() && edit == m_lastEdit) return;
    m_lastEdit = edit;
    m_undo.push_back(m_curve);
    if (m_undo.size() > 100) m_undo.erase(m_undo.begin());
    m_redo.clear();
}

void Timeline::changed() {
    emit keysChanged();
    update();
}

void Timeline::change(SpeedCurve curve, const QString& edit) {
    if (curve == m_curve) return;
    remember(edit);
    m_curve = std::move(curve);
    changed();
}

void Timeline::restore(std::vector<SpeedCurve>& from, std::vector<SpeedCurve>& to) {
    if (!m_ramp || from.empty() || m_drag != None) return;
    to.push_back(std::move(m_curve));
    m_curve = std::move(from.back());
    from.pop_back();
    m_lastEdit.clear();
    changed();
}
void Timeline::undo() { restore(m_undo, m_redo); }
void Timeline::redo() { restore(m_redo, m_undo); }

void Timeline::setCurve(SpeedCurve curve) {
    m_curve = std::move(curve);
    m_undo.clear();
    m_redo.clear();
    m_lastEdit.clear();
    update();
}

void Timeline::toggleKeyframe() {
    if (!m_ramp || m_info.path.isEmpty() || m_drag != None) return;
    auto curve = m_curve;
    if (const auto here = keyframeAtPlayhead()) curve.removeMark(*here);
    else curve.addMark(m_position);
    change(std::move(curve));
}

void Timeline::setSpeed(double speed) {
    const auto part = activePart();
    if (!part) return;
    auto curve = m_curve;
    curve.setSpeed(*part, speed);
    change(std::move(curve), QString("speed%1").arg(*part));
}

void Timeline::setRamps(double in, double out) {
    const auto part = activePart();
    if (!part) return;
    auto curve = m_curve;
    curve.setRamps(*part, in, out);
    change(std::move(curve), "ramps");
}

void Timeline::applyShape(double in, double out, double slow) {
    const auto part = activePart();
    if (!part) return;
    auto curve = m_curve;
    if (curve.parts()[*part].speed == 1) curve.setSpeed(*part, slow);
    curve.setRamps(*part, in, out);
    change(std::move(curve));
}

void Timeline::applyPreset(SpeedPreset preset) {
    if (m_info.path.isEmpty()) return;
    change(SpeedCurve::preset(preset, m_info.duration, m_in, m_out));
    // The slow part is what gets adjusted next.
    for (int i = 0; i < int(m_curve.parts().size()); ++i)
        if (m_curve.parts()[i].speed < 1) return emit seekRequested(std::clamp((m_curve.start(i) + m_curve.end(i)) / 2, m_in, m_out));
}

bool Timeline::addSlowPart(double speed) {
    auto curve = m_curve;
    const auto part = curve.addSlowPart(m_in, m_out, m_position, speed);
    if (!part) return false;
    change(std::move(curve));
    if (activePart() != part) emit seekRequested((m_curve.start(*part) + m_curve.end(*part)) / 2);
    return true;
}

bool Timeline::removeActive() {
    if (!m_ramp || m_drag != None) return false;
    auto curve = m_curve;
    const auto part = activePart();
    if (const auto here = keyframeAtPlayhead()) curve.removeMark(*here);
    else if (part && m_curve.parts()[*part].speed < 1) curve.clearPart(*part);
    else return false;
    change(std::move(curve));
    return true;
}

void Timeline::stepKeyframe(int direction) {
    if (!m_ramp || m_drag != None) return;
    double to = direction < 0 ? m_in : m_out;
    for (const double mark : m_curve.marks()) {
        if (direction < 0 && mark < m_position - 0.005) to = std::max(to, mark);
        if (direction > 0 && mark > m_position + 0.005) to = std::min(to, mark);
    }
    emit seekRequested(to);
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
    for (int i = 0; i < int(m_curve.marks().size()); ++i)
        if (const double d = std::abs(keyframePosition(i).x() - pt.x()); d <= best) { best = d; hit = { Point, i }; }
    if (hit.kind != Seek) return hit;
    const int part = m_curve.partAt(timeAt(pt.x()));
    return movable(part) ? Hit{ Part, part } : Hit{};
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
    m_pressCurve = m_curve;
    m_lastEdit.clear();
    if (m_drag == Point) emit seekRequested(m_curve.marks()[m_hit.index]);
    else if (m_drag == Seek || m_drag == Part) emit seekRequested(timeAt(pt.x()));
    update();
}

void Timeline::mouseMoveEvent(QMouseEvent* e) {
    if (m_info.path.isEmpty()) return;
    const QPointF pt = e->position();
    const double t = timeAt(pt.x());
    switch (m_drag) {
    case None: {
        const Hit over = hitTest(pt);
        setCursor(over.kind == TrimIn || over.kind == TrimOut || over.kind == Part ? Qt::SizeHorCursor : over.kind == Point ? Qt::PointingHandCursor : Qt::ArrowCursor);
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
    case Point:
    case Part: {
        if (m_curve == m_pressCurve && std::abs(pt.x() - m_press.x()) < 4) break;
        const double by = (pt.x() - m_press.x()) / lane().width() * m_viewSpan;
        auto curve = m_pressCurve;
        if (m_drag == Point) curve.moveMark(m_hit.index, curve.marks()[m_hit.index] + by);
        else curve.moveBy(m_hit.index, by);
        change(std::move(curve), "drag");
        // The playhead comes along and shows the frame.
        emit seekRequested(m_drag == Point ? m_curve.marks()[m_hit.index]
                                           : timeAt(m_press.x()) + m_curve.start(m_hit.index) - m_pressCurve.start(m_hit.index));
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
    if (!m_ramp || m_info.path.isEmpty() || e->button() != Qt::LeftButton || hitTest(e->position()).kind == Point || !lane().contains(e->position())) return;
    m_drag = None;
    emit seekRequested(timeAt(e->position().x()));
    if (!keyframeAtPlayhead()) toggleKeyframe();
}

void Timeline::contextMenuEvent(QContextMenuEvent* e) {
    if (!m_ramp || m_info.path.isEmpty()) return;
    const Hit hit = hitTest(e->pos());
    if (hit.kind != Point && hit.kind != Part) return;
    emit seekRequested(hit.kind == Point ? m_curve.marks()[hit.index] : timeAt(e->pos().x()));
    QMenu menu(this);
    QAction* remove = menu.addAction(hit.kind == Point ? tr("Remove keyframe") : tr("Back to normal speed"));
    if (menu.exec(e->globalPos()) == remove) removeActive();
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
