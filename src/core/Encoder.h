#pragma once
#include "Av.h"
#include "Types.h"

#include <QString>
#include <string>
#include <vector>

namespace fm {

enum class VideoCodec { H264, Hevc, ProRes };
enum class EncoderChoice { Auto, Software, Hardware };
enum class EncodeSpeed { Fast, Balanced, Best };

struct EncoderSettings {
    VideoCodec codec = VideoCodec::H264;
    EncoderChoice choice = EncoderChoice::Auto;
    EncodeSpeed speed = EncodeSpeed::Balanced;
    int quality = 80;             ///< 1..100, constant quality
    int audioBitrate = 192000;
};

struct EncoderInput {
    int width = 0, height = 0;
    AVRational fps{ 60, 1 };
    PixelLayout layout;
    ColorInfo color;
    int audioChannels = 0;        ///< 0 = no audio track
    int audioRate = 48000;
};

/// Hardware encoders that actually open on this machine. The first call probes and is slow.
const std::vector<std::string>& hardwareEncoders(VideoCodec codec);

/// Writes one video track and an optional audio track. finish() must be called for a valid file.
class Encoder {
public:
    Encoder(const QString& path, const EncoderSettings& settings, const EncoderInput& input);
    ~Encoder();

    void writeVideo(const FramePtr& frame);
    void writeAudio(const float* interleaved, int frames);
    void finish();

    const std::string& videoEncoderName() const { return m_videoName; }

private:
    bool openVideo(const std::string& name, const EncoderSettings& settings, const EncoderInput& input, std::string& error);
    void openAudio(const EncoderSettings& settings, const EncoderInput& input);
    void encode(AVCodecContext* codec, AVStream* stream, const AVFrame* frame);
    void flushAudioFrame(int samples);

    AVFormatContext* m_output = nullptr;
    CodecPtr m_video, m_audio;
    AVStream *m_videoStream = nullptr, *m_audioStream = nullptr;
    PacketPtr m_packet;
    SwsPtr m_sws;
    std::string m_videoName;
    std::vector<float> m_audioQueue;
    int64_t m_videoPts = 0, m_audioPts = 0;
    int m_audioFrameSize = 1024;
};

} // namespace fm
