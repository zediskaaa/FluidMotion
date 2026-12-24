#pragma once
#include "PreviewEngine.h"

#include <QWidget>

/// Shows the preview: processed, original, or both for comparison.
class PreviewView : public QWidget {
    Q_OBJECT
public:
    enum Mode { Processed, Wipe, SideBySide, Original };

    explicit PreviewView(QWidget* parent = nullptr);
    void setMode(Mode mode);
    void setFrame(const PreviewFrame& frame);
    void clear();
    void setMessage(const QString& title, const QString& detail);
    bool hasFrame() const { return !m_frame.processed.isNull(); }

signals:
    void clicked();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    QSize minimumSizeHint() const override { return { 320, 180 }; }

private:
    QRectF fitted(const QRectF& area) const;
    void label(QPainter& p, const QPointF& corner, const QString& text, bool rightAligned) const;

    PreviewFrame m_frame;
    Mode m_mode = Processed;
    double m_wipe = 0.5;
    bool m_dragging = false;
    QString m_title, m_detail;
};
