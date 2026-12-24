#include "PartGraph.h"
#include "Theme.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

using namespace fm;

double roundSpeed(double speed) {
    speed = std::clamp(speed, TimeMap::kMinSpeed, TimeMap::kMaxSpeed);
    for (const double v : { 1.0, 0.5, 0.25, 0.1 }) if (std::abs(std::log(speed / v)) < 0.05) return v;
    return std::round(speed * 100) / 100;
}

PartGraph::PartGraph(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMouseTracking(true);
    setAccessibleName(tr("Speed graph"));
}

void PartGraph::showPart(const SpeedCurve& curve, int part) {
    if (m_part == part && m_curve == curve) return;
    m_curve = curve;
    m_part = part;
    update();
}

void PartGraph::showText(const QString& text) {
    if (m_part < 0 && m_text == text) return;
    m_part = -1;
    m_text = text;
    m_drag = None;
    unsetCursor();
    update();
}

QRectF PartGraph::area() const { return QRectF(rect()).adjusted(8, 14, -8, -20); }

// The part fills most of the width. A little of its surroundings shows that they stay as they are.
double PartGraph::xAt(double t) const { return area().left() + area().width() * (0.12 + 0.76 * (t - m_curve.start(m_part)) / m_curve.length(m_part)); }
double PartGraph::timeAt(double x) const { return m_curve.start(m_part) + ((x - area().left()) / area().width() - 0.12) / 0.76 * m_curve.length(m_part); }
// Logarithmic, so 0.05x to 0.1x gets as much room as 0.5x to 1x.
double PartGraph::yAt(double speed) const { return area().top() + area().height() * std::log(speed) / std::log(TimeMap::kMinSpeed); }
double PartGraph::speedAt(double y) const { return std::pow(TimeMap::kMinSpeed, std::clamp((y - area().top()) / area().height(), 0.0, 1.0)); }

bool PartGraph::hasHandle(bool second) const {
    if (m_part < 0) return false;
    const int other = second ? m_part + 1 : m_part - 1;
    const auto& parts = m_curve.parts();
    return other >= 0 && other < int(parts.size()) && m_curve.length(other) >= SpeedCurve::kMinGap && parts[other].speed > parts[m_part].speed;
}

QPointF PartGraph::handlePosition(bool second) const {
    const auto [in, out] = m_curve.ramps(m_part);
    return { xAt(second ? m_curve.end(m_part) - out : m_curve.start(m_part) + in), yAt(m_curve.parts()[m_part].speed) };
}

PartGraph::Drag PartGraph::hitTest(QPointF p) const {
    const auto distance = [&](bool second) {
        const QPointF d = handlePosition(second) - p;
        return hasHandle(second) ? std::hypot(d.x(), d.y()) : 1e9;
    };
    const double in = distance(false), out = distance(true);
    if (std::min(in, out) > 14) return Speed;
    if (std::abs(in - out) < 1) return p.x() < handlePosition(false).x() ? In : Out;     // both at the same place
    return in < out ? In : Out;
}

void PartGraph::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme::kLine, 1));
    p.setBrush(theme::kWindow);
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.drawRoundedRect(box, 8, 8);
    if (m_part < 0) {
        p.setPen(theme::kMuted);
        p.drawText(rect().adjusted(24, 12, -24, -12), Qt::AlignCenter | Qt::TextWordWrap, m_text);
        return;
    }
    const QRectF a = area();
    QFont small = font();
    small.setPixelSize(11);
    p.setFont(small);
    for (const double v : { 1.0, 0.5, 0.25, 0.1, 0.05 }) {
        p.setPen(QPen(theme::kLine, 1));
        p.drawLine(QPointF(a.left(), yAt(v)), QPointF(a.right(), yAt(v)));
        p.setPen(theme::kMuted);
        if (v > 0.05) p.drawText(QRectF(a.left(), yAt(v) + 1, 40, 14), Qt::AlignLeft | Qt::AlignVCenter, QString::number(v) + QChar(0x00D7));
    }
    const double from = xAt(m_curve.start(m_part)), to = xAt(m_curve.end(m_part));
    const auto keys = m_curve.keys();
    QPainterPath curve;
    const double first = std::max(a.left(), xAt(0)), last = std::min(a.right(), xAt(m_curve.duration()));
    for (double x = first; x <= last; x += 0.5) {
        const QPointF pt(x, yAt(TimeMap::speedFromKeys(keys, timeAt(x))));
        x == first ? curve.moveTo(pt) : curve.lineTo(pt);
    }
    p.save();
    p.setClipRect(QRectF(from, 0, to - from, height()));
    QPainterPath below = curve;
    below.lineTo(last, a.bottom());
    below.lineTo(first, a.bottom());
    below.closeSubpath();
    QLinearGradient fill(a.topLeft(), a.bottomLeft());
    fill.setColorAt(0, QColor(157, 123, 245, 80));
    fill.setColorAt(1, QColor(157, 123, 245, 14));
    p.fillPath(below, fill);
    p.restore();
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(0x5d, 0x5a, 0x6c), 2));
    p.drawPath(curve);
    p.setClipRect(QRectF(from - 1, 0, to - from + 2, height()));
    p.setPen(QPen(theme::kAccent, 2.5));
    p.drawPath(curve);
    p.setClipping(false);

    // The keyframes at both ends
    for (const int mark : { m_part - 1, m_part }) {
        if (mark < 0 || mark >= int(m_curve.marks().size())) continue;
        const double x = xAt(m_curve.marks()[mark]), y = a.bottom() + 9;
        p.setPen(QPen(theme::kMuted, 1, Qt::DashLine));
        p.drawLine(QPointF(x, a.top()), QPointF(x, y - 6));
        p.setPen(Qt::NoPen);
        p.setBrush(theme::kText);
        p.drawPolygon(QPolygonF{ { x, y - 5 }, { x + 5, y }, { x, y + 5 }, { x - 5, y } });
    }
    const double speed = m_curve.parts()[m_part].speed, y = yAt(speed);
    p.setPen(theme::kText);
    p.drawText(QRectF(from, y > a.center().y() ? y - 20 : y + 5, to - from, 15), Qt::AlignCenter, formatSpeed(speed));
    p.setPen(Qt::NoPen);
    p.setBrush(theme::kWarning);
    for (const bool second : { false, true })
        if (hasHandle(second)) p.drawEllipse(handlePosition(second), 6, 6);
}

void PartGraph::mousePressEvent(QMouseEvent* e) {
    if (m_part < 0 || e->button() != Qt::LeftButton) return;
    m_drag = hitTest(e->position());
    m_grab = (m_drag == Speed ? QPointF(0, yAt(m_curve.parts()[m_part].speed)) : handlePosition(m_drag == Out)) - e->position();
}

void PartGraph::mouseMoveEvent(QMouseEvent* e) {
    if (m_part < 0) return;
    if (m_drag == None) {
        setCursor(hitTest(e->position()) == Speed ? Qt::SizeVerCursor : Qt::SizeHorCursor);
        return;
    }
    const QPointF p = e->position() + m_grab;
    if (m_drag == Speed) {
        if (const double speed = roundSpeed(speedAt(p.y())); speed != m_curve.parts()[m_part].speed) emit speedDragged(speed);
        return;
    }
    auto [in, out] = m_curve.ramps(m_part);
    const double length = m_curve.length(m_part), at = timeAt(p.x()) - m_curve.start(m_part);
    if (m_drag == In) in = std::clamp(at, 0.0, length - out);
    else out = std::clamp(length - at, 0.0, length - in);
    emit rampsDragged(in, out);     // comes back through showPart
}

void PartGraph::mouseReleaseEvent(QMouseEvent*) {
    if (m_drag == None) return;
    m_drag = None;
    emit released();
}
