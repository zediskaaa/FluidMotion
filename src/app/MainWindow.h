#pragma once
#include "JobQueue.h"
#include "PreviewEngine.h"
#include "PreviewView.h"
#include "Timeline.h"

#include <QMainWindow>

class PartGraph;
class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QStackedWidget;
class QToolButton;
class QTimer;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();
    ~MainWindow() override;

    void openFiles(const QStringList& paths);   ///< one file opens, several are batched

protected:
    void dragEnterEvent(QDragEnterEvent*) override;
    void dropEvent(QDropEvent*) override;
    void closeEvent(QCloseEvent*) override;
    void showEvent(QShowEvent*) override;

private:
    QWidget* buildHeader();
    QWidget* buildTransport();
    QWidget* buildSidebar();
    QWidget* buildSettingsPage();
    QWidget* buildExportBar();
    void buildShortcuts();

    void openFile(const QString& path);
    void loaded(const fm::MediaInfo& info);
    void queueBatch(const QStringList& paths);
    void showError(const QString& title, const QString& text);

    void settingsEdited();                      ///< pushes the controls to preview, labels and storage
    fm::TimeMap currentMap() const;
    fm::TimeMap mapFor(const fm::MediaInfo& info, bool wholeFile) const;
    fm::InterpolationSettings interpolation() const;
    AVRational outputFps() const;
    bool curved() const;
    bool jumps() const;                         ///< whether the arrows go to keyframes instead of frames
    void speedChosen(double value);
    void toggleKeyframe();
    void addSlowPart();
    void updateSpeedControls();
    bool automatic() const;
    /// Everything the controls, or the Auto rules, say about rendering this clip.
    fm::ExportSettings settingsFor(const fm::MediaInfo& info, const fm::TimeMap& map) const;
    fm::ExportSettings makeJob(const fm::MediaInfo& info, const fm::TimeMap& map) const;
    QString uniqueOutput(const fm::ExportSettings& job) const;
    void resetSettings();
    bool isReset() const;
    void enqueueCurrent(bool showQueue);

    void seekTo(double seconds);
    void stepFrames(int count);
    void togglePlay();
    void setTrimPoint(bool in);
    void updateSummary();
    void updateResolutions();
    void updateQueueTab();
    void probeHardware();
    void saveSettings() const;
    void restoreSettings();

    PreviewEngine* m_engine;
    JobQueue* m_queue;
    PreviewView* m_view;
    Timeline* m_timeline;
    QTimer* m_refresh;

    fm::MediaInfo m_info;
    double m_position = 0, m_in = 0, m_out = 0;
    double m_constantSpeed = 0.25;
    bool m_restoring = false;
    int m_openGeneration = 0;

    QLabel *m_fileLabel, *m_timeLabel, *m_speedLabel, *m_summary, *m_encoderNote;
    QButtonGroup *m_viewModes, *m_quality, *m_tabs, *m_presets, *m_control, *m_speedMode, *m_shape;
    QToolButton *m_playButton, *m_backButton, *m_forwardButton, *m_muteButton, *m_keyframe;
    QStackedWidget* m_pages;
    QPushButton* m_queueTab;
    QSlider *m_speed, *m_artifacts, *m_sceneSensitivity, *m_encodeQuality;
    QCheckBox *m_scene, *m_gpuDecode, *m_gpuFlow;
    QComboBox *m_mode, *m_fps, *m_resolution, *m_format, *m_audio, *m_encoder, *m_encodeSpeed;
    QLineEdit* m_folder;
    QPushButton *m_export, *m_addToQueue;
    QLabel *m_autoNote, *m_fewFrames;
    QPushButton* m_reset;
    QLabel *m_artifactsValue, *m_qualityValue;
    QWidget *m_custom, *m_customAdvanced, *m_curvePanel, *m_speedModeRow, *m_shapeRow;
    QPushButton* m_addSlow;
    PartGraph* m_graph;
    QWidget *m_advanced, *m_interpolationOptions, *m_transport;
};
