#include "EaseGraph.h"
#include "Theme.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

using namespace fm;

EaseGraph::EaseGraph(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMouseTracking(true);
    setAccessibleName(tr("Speed graph"));
}

void EaseGraph::showRamp(const SpeedKey& from, const SpeedKey& to) {
    if (m_ramp && m_ramp->first == from && m_ramp->second == to) return;
    m_ramp = { from, to };
    update();
}

void EaseGraph::showText(const QString& text) {
    if (!m_ramp && m_text == text) return;
    m_ramp.reset();
    m_text = text;
    m_handle = -1;
    unsetCursor();
    update();
}

QRectF EaseGraph::area() const { return QRectF(rect()).adjusted(18, 26, -18, -26); }

QPointF EaseGraph::at(double x, double y) const {
    const QRectF a = area();
    const bool faster = m_ramp && m_ramp->second.speed > m_ramp->first.speed;
    return { a.left() + x * a.width(), faster ? a.bottom() - y * a.height() : a.top() + y * a.height() };
}

QPointF EaseGraph::handlePosition(bool second) const {
    if (!m_ramp) return {};
    const Ease& e = m_ramp->first.ease;
    const auto inside = [](double v) { return std::clamp(v, -0.03, 1.03); };     // see Ease about halves
    return second ? at(inside(e.x2), inside(e.y2)) : at(inside(e.x1), inside(e.y1));
}

int EaseGraph::nearestHandle(QPointF p) const {
    const auto distance = [&](bool second) { const QPointF d = handlePosition(second) - p; return std::hypot(d.x(), d.y()); };
    return distance(true) < distance(false);
}

void EaseGraph::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme::kLine, 1));
    p.setBrush(theme::kWindow);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
    if (!m_ramp) {
        p.setPen(theme::kMuted);
        p.drawText(rect().adjusted(24, 12, -24, -12), Qt::AlignCenter | Qt::TextWordWrap, m_text);
        return;
    }
    const QRectF a = area();
    p.setPen(QPen(theme::kLine, 1));
    for (int i = 0; i <= 4; ++i) {
        p.drawLine(QPointF(a.left() + a.width() * i / 4, a.top()), QPointF(a.left() + a.width() * i / 4, a.bottom()));
        p.drawLine(QPointF(a.left(), a.top() + a.height() * i / 4), QPointF(a.right(), a.top() + a.height() * i / 4));
    }

    const Ease& e = m_ramp->first.ease;
    QPainterPath curve(at(0, 0));
    curve.cubicTo(at(e.x1, e.y1), at(e.x2, e.y2), at(1, 1));
    QPainterPath below = curve;
    below.lineTo(a.bottomRight());
    below.lineTo(a.bottomLeft());
    below.closeSubpath();
    QLinearGradient fill(a.topLeft(), a.bottomLeft());
    fill.setColorAt(0, QColor(157, 123, 245, 80));
    fill.setColorAt(1, QColor(157, 123, 245, 10));
    p.fillPath(below, fill);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(theme::kAccent, 2.5));
    p.drawPath(curve);

    for (const bool second : { false, true }) {
        const QPointF end = second ? at(1, 1) : at(0, 0), handle = handlePosition(second);
        p.setPen(QPen(theme::kMuted, 1.5));
        p.drawLine(end, handle);
        p.setPen(Qt::NoPen);
        p.setBrush(theme::kText);
        p.drawEllipse(end, 4, 4);
        p.setBrush(theme::kWarning);
        const double r = m_handle == int(second) ? 7 : 6;
        p.drawEllipse(handle, r, r);
    }
    // Each speed sits outside the curve, beside the end it belongs to.
    p.setPen(theme::kText);
    const bool faster = m_ramp->second.speed > m_ramp->first.speed;
    const QRectF top(a.left(), 5, a.width(), 17), bottom(a.left(), a.bottom() + 5, a.width(), 17);
    p.drawText(faster ? bottom : top, Qt::AlignLeft | Qt::AlignVCenter, formatSpeed(m_ramp->first.speed));
    p.drawText(faster ? top : bottom, Qt::AlignRight | Qt::AlignVCenter, formatSpeed(m_ramp->second.speed));
}

void EaseGraph::mousePressEvent(QMouseEvent* e) {
    if (!m_ramp || e->button() != Qt::LeftButton) return;
    m_handle = nearestHandle(e->position());
    m_grab = handlePosition(m_handle) - e->position();
    // Far away from both, the handle jumps to the pointer instead of trailing it.
    if (std::hypot(m_grab.x(), m_grab.y()) > 16) {
        m_grab = {};
        mouseMoveEvent(e);
    }
    update();
}

void EaseGraph::mouseMoveEvent(QMouseEvent* e) {
    if (!m_ramp) return;
    if (m_handle < 0) {
        const QPointF d = handlePosition(nearestHandle(e->position())) - e->position();
        setCursor(std::hypot(d.x(), d.y()) <= 16 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        return;
    }
    const QRectF a = area();
    const QPointF p = e->position() + m_grab;
    const bool faster = m_ramp->second.speed > m_ramp->first.speed;
    const double x = std::clamp((p.x() - a.left()) / a.width(), 0.0, 1.0);
    const double y = std::clamp((faster ? a.bottom() - p.y() : p.y() - a.top()) / a.height(), 0.0, 1.0);
    Ease ease = m_ramp->first.ease;
    for (double* v : { &ease.x1, &ease.y1, &ease.x2, &ease.y2 }) *v = std::clamp(*v, 0.0, 1.0);
    (m_handle ? ease.x2 : ease.x1) = x;
    (m_handle ? ease.y2 : ease.y1) = y;
    if (!(ease == m_ramp->first.ease)) emit easeDragged(ease);      // comes back through showRamp
}

void EaseGraph::mouseReleaseEvent(QMouseEvent*) {
    if (m_handle < 0) return;
    m_handle = -1;
    emit released();
    update();
}
