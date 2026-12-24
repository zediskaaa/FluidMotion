#include "Interpolator.h"
#include "BlockMatcher.h"

#include <opencv2/core/ocl.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <cmath>
#include <emmintrin.h>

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
void splat(const cv::Mat& flow, const cv::Mat& hidden, float t, float sign, int cell, cv::Mat& acc) {
    const int w = acc.cols, h = acc.rows;
    const float scale = 1.f / float(cell), centre = 0.5f * scale - 0.5f;
    for (int y = cell / 2; y < flow.rows; y += cell) {
        const auto* f = flow.ptr<cv::Vec2f>(y);
        const auto* hid = hidden.ptr<float>(y);
        for (int x = cell / 2; x < flow.cols; x += cell) {
            const float px = (float(x) + t * f[x][0]) * scale + centre, py = (float(y) + t * f[x][1]) * scale + centre;
            const float bx = std::floor(px), by = std::floor(py);
            const int ix = int(bx), iy = int(by);
            if (ix < 0 || iy < 0 || ix + 1 >= w || iy + 1 >= h) continue;
            const float conf = 1.f - 0.98f * hid[x];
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

/// Captions, logos and HUDs do not move with the picture below them, but smooth motion fields drag
/// them along. Wherever standing still explains both frames clearly better, stand still.
void pinStillTexture(const PairMotion& m, float t, cv::Mat& field) {
    cv::Mat moving(field.size(), CV_32F), still;
    cv::absdiff(m.gray0, m.gray1, still);
    still.convertTo(still, CV_32F);
    for (int y = 0; y < field.rows; ++y) {
        const auto* v = field.ptr<cv::Vec2f>(y);
        auto* r = moving.ptr<float>(y);
        for (int x = 0; x < field.cols; ++x)
            r[x] = std::abs(sampleGray(m.gray0, float(x) - t * v[x][0], float(y) - t * v[x][1]) -
                            sampleGray(m.gray1, float(x) + (1 - t) * v[x][0], float(y) + (1 - t) * v[x][1]));
    }
    cv::blur(moving, moving, { 3, 3 });
    cv::blur(still, still, { 3, 3 });
    for (int y = 0; y < field.rows; ++y) {
        auto* v = field.ptr<cv::Vec2f>(y);
        const auto *r = moving.ptr<float>(y), *s = still.ptr<float>(y);
        for (int x = 0; x < field.cols; ++x)
            if (2 * s[x] + 4 < r[x]) v[x] = { 0, 0 };
    }
}

/// Builds the motion field at time t and the per-pixel share of the second frame.
void intermediateField(const PairMotion& m, float t, int artifactReduction, cv::Mat& field, cv::Mat& share) {
    const int w = m.gray0.cols, h = m.gray0.rows;
    // Dense flow carries no detail below two analysis pixels, so a half-size grid loses nothing.
    const int cell = std::min(w, h) >= 480 ? 2 : 1;
    cv::Mat acc = cv::Mat::zeros((h + cell - 1) / cell, (w + cell - 1) / cell, CV_32FC3);
    splat(m.flow01, m.hidden0, t, 1.f, cell, acc);
    splat(m.flow10, m.hidden1, 1 - t, -1.f, cell, acc);
    normaliseAndFill(acc, field);
    if (cell > 1) cv::resize(field, field, { w, h }, 0, 0, cv::INTER_LINEAR);

    const float strength = float(artifactReduction) / 100.f;
    if (strength > 0) pinStillTexture(m, t, field);
    cv::Mat residual(h, w, CV_32F);
    share.create(h, w, CV_32F);
    for (int y = 0; y < h; ++y) {
        auto* v = field.ptr<cv::Vec2f>(y);
        auto* p = share.ptr<float>(y);
        auto* r = residual.ptr<float>(y);
        for (int x = 0; x < w; ++x) {
            const float x0 = float(x) - t * v[x][0], y0 = float(y) - t * v[x][1];
            const float x1 = float(x) + (1 - t) * v[x][0], y1 = float(y) + (1 - t) * v[x][1];
            const auto inside = [&](float a, float b) {
                return a > -1.f && b > -1.f && a < float(w) && b < float(h);
            };
            const auto hidden = [&](const cv::Mat& mask, float a, float b) {
                return mask.at<float>(std::clamp(cvRound(b), 0, h - 1), std::clamp(cvRound(a), 0, w - 1));
            };
            // A pixel of frame 0 that disappears is only visible in frame 0, and the reverse.
            float w0 = (1 - t) * (1 - 0.98f * hidden(m.hidden1, x1, y1));
            float w1 = t * (1 - 0.98f * hidden(m.hidden0, x0, y0));
            if (!inside(x0, y0)) w0 *= 0.001f;
            if (!inside(x1, y1)) w1 *= 0.001f;
            p[x] = w1 / std::max(w0 + w1, 1e-9f);
            r[x] = std::abs(sampleGray(m.gray0, x0, y0) - sampleGray(m.gray1, x1, y1));
        }
    }

    if (strength > 0) {
        // Where the two warped frames still disagree, mixing them shows a double image. Lean
        // towards the more trustworthy one instead.
        cv::blur(residual, residual, { 5, 5 });
        const float half = 0.5f - 0.42f * strength;
        for (int y = 0; y < h; ++y) {
            auto* p = share.ptr<float>(y);
            const auto* r = residual.ptr<float>(y);
            for (int x = 0; x < w; ++x) {
                const float k = strength * smoothstep(6.f, 24.f, r[x]);
                p[x] += k * (smoothstep(0.5f - half, 0.5f + half, p[x]) - p[x]);
            }
        }
    }
    cv::blur(share, share, { 3, 3 });
}

/// dst = a + (b - a) * w / 256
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
    std::vector<cv::Vec3f> row(fw);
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
            const auto *v0 = field.ptr<cv::Vec2f>(iy), *v1 = field.ptr<cv::Vec2f>(iy1);
            const auto *s0 = share.ptr<float>(iy), *s1 = share.ptr<float>(iy1);
            for (int x = 0; x < fw; ++x)
                row[x] = { (v0[x][0] + fy * (v1[x][0] - v0[x][0])) * sx,
                           (v0[x][1] + fy * (v1[x][1] - v0[x][1])) * sy, (s0[x] + fy * (s1[x] - s0[x])) * 256.f };
            auto *m0 = map0.ptr<cv::Vec2f>(r), *m1 = map1.ptr<cv::Vec2f>(r);
            auto* wr = weight.data() + size_t(r) * w;
            for (int x = 0; x < w; ++x) {
                const auto &l = row[ix[x]], &n = row[std::min(ix[x] + 1, fw - 1)];
                const float f = fx[x];
                const float vx = l[0] + f * (n[0] - l[0]), vy = l[1] + f * (n[1] - l[1]);
                m0[x] = { float(x) - t * vx, float(y) - t * vy };
                m1[x] = { float(x) + (1 - t) * vx, float(y) + (1 - t) * vy };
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
    if (s.sceneDetection) {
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
    }
    const double bad0 = hiddenMask(m.flow01, m.flow10, m.hidden0);
    const double bad1 = hiddenMask(m.flow10, m.flow01, m.hidden1);
    m.inconsistency = 0.5 * (bad0 + bad1);
    m.reliable = m.inconsistency < 0.65;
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

    cv::Mat field, share;
    intermediateField(motion, float(t), s.artifactReduction, field, share);
    // Cubic sampling keeps synthesised frames as sharp as the originals between them.
    const int filter = s.quality == Quality::Fast ? cv::INTER_LINEAR : cv::INTER_CUBIC;
    for (int p = 0; p < 3; ++p)
        warpPlane(a->plane[p], b->plane[p], field, share, float(t), p == 0 ? filter : int(cv::INTER_LINEAR), out->plane[p]);
    return out;
}

} // namespace fm
