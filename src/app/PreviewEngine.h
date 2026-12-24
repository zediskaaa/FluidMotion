#pragma once
#include "AudioStretcher.h"
#include "MediaProbe.h"
#include "RenderPipeline.h"

#include <QImage>
#include <QObject>
#include <QSize>

#include <chrono>
#include <condition_variable>
#include <optional>

/// What the preview renders. The same values are handed to the exporter.
struct PreviewSettings {
    fm::TimeMap map;
    AVRational fps{ 60, 1 };
    fm::InterpolationSettings interpolation;
    fm::AudioMode audio = fm::AudioMode::PreservePitch;
    bool hardwareDecoding = true;
};

struct PreviewFrame {
    QImage processed, original;
    double sourceTime = 0;
};
Q_DECLARE_METATYPE(PreviewFrame)

/// Renders the live preview with the export engine: single frames while paused, and the full
/// parallel pipeline with audio while playing.
class PreviewEngine : public QObject {
    Q_OBJECT
public:
    explicit PreviewEngine(QObject* parent = nullptr);
    ~PreviewEngine() override;

    void setSource(const fm::MediaInfo& info);
    void clearSource();
    void setSettings(const PreviewSettings& settings) { m_settings = settings; }
    void setMuted(bool muted) { m_muted = muted; }

    void showFrame(double sourceTime);
    void play(double fromSourceTime);
    void pause();
    bool isPlaying() const { return m_playing; }

signals:
    void frameReady(const PreviewFrame& frame);
    void playingChanged(bool playing);
    void reachedEnd();
    void failed(const QString& message);

private:
    struct StillRequest {
        QString path;
        QSize size;
        double sourceTime;
        PreviewSettings settings;
    };
    void stillLoop();
    void playLoop(StillRequest request, bool withAudio);
    bool gpuDecoding() const;
    /// What a busy computer managed last time, so that the next playback starts right.
    int m_economy = 0;
    std::chrono::steady_clock::time_point m_economySet;
    void deliver(PreviewFrame frame);
    static QSize previewSize(const fm::MediaInfo& info);

    fm::MediaInfo m_info;
    PreviewSettings m_settings;
    std::atomic<bool> m_muted = false;
    bool m_playing = false;

    std::thread m_stillThread;
    std::mutex m_stillMutex;
    std::condition_variable m_stillWake;
    std::optional<StillRequest> m_stillRequest;
    bool m_quit = false;

    std::thread m_playThread;
    std::atomic<bool> m_stopPlayback = false;
    int m_playGeneration = 0;

    std::mutex m_deliverMutex;
    std::optional<PreviewFrame> m_latest;    ///< newest frame not yet shown, so the UI never falls behind
};
