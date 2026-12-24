#include "VideoReader.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>

namespace fm {

namespace {
constexpr double kPtsSlack = 1e-4;
}

AVPixelFormat VideoReader::chooseFormat(AVCodecContext* ctx, const AVPixelFormat* formats) {
    const auto* self = static_cast<VideoReader*>(ctx->opaque);
    for (const auto* f = formats; *f != AV_PIX_FMT_NONE; ++f)
        if (*f == self->m_hwFormat) return *f;
    // This stream (profile, chroma format or size) is not supported by the GPU decoder.
    for (const auto* f = formats; *f != AV_PIX_FMT_NONE; ++f)
        if (!(av_pix_fmt_desc_get(*f)->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *f;
    return AV_PIX_FMT_NONE;
}

VideoReader::VideoReader(const QString& path, VideoReaderOptions options) : m_path(path), m_options(options) {
    AVFormatContext* raw = nullptr;
    checkAv(avformat_open_input(&raw, path.toUtf8().constData(), nullptr, nullptr), "Could not open the video");
    m_input.reset(raw);
    checkAv(avformat_find_stream_info(raw, nullptr), "Could not read the video streams");
    const int index = checkAv(av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0), "No video stream");
    m_stream = raw->streams[index];
    for (unsigned i = 0; i < raw->nb_streams; ++i)
        if (int(i) != index) raw->streams[i]->discard = AVDISCARD_ALL;

    const AVRational rate = av_guess_frame_rate(raw, m_stream, nullptr);
    if (rate.num > 0 && rate.den > 0) m_frameDuration = av_q2d(av_inv_q(rate));
    if (m_stream->start_time != AV_NOPTS_VALUE) m_origin = double(m_stream->start_time) * av_q2d(m_stream->time_base);

    const auto* par = m_stream->codecpar;
    for (int i = 0; i < par->nb_coded_side_data; ++i)
        if (par->coded_side_data[i].type == AV_PKT_DATA_DISPLAYMATRIX) {
            const double ccw = av_display_rotation_get(reinterpret_cast<const int32_t*>(par->coded_side_data[i].data));
            if (!std::isnan(ccw)) m_rotation = ((-int(std::lround(ccw / 90.0)) * 90) % 360 + 360) % 360;
        }

    const auto* desc = av_pix_fmt_desc_get(AVPixelFormat(par->format));
    if (desc && !m_options.forceEightBit420) {
        m_layout.bits = desc->comp[0].depth > 8 ? 10 : 8;
        const bool rgb = desc->flags & AV_PIX_FMT_FLAG_RGB;
        m_layout.shiftX = rgb ? 0 : std::min<int>(desc->log2_chroma_w, 1);
        m_layout.shiftY = rgb || !m_layout.shiftX ? 0 : std::min<int>(desc->log2_chroma_h, 1);
        // Rotating 4:2:2 by 90 degrees would give 4:4:0, which encoders reject.
        if (m_rotation % 180 && m_layout.shiftX != m_layout.shiftY) m_layout.shiftY = 1;
    }

    if (m_options.width <= 0 || m_options.height <= 0) {
        const AVRational sar = av_guess_sample_aspect_ratio(raw, m_stream, nullptr);
        int w = par->width, h = par->height;
        if (sar.num > 0 && sar.den > 0) w = int(std::lround(w * av_q2d(sar)));
        if (m_rotation % 180) std::swap(w, h);
        m_options.width = w;
        m_options.height = h;
    }
    // Encoders need even sizes for subsampled chroma.
    m_options.width = std::max(2, m_options.width & ~1);
    m_options.height = std::max(2, m_options.height & ~1);

    m_packet.reset(av_packet_alloc());
    openCodec(m_options.hardware);
}

VideoReader::~VideoReader() = default;

void VideoReader::openCodec(bool hardware) {
    m_hwFormat = AV_PIX_FMT_NONE;
    m_device.reset();
    const AVCodec* codec = avcodec_find_decoder(m_stream->codecpar->codec_id);
    if (!codec) throw Error(std::string("No decoder for ") + avcodec_get_name(m_stream->codecpar->codec_id));

    if (hardware) {
        // libdav1d is preferred for software AV1, but only the native decoder can use the GPU.
        const AVCodec* native = m_stream->codecpar->codec_id == AV_CODEC_ID_AV1 ? avcodec_find_decoder_by_name("av1") : codec;
        for (int i = 0; native; ++i) {
            const AVCodecHWConfig* config = avcodec_get_hw_config(native, i);
            if (!config) break;
            if (!(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) || config->device_type != AV_HWDEVICE_TYPE_D3D11VA) continue;
            AVBufferRef* device = nullptr;
            if (av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) == 0) {
                m_device.reset(device);
                m_hwFormat = config->pix_fmt;
                codec = native;
            }
            break;
        }
    }
    m_codec.reset(avcodec_alloc_context3(codec));
    checkAv(avcodec_parameters_to_context(m_codec.get(), m_stream->codecpar), "Decoder setup failed");
    m_codec->pkt_timebase = m_stream->time_base;
    m_codec->opaque = this;
    if (m_device) {
        m_codec->hw_device_ctx = av_buffer_ref(m_device.get());
        m_codec->get_format = &VideoReader::chooseFormat;
        m_codec->extra_hw_frames = 4;
        m_codec->thread_count = 1;
    } else {
        m_codec->thread_count = m_options.threads;
    }
    if (m_options.keyframesOnly) m_codec->skip_frame = AVDISCARD_NONKEY;
    checkAv(avcodec_open2(m_codec.get(), codec, nullptr), "Could not open the decoder");
    m_draining = false;
}

double VideoReader::seconds(const AVFrame& f) const { return double(f.pts) * av_q2d(m_stream->time_base) - m_origin; }

AvFramePtr VideoReader::decodeRaw() {
    AvFramePtr frame(av_frame_alloc());
    for (;;) {
        const int got = avcodec_receive_frame(m_codec.get(), frame.get());
        if (got == 0) {
            if (frame->flags & AV_FRAME_FLAG_CORRUPT && frame->width == 0) continue;
            int64_t pts = frame->best_effort_timestamp;
            const double tb = av_q2d(m_stream->time_base);
            if (pts == AV_NOPTS_VALUE)
                pts = m_lastDecoded < 0 ? 0 : std::llround((m_lastDecoded + m_frameDuration + m_origin) / tb);
            frame->pts = pts;
            m_lastDecoded = seconds(*frame);
            return frame;
        }
        if (got == AVERROR_EOF) return nullptr;
        if (got != AVERROR(EAGAIN)) checkAv(got, "Decoding failed");

        const int read = av_read_frame(m_input.get(), m_packet.get());
        if (read < 0) {
            // Truncated files end with an I/O error: keep what was decoded.
            if (!m_draining) avcodec_send_packet(m_codec.get(), nullptr);
            else return nullptr;
            m_draining = true;
            continue;
        }
        if (m_packet->stream_index == m_stream->index) {
            const int sent = avcodec_send_packet(m_codec.get(), m_packet.get());
            // One damaged packet should not end the job. A failing GPU decoder should.
            if (sent < 0 && sent != AVERROR_INVALIDDATA && sent != AVERROR(EAGAIN)) {
                av_packet_unref(m_packet.get());
                checkAv(sent, "Decoding failed");
            }
        }
        av_packet_unref(m_packet.get());
    }
}

AvFramePtr VideoReader::decodeWithFallback() {
    try {
        auto frame = decodeRaw();
        if (frame && frame->format == m_hwFormat && m_hwFormat != AV_PIX_FMT_NONE) {
            AvFramePtr host(av_frame_alloc());
            checkAv(av_hwframe_transfer_data(host.get(), frame.get(), 0), "Reading back a GPU frame failed");
            av_frame_copy_props(host.get(), frame.get());
            host->pts = frame->pts;
            m_deliveredHardware = true;
            return host;
        }
        if (frame && m_hwFormat != AV_PIX_FMT_NONE) m_hwFormat = AV_PIX_FMT_NONE;   // decoder chose software
        if (frame || !usingHardware() || m_deliveredHardware) return frame;
        // The GPU decoder produced nothing at all: fall through to the CPU decoder.
    } catch (const Error&) {
        if (!usingHardware()) throw;
    }
    const double resume = m_lastPts;
    openCodec(false);
    if (resume < 0) {
        av_seek_frame(m_input.get(), m_stream->index, m_stream->start_time == AV_NOPTS_VALUE ? 0 : m_stream->start_time, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(m_codec.get());
        return decodeRaw();
    }
    seekRaw(resume);
    auto frame = decodeRaw();
    while (frame && seconds(*frame) <= resume + kPtsSlack) frame = decodeRaw();
    return frame;
}

bool VideoReader::seekRaw(double target) {
    const int64_t ts = std::llround((target + m_origin) / av_q2d(m_stream->time_base));
    const int result = av_seek_frame(m_input.get(), m_stream->index, ts, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(m_codec.get());
    m_draining = false;
    m_lastDecoded = -1;
    return result >= 0;
}

void VideoReader::seek(double target) {
    target = std::max(0.0, target);
    double from = target;
    for (int attempt = 0; attempt < 5; ++attempt) {
        m_pending.clear();
        if (!seekRaw(from)) seekRaw(0);
        m_lastPts = -1;
        auto current = decodeWithFallback();
        // Some containers land after the requested time: retry from further back.
        if ((!current || seconds(*current) > target + kPtsSlack) && from > 0 && !m_options.keyframesOnly) {
            from = attempt == 3 ? 0 : std::max(0.0, from - double(1 << (2 * attempt)));
            continue;
        }
        while (current && !m_options.keyframesOnly) {
            auto following = decodeWithFallback();
            if (!following) break;
            if (seconds(*following) > target + kPtsSlack) {
                m_pending.push_back(std::move(current));
                current = std::move(following);
                break;
            }
            current = std::move(following);
        }
        if (current) m_pending.push_back(std::move(current));
        return;
    }
}

std::shared_ptr<Frame> VideoReader::next() {
    for (;;) {
        AvFramePtr raw;
        if (!m_pending.empty()) {
            raw = std::move(m_pending.front());
            m_pending.pop_front();
        } else {
            raw = decodeWithFallback();
        }
        if (!raw) return nullptr;
        const double pts = seconds(*raw);
        if (m_lastPts >= 0 && pts <= m_lastPts + kPtsSlack) continue;   // duplicate timestamp
        m_lastPts = pts;
        return convert(*raw, pts);
    }
}

std::shared_ptr<Frame> VideoReader::convert(const AVFrame& raw, double pts) {
    const bool sideways = m_rotation % 180;
    const int w = sideways ? m_options.height : m_options.width;
    const int h = sideways ? m_options.width : m_options.height;
    const auto* desc = av_pix_fmt_desc_get(AVPixelFormat(raw.format));
    const bool rgb = desc->flags & AV_PIX_FMT_FLAG_RGB;
    const bool full = !rgb && (raw.color_range == AVCOL_RANGE_JPEG || raw.format == AV_PIX_FMT_YUVJ420P ||
                               raw.format == AV_PIX_FMT_YUVJ422P || raw.format == AV_PIX_FMT_YUVJ444P);

    if (!m_sws || m_swsSource[0] != raw.width || m_swsSource[1] != raw.height || m_swsSource[2] != raw.format || m_swsSource[3] != int(full)) {
        const bool resizing = w != raw.width || h != raw.height;
        const int flags = resizing ? (m_options.forceEightBit420 ? SWS_BILINEAR : SWS_BICUBIC | SWS_ACCURATE_RND) : SWS_POINT;
        m_sws.reset(sws_getContext(raw.width, raw.height, AVPixelFormat(raw.format), w, h, m_layout.avFormat(),
                                   rgb ? (SWS_BICUBIC | SWS_ACCURATE_RND) : flags, nullptr, nullptr, nullptr));
        if (!m_sws) throw Error("This pixel format is not supported.");
        const int space = raw.colorspace == AVCOL_SPC_UNSPECIFIED ? (rgb || raw.height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601) : int(raw.colorspace);
        const int* table = sws_getCoefficients(rgb ? SWS_CS_ITU709 : space);
        sws_setColorspaceDetails(m_sws.get(), table, rgb || full, table, full, 0, 1 << 16, 1 << 16);
        m_swsSource[0] = raw.width;
        m_swsSource[1] = raw.height;
        m_swsSource[2] = raw.format;
        m_swsSource[3] = full;
    }

    auto frame = (m_rotation ? m_rotatePool : m_pool).acquire(w, h, m_layout);
    uint8_t* data[4] = { frame->plane[0].data, frame->plane[1].data, frame->plane[2].data, nullptr };
    const int stride[4] = { int(frame->plane[0].step), int(frame->plane[1].step), int(frame->plane[2].step), 0 };
    checkAv(sws_scale(m_sws.get(), raw.data, raw.linesize, 0, raw.height, data, stride), "Pixel conversion failed");

    if (m_rotation) {
        auto upright = m_pool.acquire(m_options.width, m_options.height, m_layout);
        const int code = m_rotation == 90 ? cv::ROTATE_90_CLOCKWISE : m_rotation == 180 ? cv::ROTATE_180 : cv::ROTATE_90_COUNTERCLOCKWISE;
        for (int p = 0; p < 3; ++p) cv::rotate(frame->plane[p], upright->plane[p], code);
        frame = upright;
    }
    frame->pts = pts;
    frame->shotStart = -1;   // recycled frames keep old values
    frame->color.range = full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    frame->color.space = rgb ? AVCOL_SPC_BT709 : raw.colorspace;
    frame->color.primaries = raw.color_primaries;
    frame->color.transfer = raw.color_trc;
    return frame;
}

} // namespace fm
