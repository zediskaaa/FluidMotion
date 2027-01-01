#include "Encoder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

namespace fm {

namespace {

AVCodecID codecId(VideoCodec c) {
    return c == VideoCodec::H264 ? AV_CODEC_ID_H264 : c == VideoCodec::Hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_PRORES;
}

const char* softwareEncoder(VideoCodec c) {
    return c == VideoCodec::H264 ? "libx264" : c == VideoCodec::Hevc ? "libx265" : "prores_ks";
}

/// Best input format of an encoder for the material: keep bit depth first, then chroma detail.
AVPixelFormat pickFormat(const AVCodec* codec, VideoCodec family, PixelLayout source) {
    const void* list = nullptr;
    int count = 0;
    avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_PIX_FORMAT, 0, &list, &count);
    const auto* formats = static_cast<const AVPixelFormat*>(list);
    const auto supports = [&](AVPixelFormat f) { return std::find(formats, formats + count, f) != formats + count; };
    if (family == VideoCodec::ProRes) return AV_PIX_FMT_YUV422P10LE;
    // 10-bit H.264 and 4:2:2 or 4:4:4 delivery files do not play in most players.
    if (source.bits > 8 && family == VideoCodec::Hevc)
        for (const auto f : { AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_P010LE })
            if (supports(f)) return f;
#ifdef __ANDROID__
    // The x265 in the app is the 10-bit one. The encoders of most phones only take interleaved chroma.
    if (family == VideoCodec::Hevc && !std::strcmp(codec->name, "libx265")) return AV_PIX_FMT_YUV420P10LE;
    if (std::string(codec->name).ends_with("_mediacodec")) return source.bits > 8 ? AV_PIX_FMT_NONE : AV_PIX_FMT_NV12;
#endif
    for (const auto f : { AV_PIX_FMT_YUV420P, AV_PIX_FMT_NV12 })
        if (supports(f)) return f;
    return AV_PIX_FMT_NONE;
}

void applyQuality(AVCodecContext* c, const std::string& name, const EncoderSettings& s) {
    void* p = c->priv_data;
    const double q = std::clamp(s.quality, 1, 100) / 100.0;
    const int speed = int(s.speed);
    // 100 is visually lossless, 80 is high quality, 50 is a small file.
    const int crf = int(std::lround(38 - 26 * q));
    const std::string value = std::to_string(crf);
    const auto set = [&](const char* key, const char* v) { av_opt_set(p, key, v, 0); };

    if (name == "libx264" || name == "libx265") {
#ifdef __ANDROID__
        const bool hevc = name == "libx265";
        const char* presets[] = { hevc ? "ultrafast" : "superfast", hevc ? "superfast" : "veryfast", hevc ? "veryfast" : "medium" };
#else
        const char* presets[] = { "veryfast", "medium", "slow" };
#endif
        set("preset", presets[speed]);
        set("crf", std::to_string(name == "libx265" ? crf + 2 : crf).c_str());
        if (name == "libx265") set("x265-params", "log-level=error");
    } else if (name == "prores_ks") {
        const int profile = q >= 0.85 ? 3 : q >= 0.6 ? 2 : q >= 0.3 ? 1 : 0;   // HQ, standard, LT, proxy
        av_opt_set_int(p, "profile", profile, 0);
        set("vendor", "apl0");
    } else if (name.ends_with("_nvenc")) {
        const char* presets[] = { "p2", "p5", "p7" };
        set("preset", presets[speed]);
        set("rc", "vbr");
        set("cq", value.c_str());
        c->bit_rate = 0;
    } else if (name.ends_with("_amf")) {
        const char* presets[] = { "speed", "balanced", "quality" };
        set("quality", presets[speed]);
        set("rc", "cqp");
        set("qp_i", value.c_str());
        set("qp_p", std::to_string(crf + 1).c_str());
        if (name == "h264_amf") set("qp_b", std::to_string(crf + 3).c_str());
    } else if (name.ends_with("_qsv")) {
        const char* presets[] = { "veryfast", "medium", "veryslow" };
        set("preset", presets[speed]);
        c->flags |= AV_CODEC_FLAG_QSCALE;
        c->global_quality = crf * FF_QP2LAMBDA;
    } else if (name.ends_with("_mediacodec")) {
        // Constant quality is rare on phones, so the rate follows from the size: 21 Mbit/s for 1080p60 at 80.
        const double perPixel = 0.03 * std::exp(2.2 * q) * (name.starts_with("hevc") ? 0.65 : 1.0);
        c->bit_rate = std::llround(std::clamp(double(c->width) * c->height * av_q2d(c->framerate) * perPixel, 1e6, 120e6));
        set("bitrate_mode", "vbr");
    } else if (name.ends_with("_mf")) {
        set("rate_control", "quality");
        set("quality", std::to_string(s.quality).c_str());
        set("hw_encoding", "1");
    }
}

CodecPtr createVideoCodec(const std::string& name, const EncoderSettings& s, const EncoderInput& in, bool globalHeader, std::string& error) {
    const AVCodec* codec = avcodec_find_encoder_by_name(name.c_str());
    if (!codec) { error = "not built in"; return nullptr; }
    CodecPtr c(avcodec_alloc_context3(codec));
    c->width = in.width;
    c->height = in.height;
    c->time_base = av_inv_q(in.fps);
    c->framerate = in.fps;
    c->sample_aspect_ratio = { 1, 1 };
    c->pix_fmt = pickFormat(codec, s.codec, in.layout);
    if (c->pix_fmt == AV_PIX_FMT_NONE) { error = "no matching pixel format"; return nullptr; }
    c->color_range = in.color.range;
    c->colorspace = in.color.space;
    c->color_primaries = in.color.primaries;
    c->color_trc = in.color.transfer;
    c->gop_size = std::max(12, int(std::lround(av_q2d(in.fps) * 2)));
    // MediaCodec makes that header from a dummy frame followed by an end of stream, and when that end arrives late the
    // encoder takes no frame ever again. The MP4 writer finds the header in the first packet instead.
    if (globalHeader && !name.ends_with("_mediacodec")) c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    c->thread_count = 0;
    applyQuality(c.get(), name, s);
    const int level = av_log_get_level();
    av_log_set_level(AV_LOG_QUIET);
    const int r = avcodec_open2(c.get(), codec, nullptr);
    av_log_set_level(level);
    if (r < 0) { error = avErrorString(r); return nullptr; }
    return c;
}

} // namespace

const std::vector<std::string>& hardwareEncoders(VideoCodec family) {
    static std::mutex mutex;
    static std::map<VideoCodec, std::vector<std::string>> cache;
    std::lock_guard lock(mutex);
    if (const auto it = cache.find(family); it != cache.end()) return it->second;
    auto& found = cache[family];
    if (family == VideoCodec::ProRes) return found;
    const std::string base = family == VideoCodec::H264 ? "h264" : "hevc";
    EncoderSettings s;
    s.codec = family;
    EncoderInput in;
    in.width = 1280;
    in.height = 720;
    for (const char* vendor : { "_nvenc", "_qsv", "_amf", "_mf", "_mediacodec" }) {
        std::string error;
        if (createVideoCodec(base + vendor, s, in, true, error)) found.push_back(base + vendor);
    }
    return found;
}

bool Encoder::openVideo(const std::string& name, const EncoderSettings& s, const EncoderInput& in, std::string& error) {
    m_video = createVideoCodec(name, s, in, m_output->oformat->flags & AVFMT_GLOBALHEADER, error);
    if (!m_video) return false;
    m_videoName = name;
    return true;
}

Encoder::Encoder(const Text& path, const EncoderSettings& s, const EncoderInput& in) {
    const std::string file = utf8(path);
    checkAv(avformat_alloc_output_context2(&m_output, nullptr, nullptr, file.c_str()), "Unsupported output format");
    try {
        std::string error;
        bool opened = false;
        // Small pictures encode faster on the CPU, and x264 gives better quality per bit there.
        const bool large = int64_t(in.width) * in.height >= 1280 * 720;
        if (s.choice == EncoderChoice::Hardware || (s.choice == EncoderChoice::Auto && large && s.speed != EncodeSpeed::Best))
            for (const auto& name : hardwareEncoders(s.codec))
                if ((opened = openVideo(name, s, in, error))) break;
        if (!opened && !openVideo(softwareEncoder(s.codec), s, in, error)) throw Error("The video encoder could not start: " + error);

        m_videoStream = avformat_new_stream(m_output, nullptr);
        checkAv(avcodec_parameters_from_context(m_videoStream->codecpar, m_video.get()), "Stream setup failed");
        const std::string format = m_output->oformat->name;
        const bool isoMedia = format == "mp4" || format == "mov";
        // Apple players only accept HEVC in MP4 under this tag.
        if (isoMedia && s.codec == VideoCodec::Hevc) m_videoStream->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
        m_videoStream->time_base = m_video->time_base;
        m_videoStream->avg_frame_rate = m_videoStream->r_frame_rate = in.fps;
        m_videoStream->sample_aspect_ratio = { 1, 1 };
        if (in.audioChannels > 0) openAudio(s, in);

        checkAv(avio_open(&m_output->pb, file.c_str(), AVIO_FLAG_WRITE), "Could not create the output file");
        AVDictionary* options = nullptr;
        if (isoMedia) av_dict_set(&options, "movflags", "+faststart+write_colr", 0);
        const int r = avformat_write_header(m_output, &options);
        av_dict_free(&options);
        checkAv(r, "Could not write the file header");
        m_packet.reset(av_packet_alloc());
    } catch (...) {
        if (m_output->pb) avio_closep(&m_output->pb);
        avformat_free_context(m_output);
        m_output = nullptr;
        throw;
    }
}

Encoder::~Encoder() {
    if (!m_output) return;
    if (m_output->pb) avio_closep(&m_output->pb);
    avformat_free_context(m_output);
}

void Encoder::openAudio(const EncoderSettings& s, const EncoderInput& in) {
    const bool pcm = s.codec == VideoCodec::ProRes;
    const AVCodec* codec = avcodec_find_encoder(pcm ? AV_CODEC_ID_PCM_S16LE : AV_CODEC_ID_AAC);
    if (!codec) throw Error("The audio encoder is missing.");
    m_audio.reset(avcodec_alloc_context3(codec));
    m_audio->sample_rate = in.audioRate;
    m_audio->sample_fmt = pcm ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_FLTP;
    av_channel_layout_default(&m_audio->ch_layout, in.audioChannels);
    m_audio->time_base = { 1, in.audioRate };
    if (!pcm) m_audio->bit_rate = in.audioChannels == 1 ? s.audioBitrate / 2 : s.audioBitrate;
    if (m_output->oformat->flags & AVFMT_GLOBALHEADER) m_audio->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    checkAv(avcodec_open2(m_audio.get(), codec, nullptr), "The audio encoder could not start");
    m_audioFrameSize = m_audio->frame_size > 0 ? m_audio->frame_size : 1024;
    m_audioStream = avformat_new_stream(m_output, nullptr);
    checkAv(avcodec_parameters_from_context(m_audioStream->codecpar, m_audio.get()), "Audio stream setup failed");
    m_audioStream->time_base = m_audio->time_base;
}

void Encoder::encode(AVCodecContext* codec, AVStream* stream, const AVFrame* frame) {
    const auto drain = [&] {
        for (;;) {
            const int got = avcodec_receive_packet(codec, m_packet.get());
            if (got == AVERROR(EAGAIN) || (got == AVERROR_EOF && !frame)) return;
            checkAv(got, "Encoding failed");
            if (codec == m_video.get() && m_packet->duration <= 0) m_packet->duration = 1;
            av_packet_rescale_ts(m_packet.get(), codec->time_base, stream->time_base);
            m_packet->stream_index = stream->index;
            checkAv(av_interleaved_write_frame(m_output, m_packet.get()), "Writing the output file failed");
        }
    };
    int sent = avcodec_send_frame(codec, frame);
    if (sent == AVERROR(EAGAIN)) {
        drain();
        sent = avcodec_send_frame(codec, frame);
    }
    checkAv(sent, "Encoding failed");
    drain();
}

void Encoder::writeVideo(const FramePtr& frame) {
    AvFramePtr av(av_frame_alloc());
    av->width = m_video->width;
    av->height = m_video->height;
    av->format = m_video->pix_fmt;
    if (m_video->pix_fmt == frame->layout.avFormat()) {
        // Zero copy: the encoder keeps the pooled frame alive through the buffer reference.
        for (int p = 0; p < 3; ++p) {
            av->data[p] = frame->plane[p].data;
            av->linesize[p] = int(frame->plane[p].step);
            av->buf[p] = av_buffer_create(frame->plane[p].data, frame->plane[p].step * frame->plane[p].rows,
                                          [](void* opaque, uint8_t*) { delete static_cast<FramePtr*>(opaque); },
                                          new FramePtr(frame), AV_BUFFER_FLAG_READONLY);
        }
    } else {
        checkAv(av_frame_get_buffer(av.get(), 0), "Out of memory");
        if (!m_sws) {
            m_sws.reset(sws_getContext(frame->width, frame->height, frame->layout.avFormat(), av->width, av->height,
                                       m_video->pix_fmt, SWS_BICUBIC | SWS_ACCURATE_RND, nullptr, nullptr, nullptr));
            if (!m_sws) throw Error("Pixel conversion for the encoder is not supported.");
            const bool full = frame->color.range == AVCOL_RANGE_JPEG;
            const int* table = sws_getCoefficients(SWS_CS_ITU709);
            sws_setColorspaceDetails(m_sws.get(), table, full, table, full, 0, 1 << 16, 1 << 16);
        }
        const uint8_t* data[4] = { frame->plane[0].data, frame->plane[1].data, frame->plane[2].data, nullptr };
        const int stride[4] = { int(frame->plane[0].step), int(frame->plane[1].step), int(frame->plane[2].step), 0 };
        checkAv(sws_scale(m_sws.get(), data, stride, 0, frame->height, av->data, av->linesize), "Pixel conversion failed");
    }
    av->color_range = m_video->color_range;
    av->colorspace = m_video->colorspace;
    av->color_primaries = m_video->color_primaries;
    av->color_trc = m_video->color_trc;
    av->sample_aspect_ratio = { 1, 1 };
    av->pts = m_videoPts++;
    av->duration = 1;
    encode(m_video.get(), m_videoStream, av.get());
}

void Encoder::flushAudioFrame(int samples) {
    const int ch = m_audio->ch_layout.nb_channels;
    AvFramePtr f(av_frame_alloc());
    f->nb_samples = samples;
    f->format = m_audio->sample_fmt;
    f->sample_rate = m_audio->sample_rate;
    av_channel_layout_copy(&f->ch_layout, &m_audio->ch_layout);
    checkAv(av_frame_get_buffer(f.get(), 0), "Out of memory");
    for (int c = 0; c < ch; ++c)
        for (int i = 0; i < samples; ++i) {
            const float v = std::clamp(m_audioQueue[size_t(i) * ch + c], -1.f, 1.f);
            if (m_audio->sample_fmt == AV_SAMPLE_FMT_FLTP) reinterpret_cast<float*>(f->data[c])[i] = v;
            else reinterpret_cast<int16_t*>(f->data[0])[i * ch + c] = int16_t(std::lround(v * 32767));
        }
    m_audioQueue.erase(m_audioQueue.begin(), m_audioQueue.begin() + size_t(samples) * ch);
    f->pts = m_audioPts;
    m_audioPts += samples;
    encode(m_audio.get(), m_audioStream, f.get());
}

void Encoder::writeAudio(const float* interleaved, int frames) {
    if (!m_audio) return;
    const int ch = m_audio->ch_layout.nb_channels;
    m_audioQueue.insert(m_audioQueue.end(), interleaved, interleaved + size_t(frames) * ch);
    while (m_audioQueue.size() >= size_t(m_audioFrameSize) * ch) flushAudioFrame(m_audioFrameSize);
}

void Encoder::finish() {
    if (m_audio && !m_audioQueue.empty()) flushAudioFrame(int(m_audioQueue.size() / m_audio->ch_layout.nb_channels));
    encode(m_video.get(), m_videoStream, nullptr);
    if (m_audio) encode(m_audio.get(), m_audioStream, nullptr);
    checkAv(av_write_trailer(m_output), "Finishing the output file failed");
    checkAv(avio_closep(&m_output->pb), "Closing the output file failed");
}

} // namespace fm
