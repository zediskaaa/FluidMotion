#pragma once
#include "MediaProbe.h"
#include "SpeedPresets.h"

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

/// Source timeline: thumbnails, trim handles, playhead and, below them on the same time axis, the
/// speed graph. Wheel zooms, Shift+wheel or middle drag pans.
///
/// A "part" is the stretch between two neighbouring points, numbered by its first point.
class Timeline : public QWidget {
    Q_OBJECT
public:
    explicit Timeline(QWidget* parent = nullptr);

    void setSource(const fm::MediaInfo& info);
    void clear();
    void setPosition(double seconds);
    void setTrim(double in, double out);
    void setRampVisible(bool visible);
    /// Starts over with these points, without undo steps.
    void setKeys(std::vector<fm::SpeedKey> keys);
    const std::vector<fm::SpeedKey>& keys() const { return m_keys; }

    // Edits below can be undone.
    void applyPreset(fm::SpeedPreset preset);
    bool addSlowPart(double speed);             ///< at the playhead; false if nothing runs at normal speed any more
    bool removeSelected();
    void undo();
    void redo();
    /// Speed of the selected point or level part.
    std::optional<double> selectedSpeed() const;
    void setSelectedSpeed(double speed);
    /// Easing of the selection, or of the whole curve if nothing is selected. Empty if it is mixed.
    std::optional<fm::Ease> ease() const;
    void setEase(const fm::Ease& ease);
    bool hasSelection() const { return m_point >= 0 || m_part >= 0; }
    void clearSelection();

    // Where things are drawn, also for tests.
    QPointF pointPosition(int key) const;
    QPointF handlePosition(int part, bool second) const;

signals:
    void seekRequested(double seconds);
    void trimChanged(double in, double out);
    void keysChanged();
    void selectionChanged();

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
    QSize sizeHint() const override { return { 600, m_ramp ? 288 : 128 }; }
    QSize minimumSizeHint() const override { return { 300, m_ramp ? 228 : 128 }; }

private:
    enum Drag { None, Seek, TrimIn, TrimOut, Point, Part, Handle, Pan };
    struct Hit { Drag kind = Seek; int index = -1; bool second = false; };
    QRectF strip() const;
    QRectF graph() const;
    double xAt(double t) const;
    double timeAt(double x) const;
    double yForSpeed(double speed) const;
    double speedForY(double y) const;
    bool level(int part) const;
    bool dip(int part) const;                   ///< level and slower than what surrounds it
    std::vector<int> easedParts() const;        ///< the ramps that easing applies to
    void select(int point, int part);
    void remember(const QString& edit = {});    ///< undo step; equal names in a row count as one
    void restore(std::vector<std::vector<fm::SpeedKey>>& from, std::vector<std::vector<fm::SpeedKey>>& to);
    void dragPart(QPointF pt);
    void paintGraph(QPainter& p) const;
    Hit hitTest(QPointF p) const;
    void setView(double start, double span);
    void requestThumbnails();
    double minimumTrim() const;

    ThumbnailLoader m_loader;
    std::map<qint64, QImage> m_thumbnails;
    fm::MediaInfo m_info;
    double m_viewStart = 0, m_viewSpan = 1;
    double m_position = 0, m_in = 0, m_out = 0;
    bool m_ramp = false;
    std::vector<fm::SpeedKey> m_keys;
    int m_point = -1, m_part = -1;              ///< at most one is selected
    std::vector<std::vector<fm::SpeedKey>> m_undo, m_redo;
    QString m_lastEdit;
    Drag m_drag = None;
    Hit m_hit;
    QPointF m_press;
    std::vector<fm::SpeedKey> m_pressKeys;
    Qt::Orientations m_axis;
    double m_panStart = 0, m_panX = 0;
};
