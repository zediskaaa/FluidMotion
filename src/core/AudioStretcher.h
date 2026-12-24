#pragma once
#include "AudioSource.h"
#include "TimeMap.h"

namespace fm {

enum class AudioMode { PreservePitch, NaturalPitch, Mute };

/// Renders audio on the output time axis. Every position comes from the same TimeMap the video
/// uses, so the tracks cannot drift apart, including across speed ramps.
class AudioStretcher {
public:
    AudioStretcher(const QString& path, TimeMap map, AudioMode mode);

    int channels() const { return m_source.channels(); }
    void seek(double outputSeconds);
    void read(float* out, int frames);   ///< sequential, interleaved

private:
    void renderGrain();                  ///< waveform-similarity overlap-add
    void readResampled(float* out, int frames);

    static constexpr int kHop = 960;             // 20 ms
    static constexpr int kWindow = 2 * kHop;
    static constexpr int kSearch = 600;          // 12.5 ms

    AudioSource m_source;
    TimeMap m_map;
    AudioMode m_mode;
    int64_t m_position = 0;
    std::vector<float> m_window, m_overlap, m_ready, m_scratch, m_region, m_monoTarget, m_monoRegion;
    size_t m_readyOffset = 0;
    int64_t m_grain = 0;
    int64_t m_previous = -1;                     ///< source position of the previous grain
};

} // namespace fm
