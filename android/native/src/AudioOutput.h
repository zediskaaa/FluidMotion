#pragma once
#include <aaudio/AAudio.h>

#include <atomic>
#include <functional>
#include <thread>
#include <vector>

/// Plays sound and tells how much of it was heard. While paused the stream goes on with silence, which is not counted:
/// stopping and starting it takes too long for a preview that waits for a few frames.
class AudioOutput {
public:
    using Pull = std::function<void(float* out, int frames)>;
    ~AudioOutput() { stop(); }

    bool start(int channels, int rate, Pull pull);
    void stop();
    void setPaused(bool paused) { m_paused = paused; }
    /// Seconds of sound that were audible at `nanoseconds` on the monotonic clock. Negative when unknown.
    double playedSeconds(int64_t nanoseconds) const;
    double latency() const;

private:
    static aaudio_data_callback_result_t callback(AAudioStream*, void* self, void* data, int32_t frames);
    void fill();

    AAudioStream* m_stream = nullptr;
    int m_channels = 2, m_rate = 48000;
    Pull m_pull;
    std::vector<float> m_ring;
    std::atomic<int64_t> m_read = 0, m_written = 0, m_silent = 0;      ///< sample frames
    std::atomic<bool> m_paused = true, m_stop = false;
    std::thread m_thread;
};
