#pragma once
#include "ExportJob.h"
#include "MediaProbe.h"

#include <android/native_window.h>

#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

/// The live preview, made with the same engine as the export: single frames while paused, and the whole pipeline with
/// sound while playing. The counterpart of PreviewEngine on the desktop, drawing into a surface of the app.
class PreviewPlayer {
public:
    enum Compare { Processed, Wipe, Original };

    PreviewPlayer();
    ~PreviewPlayer();

    void setWindow(ANativeWindow* window);          ///< takes the reference; null when the surface goes away
    void setSource(const fm::MediaInfo& info);      ///< an empty path releases the file
    void setJob(const fm::ExportSettings& job);
    void setMuted(bool muted) { m_muted = muted; }
    void setCompare(Compare mode, float split);

    void showFrame(double sourceTime);
    void play(double fromSourceTime);
    void pause();

    bool playing() const { return m_playing; }
    double position() const { return m_position; }
    bool takeEnded() { return m_ended.exchange(false); }
    std::string takeError();
    /// Frames shown, skipped because they came too late, and pauses to wait for more, since playback began.
    struct Statistics { int shown = 0, skipped = 0, waits = 0; double rate = 0; int width = 0, height = 0; };
    Statistics statistics() const;

private:
    struct StillRequest {
        fm::MediaInfo info;
        fm::ExportSettings job;
        double sourceTime = 0;
    };
    void stillLoop();
    void playLoop(StillRequest request);
    void show(const fm::FramePtr& processed, const fm::FramePtr& original);
    void draw();                                    ///< the last frame again; m_windowMutex is held
    void fail(const char* message);

    fm::MediaInfo m_info;
    fm::ExportSettings m_job;

    std::mutex m_windowMutex;
    ANativeWindow* m_window = nullptr;
    fm::FramePtr m_processed, m_original;
    Compare m_compare = Processed;
    float m_split = 0.5f;
    class Converter;
    std::unique_ptr<Converter> m_converter, m_otherConverter;
    std::vector<uint8_t> m_other;

    std::mutex m_stillMutex;
    std::condition_variable m_stillWake;
    std::optional<StillRequest> m_stillRequest;
    bool m_quit = false;
    std::thread m_stillThread;

    std::thread m_playThread;
    std::atomic<bool> m_stopPlayback = false, m_playing = false, m_muted = false, m_ended = false;
    std::atomic<double> m_position = 0;
    std::atomic<int> m_shown = 0, m_skipped = 0, m_waits = 0;
    std::atomic<double> m_rate = 0;
    /// What this phone managed last time, so that the next playback starts right.
    int m_economy = 0, m_sizeStep = 0;

    mutable std::mutex m_errorMutex;
    std::string m_error;
};
