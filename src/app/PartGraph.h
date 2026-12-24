#pragma once
#include "SpeedCurve.h"

#include <QWidget>

/// The speed graph of the part between two keyframes. Its line is dragged up and down for the speed,
/// its two handles sideways for how gradually that speed comes and goes.
class PartGraph : public QWidget {
    Q_OBJECT
public:
    explicit PartGraph(QWidget* parent = nullptr);

    void showPart(const fm::SpeedCurve& curve, int part);
    void showText(const QString& text);
    /// In the widget, also for tests. The first handle belongs to the start of the part.
    QPointF handlePosition(bool second) const;
    bool hasHandle(bool second) const;

signals:
    void speedDragged(double speed);
    void rampsDragged(double in, double out);
    void released();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    QSize sizeHint() const override { return { 284, 168 }; }

private:
    enum Drag { None, In, Out, Speed };
    QRectF area() const;
    double xAt(double time) const;
    double timeAt(double x) const;
    double yAt(double speed) const;
    double speedAt(double y) const;
    Drag hitTest(QPointF p) const;

    fm::SpeedCurve m_curve;
    int m_part = -1;
    QString m_text;
    Drag m_drag = None;
    QPointF m_grab;
};

double roundSpeed(double speed);    ///< hundredths, and the usual speeds are easy to hit
