// The Android counterpart of src/core/MediaProbe.cpp: a phone cannot start ffprobe, so the libraries are asked directly.
#include "MediaProbe.h"
#include "Av.h"
#include "Types.h"

#include <cmath>

namespace fm {

MediaInfo probeMedia(const Text& path) {
    AVFormatContext* raw = nullptr;
    if (avformat_open_input(&raw, path.c_str(), nullptr, nullptr) < 0) throw Error("This is not a video FluidMotion can read.");
    InputPtr input(raw);
    checkAv(avformat_find_stream_info(raw, nullptr), "Could not read the video");

    MediaInfo info;
    info.path = path;
    info.container = raw->iformat->long_name ? raw->iformat->long_name : raw->iformat->name;
    const auto seconds = [](int64_t value, AVRational base) { return value == AV_NOPTS_VALUE ? 0.0 : double(value) * av_q2d(base); };

    const int index = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (index < 0 || raw->streams[index]->codecpar->width <= 0) throw Error("The file has no video stream.");
    AVStream* video = raw->streams[index];
    const AVCodecParameters* par = video->codecpar;
    info.videoCodec = avcodec_get_name(par->codec_id);
    if (const char* name = av_get_pix_fmt_name(AVPixelFormat(par->format))) info.pixelFormat = name;
    if (const auto* desc = av_pix_fmt_desc_get(AVPixelFormat(par->format))) info.bitDepth = desc->comp[0].depth;
    info.codedWidth = par->width;
    info.codedHeight = par->height;
    info.frameRate = video->avg_frame_rate.den > 0 ? av_q2d(video->avg_frame_rate) : 0;
    if (info.frameRate <= 0 && video->r_frame_rate.den > 0) info.frameRate = av_q2d(video->r_frame_rate);
    info.frameCount = video->nb_frames;
    info.duration = seconds(video->duration, video->time_base);
    info.interlaced = par->field_order != AV_FIELD_UNKNOWN && par->field_order != AV_FIELD_PROGRESSIVE;
    for (int i = 0; i < par->nb_coded_side_data; ++i)
        if (par->coded_side_data[i].type == AV_PKT_DATA_DISPLAYMATRIX) {
            const double ccw = av_display_rotation_get(reinterpret_cast<const int32_t*>(par->coded_side_data[i].data));
            if (!std::isnan(ccw)) info.rotation = ((-int(std::lround(ccw / 90.0)) * 90) % 360 + 360) % 360;
        }
    const AVRational sar = av_guess_sample_aspect_ratio(raw, video, nullptr);
    info.width = sar.num > 0 && sar.den > 0 ? int(std::lround(info.codedWidth * av_q2d(sar))) : info.codedWidth;
    info.height = info.codedHeight;
    if (info.rotation % 180) std::swap(info.width, info.height);

    for (unsigned i = 0; i < raw->nb_streams; ++i) {
        const AVStream* s = raw->streams[i];
        if (s->codecpar->codec_type != AVMEDIA_TYPE_AUDIO || s->codecpar->ch_layout.nb_channels <= 0) continue;
        info.hasAudio = true;
        info.audioCodec = avcodec_get_name(s->codecpar->codec_id);
        info.audioChannels = s->codecpar->ch_layout.nb_channels;
        info.sampleRate = s->codecpar->sample_rate;
        info.audioDuration = seconds(s->duration, s->time_base);
        info.audioStart = seconds(s->start_time, s->time_base) - seconds(video->start_time, video->time_base);
        break;
    }
    if (info.duration <= 0) info.duration = seconds(raw->duration, AV_TIME_BASE_Q);
    if (info.duration <= 0 && info.frameCount > 0 && info.frameRate > 0) info.duration = double(info.frameCount) / info.frameRate;
    if (info.duration <= 0) throw Error("The length of this video is unknown.");
    return info;
}

} // namespace fm
