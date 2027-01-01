#include "Interpolator.h"
#include "BlockMatcher.h"

#include <opencv2/core/ocl.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <cmath>
#ifdef __aarch64__
#include <arm_neon.h>
#else
#include <emmintrin.h>
#endif

namespace fm {

namespace {

inline float sampleGray(const cv::Mat& m, float x, float y) {
    x = std::clamp(x, 0.f, float(m.cols - 1));
    y = std::clamp(y, 0.f, float(m.rows - 1));
    const int x0 = int(x), y0 = int(y);
    const int x1 = std::min(x0 + 1, m.cols - 1), y1 = std::min(y0 + 1, m.rows - 1);
    const float fx = x - float(x0), fy = y - float(y0);
    const uchar *r0 = m.ptr(y0), *r1 = m.ptr(y1);
    const float top = r0[x0] + fx * (r0[x1] - r0[x0]);
    const float bottom = r1[x0] + fx * (r1[x1] - r1[x0]);
    return top + fy * (bottom - top);
}

inline cv::Vec2f sampleFlow(const cv::Mat& m, float x, float y) {
    x = std::clamp(x, 0.f, float(m.cols - 1));
    y = std::clamp(y, 0.f, float(m.rows - 1));
    const int x0 = int(x), y0 = int(y);
    const int x1 = std::min(x0 + 1, m.cols - 1), y1 = std::min(y0 + 1, m.rows - 1);
    const float fx = x - float(x0), fy = y - float(y0);
    const auto *r0 = m.ptr<cv::Vec2f>(y0), *r1 = m.ptr<cv::Vec2f>(y1);
    const cv::Vec2f top = r0[x0] * (1 - fx) + r0[x1] * fx;
    const cv::Vec2f bottom = r1[x0] * (1 - fx) + r1[x1] * fx;
    return top * (1 - fy) + bottom * fy;
}

inline float smoothstep(float lo, float hi, float x) {
    const float f = std::clamp((x - lo) / (hi - lo), 0.f, 1.f);
    return f * f * (3 - 2 * f);
}

cv::Mat analysisLuma(const Frame& f, Quality quality) {
    const int target = quality == Quality::Fast ? 360 : quality == Quality::Balanced ? 540 : 1080;
    const int shortSide = std::min(f.width, f.height);
    const double scale = std::min(1.0, double(target) / shortSide);
    cv::Mat small = f.plane[0], out;
    if (scale < 1.0)
        cv::resize(f.plane[0], small, { std::max(16, cvRound(f.width * scale)), std::max(16, cvRound(f.height * scale)) },
                   0, 0, cv::INTER_AREA);
    if (f.layout.bits > 8) small.convertTo(out, CV_8U, 0.25);
    else out = scale < 1.0 ? small : small.clone();
    return out;
}

void denseFlow(const cv::Mat& a, const cv::Mat& b, const InterpolationSettings& s, cv::Mat& ab, cv::Mat& ba) {
    const int preset = s.quality == Quality::Fast ? cv::DISOpticalFlow::PRESET_FAST : cv::DISOpticalFlow::PRESET_MEDIUM;
    if (s.gpuFlow && openClFlowAvailable()) {
        // One command queue: concurrent callers would only contend for the device.
        static std::mutex gpuMutex;
        std::lock_guard lock(gpuMutex);
        static cv::Ptr<cv::DISOpticalFlow> dis[2];
        auto& d = dis[preset == cv::DISOpticalFlow::PRESET_MEDIUM];
        if (!d) d = cv::DISOpticalFlow::create(preset);
        cv::UMat ua, ub, flow;
        a.copyTo(ua);
        b.copyTo(ub);
        d->calc(ua, ub, flow);
        flow.copyTo(ab);
        flow.release();
        d->calc(ub, ua, flow);
        flow.copyTo(ba);
        return;
    }
    thread_local cv::Ptr<cv::DISOpticalFlow> dis[2];
    auto& d = dis[preset == cv::DISOpticalFlow::PRESET_MEDIUM];
    if (!d) d = cv::DISOpticalFlow::create(preset);
    ab.release();
    ba.release();
    d->calc(a, b, ab);
    d->calc(b, a, ba);
}

void medianFilter(cv::Mat& flow) {
    cv::Mat ch[2];
    cv::split(flow, ch);
    for (auto& c : ch) cv::medianBlur(c, c, 5);
    cv::merge(ch, 2, flow);
}

/// Forward-backward check. Pixels whose round trip does not return home are occluded or mismatched.
double hiddenMask(const cv::Mat& fwd, const cv::Mat& bwd, cv::Mat& mask) {
    mask.create(fwd.size(), CV_32F);
    size_t bad = 0;
    for (int y = 0; y < fwd.rows; ++y) {
        const auto* f = fwd.ptr<cv::Vec2f>(y);
        auto* m = mask.ptr<float>(y);
        for (int x = 0; x < fwd.cols; ++x) {
            const float tx = float(x) + f[x][0], ty = float(y) + f[x][1];
            if (tx < -0.5f || ty < -0.5f || tx > float(fwd.cols) - 0.5f || ty > float(fwd.rows) - 0.5f) {
                m[x] = 1;   // leaves the picture: not evidence of a bad estimate
                continue;
            }
            const cv::Vec2f b = sampleFlow(bwd, tx, ty);
            const float ex = f[x][0] + b[0], ey = f[x][1] + b[1];
            const float limit = 0.01f * (f[x].dot(f[x]) + b.dot(b)) + 0.5f;
            const float err = ex * ex + ey * ey;
            m[x] = std::clamp((err - limit) / (2 * limit), 0.f, 1.f);
            bad += err > 2 * limit;
        }
    }
    cv::blur(mask, mask, { 3, 3 });
    return double(bad) / double(fwd.total());
}

/// Fills gaps in a sparsely covered vector field from coarser levels (push-pull interpolation).
void normaliseAndFill(cv::Mat& acc, cv::Mat& v) {
    std::vector<cv::Mat> pyramid{ acc };
    while (std::min(pyramid.back().cols, pyramid.back().rows) > 8) {
        const auto& p = pyramid.back();
        cv::Mat next;
        cv::resize(p, next, { (p.cols + 1) / 2, (p.rows + 1) / 2 }, 0, 0, cv::INTER_AREA);
        pyramid.push_back(next);
    }
    cv::Mat coarse;
    for (int i = int(pyramid.size()) - 1; i >= 0; --i) {
        const auto& p = pyramid[i];
        cv::Mat up, out(p.size(), CV_32FC2);
        if (!coarse.empty()) cv::resize(coarse, up, p.size(), 0, 0, cv::INTER_LINEAR);
        for (int y = 0; y < p.rows; ++y) {
            const auto* s = p.ptr<cv::Vec3f>(y);
            const auto* u = up.empty() ? nullptr : up.ptr<cv::Vec2f>(y);
            auto* o = out.ptr<cv::Vec2f>(y);
            for (int x = 0; x < p.cols; ++x) {
                const float w = s[x][2];
                const cv::Vec2f own = w > 1e-6f ? cv::Vec2f(s[x][0] / w, s[x][1] / w) : cv::Vec2f(0, 0);
                if (!u) { o[x] = own; continue; }
                const float a = std::min(1.f, w * 2.f);
                o[x] = own * a + u[x] * (1 - a);
            }
        }
        coarse = out;
    }
    v = coarse;
}

/// Projects vectors along themselves to time t. `cell` is the size of an accumulator cell in pixels.
void splat(const cv::Mat& flow, const cv::Mat& hidden, const cv::Mat& doubt, float t, float sign, int cell, cv::Mat& acc) {
    const int w = acc.cols, h = acc.rows;
    const float scale = 1.f / float(cell), centre = 0.5f * scale - 0.5f;
    for (int y = cell / 2; y < flow.rows; y += cell) {
        const auto* f = flow.ptr<cv::Vec2f>(y);
        const auto* hid = hidden.ptr<float>(y);
        const auto* dbt = doubt.ptr<float>(y);
        for (int x = cell / 2; x < flow.cols; x += cell) {
            const float px = (float(x) + t * f[x][0]) * scale + centre, py = (float(y) + t * f[x][1]) * scale + centre;
            const float bx = std::floor(px), by = std::floor(py);
            const int ix = int(bx), iy = int(by);
            if (ix < 0 || iy < 0 || ix + 1 >= w || iy + 1 >= h) continue;
            const float conf = (1.f - 0.98f * hid[x]) * (1.f - 0.995f * dbt[x]);
            const float vx = sign * f[x][0], vy = sign * f[x][1];
            const float fx = px - bx, fy = py - by;
            auto* r0 = acc.ptr<cv::Vec3f>(iy) + ix;
            auto* r1 = acc.ptr<cv::Vec3f>(iy + 1) + ix;
            const auto add = [&](cv::Vec3f& c, float k) { c[0] += vx * k; c[1] += vy * k; c[2] += k; };
            add(r0[0], conf * (1 - fx) * (1 - fy));
            add(r0[1], conf * fx * (1 - fy));
            add(r1[0], conf * (1 - fx) * fy);
            add(r1[1], conf * fx * fy);
        }
    }
}

/// The picture without its local brightness, so that a flare cannot be matched by moving light around.
cv::Mat detailOf(const cv::Mat& gray) {
    cv::Mat base, detail;
    cv::blur(gray, base, { 15, 15 });
    cv::addWeighted(gray, 1, base, -1, 128, detail);
    return detail;
}

/// Replaces vectors of `flow` by those of `steady` unless they match the picture clearly better.
void keepSteadier(const cv::Mat& from, const cv::Mat& to, const cv::Mat& steady, cv::Mat& flow) {
    const auto errorOf = [&](const cv::Mat& f) {
        cv::Mat e(from.size(), CV_32F);
        for (int y = 0; y < from.rows; ++y) {
            const auto* v = f.ptr<cv::Vec2f>(y);
            const auto* g = from.ptr(y);
            auto* o = e.ptr<float>(y);
            for (int x = 0; x < from.cols; ++x) o[x] = std::abs(float(g[x]) - sampleGray(to, float(x) + v[x][0], float(y) + v[x][1]));
        }
        cv::blur(e, e, { 9, 9 });
        return e;
    };
    const cv::Mat own = errorOf(flow), other = errorOf(steady);
    cv::Mat better(from.size(), CV_8U);
    for (int y = 0; y < from.rows; ++y)
        for (int x = 0; x < from.cols; ++x) better.at<uchar>(y, x) = own.at<float>(y, x) * 1.3f + 3 < other.at<float>(y, x) ? 255 : 0;
    cv::morphologyEx(better, better, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_ELLIPSE, { 7, 7 }));
    steady.copyTo(flow, better == 0);
    medianFilter(flow);
}

/// Regions where following the motion does not lead to a similar pixel: explosions, flares, objects
/// that are too fast to track. Warping them tears the picture apart, so they get dissolved instead.
cv::Mat doubtMask(const cv::Mat& from, const cv::Mat& to, const cv::Mat& flow, const cv::Mat& hidden) {
    cv::Mat doubt(from.size(), CV_32F);
    for (int y = 0; y < from.rows; ++y) {
        const auto* f = flow.ptr<cv::Vec2f>(y);
        const auto* hid = hidden.ptr<float>(y);
        const auto* g = from.ptr(y);
        auto* d = doubt.ptr<float>(y);
        for (int x = 0; x < from.cols; ++x) {
            const float tx = float(x) + f[x][0], ty = float(y) + f[x][1];
            if (tx < 0 || ty < 0 || tx > float(to.cols - 1) || ty > float(to.rows - 1)) { d[x] = 0; continue; }
            const float error = std::abs(float(g[x]) - sampleGray(to, tx, ty));
            d[x] = std::max(hid[x] * smoothstep(8.f, 24.f, error), smoothstep(30.f, 60.f, error));
        }
    }
    // Isolated pixels are edges and noise. Regions count, with a soft border around them.
    const int size = std::max(5, std::min(from.cols, from.rows) / 36) | 1;
    cv::blur(doubt, doubt, { size, size });
    for (int y = 0; y < doubt.rows; ++y) {
        auto* d = doubt.ptr<float>(y);
        for (int x = 0; x < doubt.cols; ++x) d[x] = smoothstep(0.12f, 0.45f, d[x]);
    }
    cv::blur(doubt, doubt, { size, size });
    return doubt;
}

/// Detail that is at the same place in both frames. Flat areas do not count: a moving object crosses
/// them between the frames, and they would show through as holes.
cv::Mat fixedDetail(const cv::Mat& a, const cv::Mat& b) {
    const cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, { 5, 5 });
    cv::Mat change, contrast, other, still;
    cv::absdiff(a, b, change);
    cv::blur(change, change, { 3, 3 });
    cv::morphologyEx(a, contrast, cv::MORPH_GRADIENT, kernel);
    cv::morphologyEx(b, other, cv::MORPH_GRADIENT, kernel);
    cv::min(contrast, other, contrast);
    still = (change < 8) & (contrast > 60);
    // Letters and logos are clusters. Keep those only, then cover their immediate surroundings.
    cv::Mat density;
    cv::blur(still, density, { 9, 9 });
    still = still & (density > 90);
    cv::dilate(still, still, kernel);
    return still;
}

/// Captions, logos and HUDs do not move with the picture below them, but smooth motion fields drag
/// them along. Wherever standing still explains such detail clearly better, stand still.
void pinStillTexture(const PairMotion& m, cv::Mat& field, cv::Mat& from0, cv::Mat& from1, cv::Mat& residual) {
    cv::Mat moving, still;
    cv::absdiff(m.gray0, m.gray1, still);
    cv::blur(residual, moving, { 3, 3 });
    cv::blur(still, still, { 3, 3 });
    for (int y = 0; y < field.rows; ++y) {
        auto* v = field.ptr<cv::Vec2f>(y);
        const auto *r = moving.ptr(y), *s = still.ptr(y), *fixed = m.fixed.ptr(y);
        for (int x = 0; x < field.cols; ++x) {
            if (!fixed[x] || 2 * s[x] + 4 >= r[x]) continue;
            v[x] = { 0, 0 };
            from0.at<cv::Vec2f>(y, x) = from1.at<cv::Vec2f>(y, x) = { float(x), float(y) };
            residual.at<uchar>(y, x) = uchar(std::abs(m.gray0.at<uchar>(y, x) - m.gray1.at<uchar>(y, x)));
        }
    }
}

/// Positions in both frames that meet at time t when following the field.
void sourcePositions(const cv::Mat& field, float t, cv::Mat& from0, cv::Mat& from1) {
    from0.create(field.size(), CV_32FC2);
    from1.create(field.size(), CV_32FC2);
    for (int y = 0; y < field.rows; ++y) {
        const float* v = field.ptr<float>(y);
        float *p0 = from0.ptr<float>(y), *p1 = from1.ptr<float>(y);
        const float fy = float(y), rest = 1 - t;
        for (int x = 0; x < field.cols; ++x) {
            const float fx = float(x), vx = v[2 * x], vy = v[2 * x + 1];
            p0[2 * x] = fx - t * vx;
            p0[2 * x + 1] = fy - t * vy;
            p1[2 * x] = fx + rest * vx;
            p1[2 * x + 1] = fy + rest * vy;
        }
    }
}

/// Buffers reused between frames. Windows hands out large blocks page by page, which would take
/// longer than the calculations on them.
struct Scratch {
    cv::Mat acc, field, share, from0, from1, moved0, moved1, gone0, gone1, residual;
};
Scratch& scratch() {
    thread_local Scratch s;
    return s;
}

void sample(const cv::Mat& image, const cv::Mat& positions, cv::Mat& out) {
    cv::remap(image, out, positions, cv::noArray(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
}

/// Builds the motion field at time t and the per-pixel share of the second frame.
void intermediateField(const PairMotion& m, float t, int artifactReduction, cv::Mat& field, cv::Mat& share) {
    const int w = m.gray0.cols, h = m.gray0.rows;
    // Dense flow carries no detail below two analysis pixels, so a half-size grid loses nothing.
    const int cell = std::min(w, h) >= 480 ? 2 : 1;
    Scratch& buffers = scratch();
    cv::Mat &acc = buffers.acc, &from0 = buffers.from0, &from1 = buffers.from1, &moved0 = buffers.moved0, &moved1 = buffers.moved1;
    cv::Mat &gone0 = buffers.gone0, &gone1 = buffers.gone1, &residual = buffers.residual;
    acc.create((h + cell - 1) / cell, (w + cell - 1) / cell, CV_32FC3);
    acc.setTo(0);
    splat(m.flow01, m.hidden0, m.doubt0, t, 1.f, cell, acc);
    splat(m.flow10, m.hidden1, m.doubt1, 1 - t, -1.f, cell, acc);
    cv::Mat coarse;
    normaliseAndFill(acc, cell > 1 ? coarse : field);
    if (cell > 1) cv::resize(coarse, field, { w, h }, 0, 0, cv::INTER_LINEAR);

    const float strength = float(artifactReduction) / 100.f;
    sourcePositions(field, t, from0, from1);
    if (strength > 0) {
        sample(m.gray0, from0, moved0);
        sample(m.gray1, from1, moved1);
        cv::absdiff(moved0, moved1, residual);
        if (cv::countNonZero(m.fixed) > 0) pinStillTexture(m, field, from0, from1, residual);
    }
    sample(m.hidden0, from0, gone0);
    sample(m.hidden1, from1, gone1);
    share.create(h, w, CV_32F);
    const float right = float(w), bottom = float(h);
    for (int y = 0; y < h; ++y) {
        const float *p0 = from0.ptr<float>(y), *p1 = from1.ptr<float>(y);
        const auto *g0 = gone0.ptr<float>(y), *g1 = gone1.ptr<float>(y);
        auto* p = share.ptr<float>(y);
        const auto inside = [&](const float* at) { return (at[0] > -1.f) & (at[1] > -1.f) & (at[0] < right) & (at[1] < bottom); };
        for (int x = 0; x < w; ++x) {
            // A pixel of frame 0 that disappears is only visible in frame 0, and the reverse.
            const float w0 = (1 - t) * (1 - 0.98f * g1[x]) * (inside(p0 + 2 * x) ? 1.f : 0.001f);
            const float w1 = t * (1 - 0.98f * g0[x]) * (inside(p1 + 2 * x) ? 1.f : 0.001f);
            p[x] = w1 / std::max(w0 + w1, 1e-9f);
        }
    }

    if (strength > 0) {
        // Where the two warped frames still disagree, mixing them shows a double image. Lean
        // towards the more trustworthy one instead.
        cv::blur(residual, residual, { 5, 5 });
        const float half = 0.5f - 0.25f * strength;
        for (int y = 0; y < h; ++y) {
            auto* p = share.ptr<float>(y);
            const auto* r = residual.ptr(y);
            for (int x = 0; x < w; ++x) {
                if (r[x] <= 6) continue;
                const float k = strength * smoothstep(6.f, 24.f, r[x]);
                p[x] += k * (smoothstep(0.5f - half, 0.5f + half, p[x]) - p[x]);
            }
        }
    }
    cv::blur(share, share, { 3, 3 });
    for (int y = 0; y < h; ++y) {
        auto* p = share.ptr<float>(y);
        const auto *d0 = m.doubt0.ptr<float>(y), *d1 = m.doubt1.ptr<float>(y);
        for (int x = 0; x < w; ++x) p[x] += std::max(d0[x], d1[x]) * (t - p[x]);
    }
}

/// dst = a + (b - a) * w / 256
#ifdef __aarch64__
void mixRow(const uchar* a, const uchar* b, const int16_t* w, uchar* dst, int n, bool deep) {
    const uint16x8_t full = vdupq_n_u16(256);
    int x = 0;
    if (deep) {
        const auto *sa = reinterpret_cast<const uint16_t*>(a), *sb = reinterpret_cast<const uint16_t*>(b);
        auto* sd = reinterpret_cast<uint16_t*>(dst);
        for (; x + 8 <= n; x += 8) {
            const uint16x8_t va = vld1q_u16(sa + x), vb = vld1q_u16(sb + x), vw = vreinterpretq_u16_s16(vld1q_s16(w + x)), inv = vsubq_u16(full, vw);
            const uint32x4_t lo = vmlal_u16(vmull_u16(vget_low_u16(va), vget_low_u16(inv)), vget_low_u16(vb), vget_low_u16(vw));
            const uint32x4_t hi = vmlal_high_u16(vmull_high_u16(va, inv), vb, vw);
            vst1q_u16(sd + x, vrshrn_high_n_u32(vrshrn_n_u32(lo, 8), hi, 8));
        }
        for (; x < n; ++x) sd[x] = uint16_t((sa[x] * (256 - w[x]) + sb[x] * w[x] + 128) >> 8);
        return;
    }
    for (; x + 16 <= n; x += 16) {
        const uint8x16_t va = vld1q_u8(a + x), vb = vld1q_u8(b + x);
        const uint16x8_t w0 = vreinterpretq_u16_s16(vld1q_s16(w + x)), w1 = vreinterpretq_u16_s16(vld1q_s16(w + x + 8));
        // At most 255 * 256, which fits 16 bits.
        const uint16x8_t lo = vmlaq_u16(vmulq_u16(vmovl_u8(vget_low_u8(va)), vsubq_u16(full, w0)), vmovl_u8(vget_low_u8(vb)), w0);
        const uint16x8_t hi = vmlaq_u16(vmulq_u16(vmovl_high_u8(va), vsubq_u16(full, w1)), vmovl_high_u8(vb), w1);
        vst1q_u8(dst + x, vrshrn_high_n_u16(vrshrn_n_u16(lo, 8), hi, 8));
    }
    for (; x < n; ++x) dst[x] = uchar((a[x] * (256 - w[x]) + b[x] * w[x] + 128) >> 8);
}
#else
void mixRow(const uchar* a, const uchar* b, const int16_t* w, uchar* dst, int n, bool deep) {
    const __m128i round = _mm_set1_epi32(128), full = _mm_set1_epi16(256), zero = _mm_setzero_si128();
    const auto mix = [&](__m128i va, __m128i vb, __m128i vw) {
        const __m128i inv = _mm_sub_epi16(full, vw);
        const __m128i lo = _mm_madd_epi16(_mm_unpacklo_epi16(va, vb), _mm_unpacklo_epi16(inv, vw));
        const __m128i hi = _mm_madd_epi16(_mm_unpackhi_epi16(va, vb), _mm_unpackhi_epi16(inv, vw));
        return _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(lo, round), 8), _mm_srai_epi32(_mm_add_epi32(hi, round), 8));
    };
    int x = 0;
    if (deep) {
        const auto *sa = reinterpret_cast<const uint16_t*>(a), *sb = reinterpret_cast<const uint16_t*>(b);
        auto* sd = reinterpret_cast<uint16_t*>(dst);
        for (; x + 8 <= n; x += 8)
            _mm_storeu_si128(reinterpret_cast<__m128i*>(sd + x),
                             mix(_mm_loadu_si128(reinterpret_cast<const __m128i*>(sa + x)),
                                 _mm_loadu_si128(reinterpret_cast<const __m128i*>(sb + x)),
                                 _mm_loadu_si128(reinterpret_cast<const __m128i*>(w + x))));
        for (; x < n; ++x) sd[x] = uint16_t((sa[x] * (256 - w[x]) + sb[x] * w[x] + 128) >> 8);
        return;
    }
    for (; x + 16 <= n; x += 16) {
        const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + x));
        const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + x));
        const __m128i lo = mix(_mm_unpacklo_epi8(va, zero), _mm_unpacklo_epi8(vb, zero),
                               _mm_loadu_si128(reinterpret_cast<const __m128i*>(w + x)));
        const __m128i hi = mix(_mm_unpackhi_epi8(va, zero), _mm_unpackhi_epi8(vb, zero),
                               _mm_loadu_si128(reinterpret_cast<const __m128i*>(w + x + 8)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + x), _mm_packus_epi16(lo, hi));
    }
    for (; x < n; ++x) dst[x] = uchar((a[x] * (256 - w[x]) + b[x] * w[x] + 128) >> 8);
}
#endif

void warpPlane(const cv::Mat& a, const cv::Mat& b, const cv::Mat& field, const cv::Mat& share, float t,
               int filter, cv::Mat& dst) {
    constexpr int kStrip = 16;
    const int w = dst.cols, h = dst.rows, fw = field.cols, fh = field.rows;
    const float sx = float(w) / float(fw), sy = float(h) / float(fh);

    std::vector<int> ix(w);
    std::vector<float> fx(w);
    for (int x = 0; x < w; ++x) {
        const float p = std::clamp((float(x) + 0.5f) / sx - 0.5f, 0.f, float(fw - 1));
        ix[x] = std::min(int(p), std::max(fw - 2, 0));
        fx[x] = p - float(ix[x]);
    }

    cv::Mat map0(kStrip, w, CV_32FC2), map1(kStrip, w, CV_32FC2), warped0, warped1;
    std::vector<int16_t> weight(size_t(w) * kStrip);
    std::vector<float> row(size_t(fw) * 3);
    const bool deep = dst.depth() == CV_16U;
    // OpenCV clips cubic overshoot to 16 bits, not to the 10 bits actually in use.
    const bool clip10 = deep && filter != cv::INTER_LINEAR;

    for (int y0 = 0; y0 < h; y0 += kStrip) {
        const int rows = std::min(kStrip, h - y0);
        for (int r = 0; r < rows; ++r) {
            const int y = y0 + r;
            const float p = std::clamp((float(y) + 0.5f) / sy - 0.5f, 0.f, float(fh - 1));
            const int iy = std::min(int(p), std::max(fh - 2, 0));
            const float fy = p - float(iy);
            const int iy1 = std::min(iy + 1, fh - 1);
            const float *v0 = field.ptr<float>(iy), *v1 = field.ptr<float>(iy1);
            const auto *s0 = share.ptr<float>(iy), *s1 = share.ptr<float>(iy1);
            for (int x = 0; x < fw; ++x) {
                row[3 * x] = (v0[2 * x] + fy * (v1[2 * x] - v0[2 * x])) * sx;
                row[3 * x + 1] = (v0[2 * x + 1] + fy * (v1[2 * x + 1] - v0[2 * x + 1])) * sy;
                row[3 * x + 2] = (s0[x] + fy * (s1[x] - s0[x])) * 256.f;
            }
            float *m0 = map0.ptr<float>(r), *m1 = map1.ptr<float>(r);
            const float rest = 1 - t, py = float(y);
            auto* wr = weight.data() + size_t(r) * w;
            for (int x = 0; x < w; ++x) {
                const float *l = row.data() + 3 * ix[x], *n = row.data() + 3 * std::min(ix[x] + 1, fw - 1);
                const float f = fx[x];
                const float vx = l[0] + f * (n[0] - l[0]), vy = l[1] + f * (n[1] - l[1]);
                const float px = float(x);
                m0[2 * x] = px - t * vx;
                m0[2 * x + 1] = py - t * vy;
                m1[2 * x] = px + rest * vx;
                m1[2 * x + 1] = py + rest * vy;
                wr[x] = int16_t(l[2] + f * (n[2] - l[2]) + 0.5f);
            }
        }
        const cv::Range used(0, rows);
        cv::remap(a, warped0, map0.rowRange(used), cv::noArray(), filter, cv::BORDER_REPLICATE);
        cv::remap(b, warped1, map1.rowRange(used), cv::noArray(), filter, cv::BORDER_REPLICATE);
        if (clip10) {
            cv::min(warped0, 1023, warped0);
            cv::min(warped1, 1023, warped1);
        }
        for (int r = 0; r < rows; ++r)
            mixRow(warped0.ptr(r), warped1.ptr(r), weight.data() + size_t(r) * w, dst.ptr(y0 + r), w, deep);
    }
}

} // namespace

bool openClFlowAvailable() {
    static const bool available = [] {
        try { return cv::ocl::haveOpenCL() && cv::ocl::Device::getDefault().available(); }
        catch (const cv::Exception&) { return false; }
    }();
    return available;
}

std::string openClDeviceName() { return openClFlowAvailable() ? cv::ocl::Device::getDefault().name() : std::string(); }

double sceneCutThreshold(int sensitivity) { return 0.80 - 0.006 * std::clamp(sensitivity, 0, 100); }

double sceneCutScore(const cv::Mat& gray0, const cv::Mat& gray1) {
    const double scale = 256.0 / std::max(gray0.cols, gray0.rows);
    const cv::Size size(std::max(16, cvRound(gray0.cols * scale)), std::max(16, cvRound(gray0.rows * scale)));
    cv::Mat a, b;
    cv::resize(gray0, a, size, 0, 0, cv::INTER_AREA);
    cv::resize(gray1, b, size, 0, 0, cv::INTER_AREA);

    float ha[32] = {}, hb[32] = {};
    for (int y = 0; y < a.rows; ++y)
        for (int x = 0; x < a.cols; ++x) {
            ha[a.at<uchar>(y, x) >> 3]++;
            hb[b.at<uchar>(y, x) >> 3]++;
        }
    float common = 0;
    for (int i = 0; i < 32; ++i) common += std::min(ha[i], hb[i]);
    const double histogram = 1.0 - common / double(a.total());

    // How much of the picture motion cannot explain. This separates a cut from a fast pan.
    thread_local cv::Ptr<cv::DISOpticalFlow> dis = cv::DISOpticalFlow::create(cv::DISOpticalFlow::PRESET_FAST);
    cv::Mat flow;
    dis->calc(a, b, flow);
    const double meanA = cv::mean(a)[0], meanB = cv::mean(b)[0];
    const double n = double(a.total());
    double contrast = 0, error = 0;
    for (int y = 0; y < a.rows; ++y)
        for (int x = 0; x < a.cols; ++x)
            contrast += 0.5 * (std::abs(a.at<uchar>(y, x) - meanA) + std::abs(b.at<uchar>(y, x) - meanB));
    // The median difference is the exposure change. A mean would let one bright pop-up shift the
    // whole picture. Capping each pixel makes the affected area count, not its brightness.
    std::vector<float> difference;
    difference.reserve(a.total());
    for (int y = 0; y < a.rows; ++y)
        for (int x = 0; x < a.cols; ++x) {
            const auto v = flow.at<cv::Vec2f>(y, x);
            difference.push_back(float(a.at<uchar>(y, x)) - sampleGray(b, float(x) + v[0], float(y) + v[1]));
        }
    std::vector<float> sorted = difference;
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    const double exposure = sorted[sorted.size() / 2], cap = 1.5 * contrast / n + 4;
    for (const float d : difference) error += std::min(cap, std::abs(d - exposure));
    const double unexplained = std::min(1.0, (error / n) / (contrast / n + 4.0) * 1.5);
    return std::clamp(0.65 * unexplained + 0.35 * std::min(1.0, histogram * 1.6), 0.0, 1.0);
}

PairMotion analysePair(const Frame& a, const Frame& b, const InterpolationSettings& s) {
    PairMotion m;
    if (s.mode == InterpolationMode::Repeat) return m;
    m.gray0 = analysisLuma(a, s.quality);
    m.gray1 = analysisLuma(b, s.quality);
    if (s.sceneDetection && b.shotStart >= 0) {
        m.sceneCut = b.shotStart == 1;     // already decided while reading
        if (m.sceneCut) return m;
    } else if (s.sceneDetection) {
        m.cutScore = sceneCutScore(m.gray0, m.gray1);
        m.sceneCut = m.cutScore >= sceneCutThreshold(s.sceneSensitivity);
        if (m.sceneCut) return m;
    }
    if (s.mode == InterpolationMode::Blend) return m;

    if (s.mode == InterpolationMode::OpticalFlow) {
        denseFlow(m.gray0, m.gray1, s, m.flow01, m.flow10);
        medianFilter(m.flow01);
        medianFilter(m.flow10);
    } else {
        thread_local BlockMatcher matcher;
        matcher.estimate(m.gray0, m.gray1, m.flow01);
        matcher.estimate(m.gray1, m.gray0, m.flow10);
        // Blocks follow large jumps, but guess in flat areas, where a wrong guess tears the picture.
        // Dense flow is the steady one, so blocks have to be clearly better to be used.
        cv::Mat dense01, dense10;
        denseFlow(m.gray0, m.gray1, s, dense01, dense10);
        const cv::Mat detail0 = detailOf(m.gray0), detail1 = detailOf(m.gray1);
        keepSteadier(detail0, detail1, dense01, m.flow01);
        keepSteadier(detail1, detail0, dense10, m.flow10);
    }
    const double bad0 = hiddenMask(m.flow01, m.flow10, m.hidden0);
    const double bad1 = hiddenMask(m.flow10, m.flow01, m.hidden1);
    m.doubt0 = doubtMask(m.gray0, m.gray1, m.flow01, m.hidden0);
    m.doubt1 = doubtMask(m.gray1, m.gray0, m.flow10, m.hidden1);
    m.fixed = fixedDetail(m.gray0, m.gray1);
    m.inconsistency = 0.5 * (bad0 + bad1);
    m.reliable = m.inconsistency < 0.65;
    if (!m.reliable && s.mode == InterpolationMode::MotionCompensated) {
        // Blocks lose track of very fast or deforming motion. Dense flow often still follows it, and
        // moving pictures look far better than a crossfade.
        InterpolationSettings dense = s;
        dense.mode = InterpolationMode::OpticalFlow;
        dense.sceneDetection = false;
        PairMotion other = analysePair(a, b, dense);
        if (other.inconsistency < m.inconsistency) return other;
    }
    return m;
}

FramePtr interpolate(const FramePtr& a, const FramePtr& b, const PairMotion& motion, double t,
                     const InterpolationSettings& s, FramePool& pool) {
    if (t <= 0.002 || s.mode == InterpolationMode::Repeat) return a;
    if (t >= 0.998) return b;
    if (motion.sceneCut) return t < 0.5 ? a : b;

    auto out = pool.acquire(a->width, a->height, a->layout);
    out->color = a->color;
    out->pts = a->pts + (b->pts - a->pts) * t;

    if (s.mode == InterpolationMode::Blend || !motion.reliable) {
        const std::vector<int16_t> weight(size_t(a->width), int16_t(std::lround(t * 256)));
        for (int p = 0; p < 3; ++p)
            for (int y = 0; y < out->plane[p].rows; ++y)
                mixRow(a->plane[p].ptr(y), b->plane[p].ptr(y), weight.data(), out->plane[p].ptr(y),
                       out->plane[p].cols, a->layout.bits > 8);
        return out;
    }

    auto &field = scratch().field, &share = scratch().share;
    intermediateField(motion, float(t), s.artifactReduction, field, share);
    // Cubic sampling keeps synthesised frames as sharp as the originals between them.
    for (int p = 0; p < 3; ++p)
        warpPlane(a->plane[p], b->plane[p], field, share, float(t), p == 0 ? cv::INTER_CUBIC : cv::INTER_LINEAR, out->plane[p]);
    return out;
}

} // namespace fm
