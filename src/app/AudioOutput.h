#pragma once
#include <atomic>
#include <functional>
#include <thread>

/// Pull-based stereo or mono playback through the Windows wave API. Its position is the playback clock.
class AudioOutput {
public:
    using Pull = std::function<void(float* out, int frames)>;

    ~AudioOutput() { stop(); }
    bool start(int channels, int rate, Pull pull);   ///< starts paused; false when there is no device
    void setPaused(bool paused);
    void stop();
    double playedSeconds() const;

private:
    void run();

    void* m_device = nullptr;
    void* m_event = nullptr;
    int m_channels = 2, m_rate = 48000;
    Pull m_pull;
    std::atomic<bool> m_stop = false;
    std::thread m_thread;
};
