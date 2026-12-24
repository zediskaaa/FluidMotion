#pragma once
#include "Av.h"
#include "Types.h"

#include <QString>
#include <deque>

namespace fm {

struct VideoReaderOptions {
    int width = 0, height = 0;          ///< output size after rotation, 0 = display size of the source
    bool hardware = true;               ///< try D3D11VA, fall back to the CPU decoder
    bool forceEightBit420 = false;      ///< cheaper frames for preview and thumbnails
    bool keyframesOnly = false;         ///< fast approximate access for thumbnails
    int threads = 0;
};

/// Decodes frames in presentation order as upright, square-pixel planar YUV.
class VideoReader {
public:
    VideoReader(const QString& path, VideoReaderOptions options);
    ~VideoReader();

    /// The next call to next() returns the frame on screen at `seconds`.
    void seek(double seconds);
    /// nullptr at the end of the stream.
    std::shared_ptr<Frame> next();

    int width() const { return m_options.width; }
    int height() const { return m_options.height; }
    PixelLayout layout() const { return m_layout; }
    bool usingHardware() const { return m_hwFormat != AV_PIX_FMT_NONE; }
    double nominalFrameDuration() const { return m_frameDuration; }

private:
    void openCodec(bool hardware);
    AvFramePtr decodeRaw();              ///< next decoded frame with a valid pts, or null
    AvFramePtr decodeWithFallback();
    bool seekRaw(double seconds);
    std::shared_ptr<Frame> convert(const AVFrame& raw, double pts);
    double seconds(const AVFrame& f) const;
    static AVPixelFormat chooseFormat(AVCodecContext* ctx, const AVPixelFormat* formats);

    QString m_path;
    VideoReaderOptions m_options;
    InputPtr m_input;
    CodecPtr m_codec;
    BufferPtr m_device;
    AVPixelFormat m_hwFormat = AV_PIX_FMT_NONE;
    AVStream* m_stream = nullptr;
    PacketPtr m_packet;
    SwsPtr m_sws;
    int m_swsSource[4] = { -1, -1, -1, -1 };   ///< width, height, format, range of the current converter
    PixelLayout m_layout;
    FramePool m_pool{ 6 }, m_rotatePool{ 2 };
    std::deque<AvFramePtr> m_pending;
    int m_rotation = 0;
    double m_origin = 0, m_frameDuration = 1.0 / 30, m_lastPts = -1, m_lastDecoded = -1;
    bool m_draining = false, m_deliveredHardware = false;
};

} // namespace fm
