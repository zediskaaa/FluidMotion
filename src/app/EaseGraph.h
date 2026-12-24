#pragma once
#include "TimeMap.h"

#include <QWidget>

#include <optional>

/// The speed graph between two keyframes, with two handles to shape it.
class EaseGraph : public QWidget {
    Q_OBJECT
public:
    explicit EaseGraph(QWidget* parent = nullptr);

    void showRamp(const fm::SpeedKey& from, const fm::SpeedKey& to);
    void showText(const QString& text);
    QPointF handlePosition(bool second) const;

signals:
    void easeDragged(const fm::Ease& ease);
    void released();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    QSize sizeHint() const override { return { 284, 168 }; }

private:
    QRectF area() const;
    QPointF at(double x, double y) const;      ///< progress in time and speed to pixels
    int nearestHandle(QPointF p) const;

    std::optional<std::pair<fm::SpeedKey, fm::SpeedKey>> m_ramp;
    QString m_text;
    int m_handle = -1;
    QPointF m_grab;
};
