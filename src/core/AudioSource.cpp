#include "AudioSource.h"
#include "Types.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fm {

AudioSource::AudioSource(const QString& path) {
    AVFormatContext* raw = nullptr;
    checkAv(avformat_open_input(&raw, path.toUtf8().constData(), nullptr, nullptr), "Could not open the audio");
    m_input.reset(raw);
    checkAv(avformat_find_stream_info(raw, nullptr), "Could not read the audio stream");
    const int video = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video >= 0 && raw->streams[video]->start_time != AV_NOPTS_VALUE)
        m_origin = double(raw->streams[video]->start_time) * av_q2d(raw->streams[video]->time_base);
    // Same track as the metadata reader reports: the first one.
    int index = -1;
    for (unsigned i = 0; i < raw->nb_streams; ++i) {
        const bool audio = raw->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && raw->streams[i]->codecpar->ch_layout.nb_channels > 0;
        if (audio && index < 0) index = int(i);
        else raw->streams[i]->discard = AVDISCARD_ALL;
    }
    if (index < 0) throw Error("No audio stream");
    m_stream = raw->streams[index];
    const AVCodec* codec = avcodec_find_decoder(m_stream->codecpar->codec_id);
    if (!codec) throw Error("No decoder for the audio stream");
    m_codec.reset(avcodec_alloc_context3(codec));
    checkAv(avcodec_parameters_to_context(m_codec.get(), m_stream->codecpar), "Audio decoder setup failed");
    m_codec->pkt_timebase = m_stream->time_base;
    checkAv(avcodec_open2(m_codec.get(), codec, nullptr), "Could not open the audio decoder");
    m_channels = m_codec->ch_layout.nb_channels == 1 ? 1 : 2;
    m_packet.reset(av_packet_alloc());
    m_frame.reset(av_frame_alloc());
}

void AudioSource::seekTo(int64_t position) {
    // Start a little early: many codecs need a few packets to settle.
    const double t = std::max(0.0, double(position) / kRate - 0.15) + m_origin;
    const int64_t ts = std::llround(t / av_q2d(m_stream->time_base));
    if (av_seek_frame(m_input.get(), m_stream->index, ts, AVSEEK_FLAG_BACKWARD) < 0)
        av_seek_frame(m_input.get(), m_stream->index, 0, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(m_codec.get());
    m_swr.reset();
    m_buffer.clear();
    m_bufferStart = position;
    m_nextPosition = -1;
    m_eof = m_draining = false;
}

void AudioSource::append(const float* samples, int64_t position, int count) {
    int64_t end = m_bufferStart + int64_t(m_buffer.size() / m_channels);
    if (position < end) {   // before the window, or overlapping it
        const int64_t skip = std::min<int64_t>(end - position, count);
        samples += skip * m_channels;
        position += skip;
        count -= int(skip);
    }
    if (count <= 0) return;
    if (position > end) m_buffer.resize(m_buffer.size() + size_t(position - end) * m_channels, 0.f);
    m_buffer.insert(m_buffer.end(), samples, samples + size_t(count) * m_channels);
}

bool AudioSource::decodeMore() {
    while (!m_eof) {
        const int got = avcodec_receive_frame(m_codec.get(), m_frame.get());
        if (got == AVERROR(EAGAIN)) {
            if (av_read_frame(m_input.get(), m_packet.get()) < 0) {
                if (m_draining) break;
                m_draining = true;
                avcodec_send_packet(m_codec.get(), nullptr);
                continue;
            }
            if (m_packet->stream_index == m_stream->index) avcodec_send_packet(m_codec.get(), m_packet.get());
            av_packet_unref(m_packet.get());
            continue;
        }
        if (got < 0) break;

        const auto& f = *m_frame;
        if (!m_swr || m_swrRate != f.sample_rate || m_swrFormat != f.format || m_swrChannels != f.ch_layout.nb_channels) {
            AVChannelLayout out;
            av_channel_layout_default(&out, m_channels);
            SwrContext* swr = nullptr;
            AVChannelLayout in = f.ch_layout;
            if (in.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&in, f.ch_layout.nb_channels);
            const int r = swr_alloc_set_opts2(&swr, &out, AV_SAMPLE_FMT_FLT, kRate, &in, AVSampleFormat(f.format), f.sample_rate, 0, nullptr);
            m_swr.reset(swr);
            if (r < 0 || swr_init(swr) < 0) throw Error("Audio conversion is not supported for this file.");
            m_swrRate = f.sample_rate;
            m_swrFormat = f.format;
            m_swrChannels = f.ch_layout.nb_channels;
            m_nextPosition = -1;
        }
        const int64_t delay = swr_get_delay(m_swr.get(), kRate);
        const int capacity = swr_get_out_samples(m_swr.get(), f.nb_samples);
        m_converted.resize(size_t(std::max(capacity, 1)) * m_channels);
        auto* out = reinterpret_cast<uint8_t*>(m_converted.data());
        const int produced = swr_convert(m_swr.get(), &out, capacity, const_cast<const uint8_t**>(f.extended_data), f.nb_samples);
        if (produced < 0) throw Error("Audio conversion failed.");

        if (f.best_effort_timestamp != AV_NOPTS_VALUE) {
            const double t = double(f.best_effort_timestamp) * av_q2d(m_stream->time_base) - m_origin;
            const int64_t stamped = std::llround(t * kRate) - delay;
            // Follow the timestamps across real gaps, ignore rounding jitter.
            if (m_nextPosition < 0 || std::llabs(stamped - m_nextPosition) > kRate / 50) m_nextPosition = stamped;
        } else if (m_nextPosition < 0) {
            m_nextPosition = 0;
        }
        append(m_converted.data(), m_nextPosition, produced);
        m_nextPosition += produced;
        return true;
    }
    m_eof = true;
    return false;
}

void AudioSource::read(int64_t first, int count, float* out) {
    std::fill(out, out + size_t(count) * m_channels, 0.f);
    if (first < 0) {
        const int skip = int(std::min<int64_t>(-first, count));
        first += skip;
        out += size_t(skip) * m_channels;
        count -= skip;
    }
    if (count <= 0) return;

    int64_t end = m_bufferStart + int64_t(m_buffer.size() / m_channels);
    if (m_eof && m_nextPosition >= 0 && first >= end) return;   // past the end of the track
    if (first < m_bufferStart || first > end + kRate * 5 || (m_nextPosition < 0 && !m_eof)) seekTo(first);
    while (m_bufferStart + int64_t(m_buffer.size() / m_channels) < first + count && decodeMore()) {}
    end = m_bufferStart + int64_t(m_buffer.size() / m_channels);

    const int64_t available = std::min<int64_t>(end - first, count);
    if (available > 0)
        std::memcpy(out, m_buffer.data() + size_t(first - m_bufferStart) * m_channels, size_t(available) * m_channels * sizeof(float));

    // Keep half a second of history for the overlap search.
    const int64_t drop = first - kRate / 2 - m_bufferStart;
    if (drop > kRate) {
        const int64_t have = int64_t(m_buffer.size() / m_channels);
        const int64_t n = std::min(drop, have);
        m_buffer.erase(m_buffer.begin(), m_buffer.begin() + n * m_channels);
        m_bufferStart += n;
    }
}

} // namespace fm
