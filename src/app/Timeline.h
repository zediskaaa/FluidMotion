#pragma once
#include "MediaProbe.h"
#include "TimeMap.h"

#include <QImage>
#include <QWidget>

#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

/// Decodes small pictures for the timeline in the background.
class ThumbnailLoader : public QObject {
    Q_OBJECT
public:
    explicit ThumbnailLoader(QObject* parent = nullptr);
    ~ThumbnailLoader() override;
    /// Replaces any outstanding request. Times are in milliseconds, ascending.
    void request(const QString& path, QSize size, std::vector<qint64> times, bool exact);

signals:
    void loaded(const QString& path, qint64 time, const QImage& image);

private:
    void run();
    struct Request { QString path; QSize size; std::vector<qint64> times; bool exact; };
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::optional<Request> m_request;
    std::atomic<bool> m_interrupt = false;
    bool m_quit = false;
    std::thread m_thread;
};

/// Source timeline: thumbnails, trim handles, playhead and the editable speed curve.
/// Wheel zooms, Shift+wheel or middle drag pans.
class Timeline : public QWidget {
    Q_OBJECT
public:
    explicit Timeline(QWidget* parent = nullptr);

    void setSource(const fm::MediaInfo& info);
    void clear();
    void setPosition(double seconds);
    void setTrim(double in, double out);
    void setRampVisible(bool visible);
    void setSmooth(bool smooth) { m_smooth = smooth; update(); }
    void setKeys(std::vector<fm::SpeedKey> keys) { m_keys = std::move(keys); m_selected = -1; update(); }
    const std::vector<fm::SpeedKey>& keys() const { return m_keys; }
    bool removeSelectedKey();

signals:
    void seekRequested(double seconds);
    void trimChanged(double in, double out);
    void keysChanged();

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void leaveEvent(QEvent*) override;
    QSize sizeHint() const override { return { 600, 128 }; }
    QSize minimumSizeHint() const override { return { 300, 128 }; }

private:
    enum Drag { None, Seek, TrimIn, TrimOut, Key, Pan };
    QRectF strip() const;
    double xAt(double t) const;
    double timeAt(double x) const;
    double yForSpeed(double speed) const;
    double speedForY(double y) const;
    int keyAt(QPointF p) const;
    Drag hitTest(QPointF p) const;
    void setView(double start, double span);
    void requestThumbnails();
    double minimumTrim() const;

    ThumbnailLoader m_loader;
    std::map<qint64, QImage> m_thumbnails;
    fm::MediaInfo m_info;
    double m_viewStart = 0, m_viewSpan = 1;
    double m_position = 0, m_in = 0, m_out = 0;
    bool m_ramp = false, m_smooth = true;
    std::vector<fm::SpeedKey> m_keys;
    int m_selected = -1;
    Drag m_drag = None;
    double m_panStart = 0, m_panX = 0;
};
