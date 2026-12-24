#pragma once
#include "MediaProbe.h"
#include "SpeedCurve.h"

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
/// speed keyframes. Wheel zooms, Shift+wheel or middle drag pans.
///
/// There is no selection to keep track of: the active part is the one with the playhead.
class Timeline : public QWidget {
    Q_OBJECT
public:
    explicit Timeline(QWidget* parent = nullptr);

    void setSource(const fm::MediaInfo& info);
    void clear();
    void setPosition(double seconds);
    void setTrim(double in, double out);
    void setRampVisible(bool visible);
    const fm::SpeedCurve& curve() const { return m_curve; }
    void setCurve(fm::SpeedCurve curve);        ///< without undo steps
    /// What changes of speed apply to: the part with the playhead, if it lies between two keyframes.
    std::optional<int> activePart() const;
    std::optional<int> keyframeAtPlayhead() const { return m_curve.markAt(m_position); }

    // Edits below can be undone.
    void toggleKeyframe();                      ///< adds one at the playhead, or removes the one that is there
    void setSpeed(double speed);
    void setRamps(double in, double out);
    /// Ramps in one step. A part still at normal speed is slowed down to `slow` first, or nothing would show.
    void applyShape(double in, double out, double slow);
    void applyPreset(fm::SpeedPreset preset);
    bool addSlowPart(double speed);             ///< at the playhead; false if nothing runs at normal speed any more
    bool removeActive();                        ///< the keyframe at the playhead, or else the slow part
    void undo();
    void redo();
    void endEdit() { m_lastEdit.clear(); }      ///< the next change is an undo step of its own
    void stepKeyframe(int direction);           ///< moves the playhead to the next one, or to the end of the trimmed range

    // Where things are drawn, also for tests.
    QPointF keyframePosition(int mark) const;
    QPointF partCentre(int part) const;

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
    QSize sizeHint() const override { return { 600, m_ramp ? 170 : 128 }; }
    QSize minimumSizeHint() const override { return { 300, m_ramp ? 170 : 128 }; }

private:
    enum Drag { None, Seek, TrimIn, TrimOut, Point, Part, Pan };
    struct Hit { Drag kind = Seek; int index = -1; };
    QRectF strip() const;
    QRectF lane() const;
    double xAt(double t) const;
    double timeAt(double x) const;
    bool movable(int part) const;               ///< slow and between two keyframes
    void remember(const QString& edit = {});    ///< undo step; equal names in a row count as one
    void restore(std::vector<fm::SpeedCurve>& from, std::vector<fm::SpeedCurve>& to);
    void changed();
    void change(fm::SpeedCurve curve, const QString& edit = {});
    void paintLane(QPainter& p) const;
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
    fm::SpeedCurve m_curve;
    std::vector<fm::SpeedCurve> m_undo, m_redo;
    QString m_lastEdit;
    Drag m_drag = None;
    Hit m_hit;
    QPointF m_press;
    fm::SpeedCurve m_pressCurve;
    double m_panStart = 0, m_panX = 0;
};
