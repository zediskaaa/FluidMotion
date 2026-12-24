#pragma once
#include "Av.h"

#include <QString>
#include <vector>

namespace fm {

/// Random access to an audio track as interleaved float at 48 kHz, on the video's time axis.
/// Only a sliding window is kept in memory, so requests should move mostly forward.
class AudioSource {
public:
    static constexpr int kRate = 48000;

    explicit AudioSource(const QString& path);   ///< throws fm::Error when there is no usable audio

    int channels() const { return m_channels; }
    /// Copies `count` sample frames starting at `first`. Gaps and out-of-range positions are silent.
    void read(int64_t first, int count, float* out);

private:
    bool decodeMore();
    void append(const float* samples, int64_t position, int count);
    void seekTo(int64_t position);

    InputPtr m_input;
    CodecPtr m_codec;
    SwrPtr m_swr;
    PacketPtr m_packet;
    AvFramePtr m_frame;
    AVStream* m_stream = nullptr;
    int m_channels = 2;
    double m_origin = 0;          ///< timestamp of the first video frame
    std::vector<float> m_buffer;
    std::vector<float> m_converted;
    int64_t m_bufferStart = 0;    ///< position of the first buffered sample frame
    int64_t m_nextPosition = -1;  ///< expected position of the next decoded sample frame
    bool m_eof = false, m_draining = false;
    int m_swrRate = 0, m_swrFormat = -1, m_swrChannels = 0;
};

} // namespace fm
