#include "AudioOutput.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>

namespace {
constexpr int kRing = 12000, kBlock = 960;      // a quarter of a second at 48 kHz, filled in pieces of 20 ms
}

bool AudioOutput::start(int channels, int rate, Pull pull) {
    stop();
    m_channels = channels;
    m_rate = rate;
    m_pull = std::move(pull);
    m_ring.assign(size_t(kRing) * channels, 0.f);
    m_read = m_written = m_silent = 0;
    m_paused = true;
    m_stop = false;

    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder, channels);
    AAudioStreamBuilder_setSampleRate(builder, rate);
    AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_MOVIE);
    AAudioStreamBuilder_setDataCallback(builder, &AudioOutput::callback, this);
    const aaudio_result_t opened = AAudioStreamBuilder_openStream(builder, &m_stream);
    AAudioStreamBuilder_delete(builder);
    if (opened != AAUDIO_OK) { m_stream = nullptr; return false; }
    m_thread = std::thread([this] { fill(); });
    if (AAudioStream_requestStart(m_stream) != AAUDIO_OK) { stop(); return false; }
    return true;
}

void AudioOutput::fill() {
    std::vector<float> block(size_t(kBlock) * m_channels);
    while (!m_stop) {
        if (m_written - m_read > kRing - kBlock) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        m_pull(block.data(), kBlock);
        const int64_t at = m_written % kRing;
        const int first = int(std::min<int64_t>(kBlock, kRing - at));
        std::memcpy(m_ring.data() + at * m_channels, block.data(), size_t(first) * m_channels * sizeof(float));
        std::memcpy(m_ring.data(), block.data() + size_t(first) * m_channels, size_t(kBlock - first) * m_channels * sizeof(float));
        m_written += kBlock;
    }
}

aaudio_data_callback_result_t AudioOutput::callback(AAudioStream*, void* opaque, void* data, int32_t frames) {
    auto* self = static_cast<AudioOutput*>(opaque);
    auto* out = static_cast<float*>(data);
    const int ch = self->m_channels;
    const int64_t from = self->m_read;
    const int n = self->m_paused ? 0 : int(std::min<int64_t>(frames, self->m_written - from));
    for (int i = 0; i < n; ++i) std::memcpy(out + size_t(i) * ch, self->m_ring.data() + ((from + i) % kRing) * ch, size_t(ch) * sizeof(float));
    std::fill(out + size_t(n) * ch, out + size_t(frames) * ch, 0.f);
    self->m_read = from + n;
    self->m_silent += frames - n;
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

double AudioOutput::playedSeconds(int64_t nanoseconds) const {
    int64_t frame = 0, time = 0;
    if (!m_stream || AAudioStream_getTimestamp(m_stream, CLOCK_MONOTONIC, &frame, &time) != AAUDIO_OK) return -1;
    const double heard = double(frame - m_silent) / m_rate + double(nanoseconds - time) * 1e-9;
    return std::clamp(heard, 0.0, double(m_read) / m_rate);
}

double AudioOutput::latency() const {
    int64_t frame = 0, time = 0;
    if (!m_stream || AAudioStream_getTimestamp(m_stream, CLOCK_MONOTONIC, &frame, &time) != AAUDIO_OK) return 0.05;
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const double audible = double(frame) / m_rate + double(now.tv_sec * 1'000'000'000LL + now.tv_nsec - time) * 1e-9;
    return std::clamp(double(AAudioStream_getFramesWritten(m_stream)) / m_rate - audible, 0.0, 0.4);
}

void AudioOutput::stop() {
    m_stop = true;
    if (m_stream) {
        AAudioStream_requestStop(m_stream);
        AAudioStream_close(m_stream);       // waits for a callback that is running
        m_stream = nullptr;
    }
    if (m_thread.joinable()) m_thread.join();
}
