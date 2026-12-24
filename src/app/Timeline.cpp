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
constexpr double kMargin = 14, kRuler = 22, kHandle = 9;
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
    m_selected = -1;
    requestThumbnails();
    update();
}

void Timeline::clear() {
    m_info = {};
    m_thumbnails.clear();
    m_loader.request({}, {}, {}, false);
    update();
}

QRectF Timeline::strip() const { return { kMargin, kRuler, width() - 2 * kMargin, height() - kRuler - 8.0 }; }
double Timeline::xAt(double t) const { return strip().left() + (t - m_viewStart) / m_viewSpan * strip().width(); }
double Timeline::timeAt(double x) const { return std::clamp(m_viewStart + (x - strip().left()) / strip().width() * m_viewSpan, 0.0, m_info.duration); }
double Timeline::minimumTrim() const { return std::min(m_info.duration, std::max(0.05, 2 / std::max(m_info.frameRate, 1.0))); }

// The speed axis is logarithmic, so 0.05x to 0.1x gets as much room as 0.5x to 1x.
double Timeline::yForSpeed(double speed) const {
    const double f = std::log(speed / TimeMap::kMinSpeed) / std::log(TimeMap::kMaxSpeed / TimeMap::kMinSpeed);
    return strip().bottom() - 9 - f * (strip().height() - 18);
}
double Timeline::speedForY(double y) const {
    const double f = std::clamp((strip().bottom() - 9 - y) / (strip().height() - 18), 0.0, 1.0);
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
    m_selected = -1;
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
    if (m_ramp) p.fillRect(s, QColor(18, 18, 22, 150));
    p.fillRect(QRectF(s.left(), s.top(), std::max(0.0, xAt(m_in) - s.left()), s.height()), QColor(12, 12, 15, 205));
    p.fillRect(QRectF(xAt(m_out), s.top(), std::max(0.0, s.right() - xAt(m_out)), s.height()), QColor(12, 12, 15, 205));

    if (m_ramp) {
        p.setPen(QPen(QColor(255, 255, 255, 26), 1));
        for (double v : { 0.1, 0.25, 0.5 }) p.drawLine(QPointF(s.left(), yForSpeed(v)), QPointF(s.right(), yForSpeed(v)));
        QPainterPath curve;
        for (double x = s.left(); x <= s.right(); x += 2) {
            const QPointF pt(x, yForSpeed(TimeMap::speedFromKeys(m_keys, m_viewStart + (x - s.left()) / s.width() * m_viewSpan, m_smooth)));
            x == s.left() ? curve.moveTo(pt) : curve.lineTo(pt);
        }
        p.setPen(QPen(theme::kAccent, 2));
        p.setBrush(Qt::NoBrush);
        p.drawPath(curve);
    }
    p.restore();

    if (m_ramp)
        for (int i = 0; i < int(m_keys.size()); ++i) {
            const QPointF c(xAt(m_keys[i].time), yForSpeed(m_keys[i].speed));
            if (c.x() < s.left() - 1 || c.x() > s.right() + 1) continue;
            const bool active = i == m_selected;
            p.setPen(QPen(theme::kAccent, 2));
            p.setBrush(active ? theme::kAccent : theme::kText);
            p.drawEllipse(c, active ? 6 : 5, active ? 6 : 5);
            if (!active) continue;
            const QString text = formatSpeed(m_keys[i].speed);
            QRectF box(0, 0, p.fontMetrics().horizontalAdvance(text) + 12, 18);
            box.moveCenter({ std::clamp(c.x(), s.left() + box.width() / 2, s.right() - box.width() / 2), c.y() < s.center().y() ? c.y() + 19 : c.y() - 19 });
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, 190));
            p.drawRoundedRect(box, 4, 4);
            p.setPen(theme::kText);
            p.drawText(box, Qt::AlignCenter, text);
        }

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

void Timeline::resizeEvent(QResizeEvent*) { requestThumbnails(); }

int Timeline::keyAt(QPointF pt) const {
    if (!m_ramp) return -1;
    for (int i = 0; i < int(m_keys.size()); ++i)
        if (std::hypot(xAt(m_keys[i].time) - pt.x(), yForSpeed(m_keys[i].speed) - pt.y()) <= 10) return i;
    return -1;
}

Timeline::Drag Timeline::hitTest(QPointF pt) const {
    if (pt.y() < kRuler - 1) return Seek;
    if (keyAt(pt) >= 0) return Key;
    if (std::abs(pt.x() - (xAt(m_in) - kHandle / 2)) <= kHandle) return TrimIn;
    if (std::abs(pt.x() - (xAt(m_out) + kHandle / 2)) <= kHandle) return TrimOut;
    return Seek;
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
    m_drag = hitTest(pt);
    m_selected = m_drag == Key ? keyAt(pt) : -1;
    if (m_drag == Seek) emit seekRequested(timeAt(pt.x()));
    update();
}

void Timeline::mouseMoveEvent(QMouseEvent* e) {
    if (m_info.path.isEmpty()) return;
    const QPointF pt = e->position();
    const double t = timeAt(pt.x());
    switch (m_drag) {
    case None: {
        const Drag over = hitTest(pt);
        setCursor(over == TrimIn || over == TrimOut ? Qt::SizeHorCursor : over == Key ? Qt::PointingHandCursor : Qt::ArrowCursor);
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
    case Key: {
        // Keys keep their order.
        const double low = m_selected > 0 ? m_keys[m_selected - 1].time + 0.02 : 0;
        const double high = m_selected + 1 < int(m_keys.size()) ? m_keys[m_selected + 1].time - 0.02 : m_info.duration;
        m_keys[m_selected] = { std::clamp(t, low, std::max(low, high)), std::round(speedForY(pt.y()) * 100) / 100 };
        emit keysChanged();
        break;
    }
    case Pan: setView(m_panStart - (pt.x() - m_panX) / strip().width() * m_viewSpan, m_viewSpan); break;
    }
    update();
}

void Timeline::mouseReleaseEvent(QMouseEvent*) { m_drag = None; update(); }

void Timeline::mouseDoubleClickEvent(QMouseEvent* e) {
    if (!m_ramp || m_info.path.isEmpty() || e->button() != Qt::LeftButton || !strip().contains(e->position()) || keyAt(e->position()) >= 0) return;
    const SpeedKey key{ timeAt(e->position().x()), std::round(speedForY(e->position().y()) * 100) / 100 };
    const auto at = std::upper_bound(m_keys.begin(), m_keys.end(), key.time, [](double t, const SpeedKey& k) { return t < k.time; });
    m_selected = int(at - m_keys.begin());
    m_keys.insert(at, key);
    m_drag = Key;
    emit keysChanged();
    update();
}

bool Timeline::removeSelectedKey() {
    if (!m_ramp || m_selected < 0 || m_keys.size() <= 1) return false;
    m_keys.erase(m_keys.begin() + m_selected);
    m_selected = -1;
    emit keysChanged();
    update();
    return true;
}

void Timeline::contextMenuEvent(QContextMenuEvent* e) {
    const int key = keyAt(e->pos());
    if (key < 0) return;
    m_selected = key;
    update();
    QMenu menu(this);
    QAction* remove = menu.addAction(tr("Remove point"));
    remove->setEnabled(m_keys.size() > 1);
    if (menu.exec(e->globalPos()) == remove) removeSelectedKey();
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
