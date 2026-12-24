#include "PreviewView.h"
#include "Theme.h"

#include <QMouseEvent>
#include <QPainter>

PreviewView::PreviewView(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAccessibleName(tr("Video preview"));
}

void PreviewView::setMode(Mode mode) { m_mode = mode; unsetCursor(); update(); }
void PreviewView::setFrame(const PreviewFrame& frame) { m_frame = frame; update(); }
void PreviewView::clear() { m_frame = {}; update(); }
void PreviewView::setMessage(const QString& title, const QString& detail) { m_title = title; m_detail = detail; update(); }

QRectF PreviewView::fitted(const QRectF& area) const {
    QSizeF size = m_frame.processed.size();
    size.scale(area.size(), Qt::KeepAspectRatio);
    // Whole pixels keep the picture sharp at 100 %.
    return QRectF(QPointF(std::round(area.center().x() - size.width() / 2), std::round(area.center().y() - size.height() / 2)), size);
}

void PreviewView::label(QPainter& p, const QPointF& corner, const QString& text, bool rightAligned) const {
    QFont f = font();
    f.setPixelSize(12);
    p.setFont(f);
    const double w = p.fontMetrics().horizontalAdvance(text) + 16;
    const QRectF box(rightAligned ? corner.x() - w : corner.x(), corner.y(), w, 22);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 150));
    p.drawRoundedRect(box, 5, 5);
    p.setPen(theme::kText);
    p.drawText(box, Qt::AlignCenter, text);
}

void PreviewView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(0x0b, 0x0b, 0x0e));
    if (!hasFrame()) {
        QFont big = font();
        big.setPixelSize(18);
        p.setFont(big);
        p.setPen(theme::kText);
        p.drawText(rect().adjusted(24, 0, -24, -30), Qt::AlignCenter | Qt::TextWordWrap, m_title);
        p.setFont(font());
        p.setPen(theme::kMuted);
        p.drawText(rect().adjusted(24, 34, -24, 0), Qt::AlignCenter | Qt::TextWordWrap, m_detail);
        return;
    }
    p.setRenderHints(QPainter::SmoothPixmapTransform | QPainter::Antialiasing);
    const QRectF all = rect();
    if (m_mode == SideBySide) {
        const double half = all.width() / 2 - 2;
        const QRectF left = fitted({ 0, 0, half, all.height() }), right = fitted({ half + 4, 0, half, all.height() });
        p.drawImage(left, m_frame.original);
        p.drawImage(right, m_frame.processed);
        label(p, left.topLeft() + QPointF(10, 10), tr("Original"), false);
        label(p, right.topRight() + QPointF(-10, 10), tr("Processed"), true);
        return;
    }
    const QRectF area = fitted(all);
    p.drawImage(area, m_mode == Original ? m_frame.original : m_frame.processed);
    if (m_mode != Wipe) return;
    const double x = std::round(area.left() + area.width() * m_wipe);
    p.save();
    p.setClipRect(QRectF(area.left(), area.top(), x - area.left(), area.height()));
    p.drawImage(area, m_frame.original);
    p.restore();
    p.fillRect(QRectF(x - 1, area.top(), 2, area.height()), Qt::white);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    p.drawEllipse(QPointF(x, area.center().y()), 9, 9);
    label(p, area.topLeft() + QPointF(10, 10), tr("Original"), false);
    label(p, area.topRight() + QPointF(-10, 10), tr("Processed"), true);
}

void PreviewView::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    if (m_mode == Wipe && hasFrame()) {
        m_dragging = true;
        mouseMoveEvent(e);
    } else {
        emit clicked();
    }
}

void PreviewView::mouseMoveEvent(QMouseEvent* e) {
    if (m_mode != Wipe || !hasFrame()) return;
    setCursor(Qt::SplitHCursor);
    if (!m_dragging) return;
    const QRectF area = fitted(rect());
    m_wipe = std::clamp((e->position().x() - area.left()) / area.width(), 0.0, 1.0);
    update();
}

void PreviewView::mouseReleaseEvent(QMouseEvent*) { m_dragging = false; }
