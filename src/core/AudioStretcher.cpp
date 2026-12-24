#include "AudioStretcher.h"

#include <opencv2/core/cvdef.h>

#include <algorithm>
#include <cmath>

namespace fm {

AudioStretcher::AudioStretcher(const QString& path, TimeMap map, AudioMode mode)
    : m_source(path), m_map(std::move(map)), m_mode(mode), m_window(kWindow) {
    for (int i = 0; i < kWindow; ++i) m_window[i] = float(0.5 - 0.5 * std::cos(2 * CV_PI * i / kWindow));
    seek(0);
}

void AudioStretcher::seek(double outputSeconds) {
    m_position = std::llround(std::max(0.0, outputSeconds) * AudioSource::kRate);
    m_grain = m_position / kHop;
    m_previous = -1;
    m_ready.clear();
    m_overlap.assign(size_t(kHop) * channels(), 0.f);
    m_readyOffset = 0;
    if (m_mode == AudioMode::PreservePitch) {
        --m_grain;          // primes the overlap so output starts at full level
        renderGrain();
        m_ready.clear();
        renderGrain();
        m_readyOffset = size_t(m_position % kHop) * channels();
    }
}

void AudioStretcher::renderGrain() {
    const int ch = channels();
    // Grain n fades in from output n*hop, so its centre is heard one hop later.
    const double t = double(m_grain + 1) * kHop / AudioSource::kRate;
    const double sourceTime = m_map.sourceAt(t);
    const int64_t ideal = std::llround(sourceTime * AudioSource::kRate) - kHop;

    int64_t chosen = ideal;
    if (m_previous >= 0) {
        const int64_t natural = m_previous + kHop;
        if (std::llabs(natural - ideal) <= 2) {
            chosen = natural;   // original speed: seamless copy
        } else {
            m_scratch.resize(size_t(kWindow) * ch);
            m_source.read(natural, kHop, m_scratch.data());
            // Slowed down, a source offset is heard 1/speed times later: search less to stay in sync.
            const int reach = m_map.speedAt(sourceTime) < 0.4 ? kSearch / 2 : kSearch;
            const int span = kHop + 2 * reach;
            m_region.resize(size_t(span) * ch);
            m_source.read(ideal - reach, span, m_region.data());
            m_monoTarget.assign(kHop, 0.f);
            m_monoRegion.assign(span, 0.f);
            for (int i = 0; i < kHop; ++i)
                for (int c = 0; c < ch; ++c) m_monoTarget[i] += m_scratch[size_t(i) * ch + c];
            for (int i = 0; i < span; ++i)
                for (int c = 0; c < ch; ++c) m_monoRegion[i] += m_region[size_t(i) * ch + c];

            const auto score = [&](int offset, int stride) {
                float dot = 0, energy = 1e-6f;
                const float *a = m_monoTarget.data(), *b = m_monoRegion.data() + offset;
                for (int i = 0; i < kHop; i += stride) {
                    dot += a[i] * b[i];
                    energy += b[i] * b[i];
                }
                return dot / std::sqrt(energy);
            };
            int best = reach;
            float bestScore = score(best, 4);
            for (int o = 0; o <= 2 * reach; o += 4)
                if (const float s = score(o, 4); s > bestScore) { bestScore = s; best = o; }
            const int centre = best;
            bestScore = score(best, 1);
            for (int o = std::max(0, centre - 4); o <= std::min(2 * reach, centre + 4); ++o)
                if (const float s = score(o, 1); s > bestScore) { bestScore = s; best = o; }
            chosen = ideal - reach + best;
        }
    }

    m_scratch.resize(size_t(kWindow) * ch);
    m_source.read(chosen, kWindow, m_scratch.data());
    m_ready.resize(size_t(kHop) * ch);
    for (int i = 0; i < kHop; ++i)
        for (int c = 0; c < ch; ++c) {
            const size_t k = size_t(i) * ch + c;
            m_ready[k] = m_overlap[k] + m_window[i] * m_scratch[k];
            m_overlap[k] = m_window[i + kHop] * m_scratch[k + size_t(kHop) * ch];
        }
    m_readyOffset = 0;
    m_previous = chosen;
    ++m_grain;
}

void AudioStretcher::readResampled(float* out, int frames) {
    const int ch = channels();
    constexpr int kBlock = 64;
    for (int done = 0; done < frames; done += kBlock) {
        const int n = std::min(kBlock, frames - done);
        const double s0 = m_map.sourceAt(double(m_position + done) / AudioSource::kRate) * AudioSource::kRate;
        const double s1 = m_map.sourceAt(double(m_position + done + n) / AudioSource::kRate) * AudioSource::kRate;
        const int64_t base = int64_t(std::floor(s0)) - 1;
        const int span = int(std::ceil(s1) - double(base)) + 3;
        m_region.resize(size_t(span) * ch);
        m_source.read(base, span, m_region.data());
        for (int i = 0; i < n; ++i) {
            const double p = s0 + (s1 - s0) * i / n - double(base);
            const int k = int(p);
            const float f = float(p - k);
            for (int c = 0; c < ch; ++c) {
                const auto at = [&](int j) { return m_region[size_t(j) * ch + c]; };
                const float a = at(k - 1), b = at(k), d = at(k + 1), e = at(k + 2);
                *out++ = b + 0.5f * f * (d - a + f * (2 * a - 5 * b + 4 * d - e + f * (3 * (b - d) + e - a)));
            }
        }
    }
}

void AudioStretcher::read(float* out, int frames) {
    if (m_mode == AudioMode::NaturalPitch) {
        readResampled(out, frames);
        m_position += frames;
        return;
    }
    const int ch = channels();
    size_t need = size_t(frames) * ch;
    while (need) {
        if (m_readyOffset >= m_ready.size()) renderGrain();
        const size_t n = std::min(need, m_ready.size() - m_readyOffset);
        std::copy_n(m_ready.data() + m_readyOffset, n, out);
        out += n;
        need -= n;
        m_readyOffset += n;
    }
    m_position += frames;
}

} // namespace fm
