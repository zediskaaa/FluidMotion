#include "BlockMatcher.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#ifdef __aarch64__
#include <arm_neon.h>
#else
#include <emmintrin.h>
#endif

namespace fm {

namespace {

constexpr int kPad = 48;   // replicated border, so vectors may point outside the picture

#ifdef __aarch64__
int sad(const uchar* a, size_t sa, const uchar* b, size_t sb, int block) {
    uint16x8_t sum = vdupq_n_u16(0);    // 16 rows of 2 x 255 per lane fit
    if (block == 16) for (int y = 0; y < 16; ++y, a += sa, b += sb) sum = vpadalq_u8(sum, vabdq_u8(vld1q_u8(a), vld1q_u8(b)));
    else for (int y = 0; y < 8; ++y, a += sa, b += sb) sum = vabal_u8(sum, vld1_u8(a), vld1_u8(b));
    return int(vaddlvq_u16(sum));
}
#else
int sad(const uchar* a, size_t sa, const uchar* b, size_t sb, int block) {
    __m128i sum = _mm_setzero_si128();
    if (block == 16) {
        for (int y = 0; y < 16; ++y, a += sa, b += sb)
            sum = _mm_add_epi64(sum, _mm_sad_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a)),
                                                  _mm_loadu_si128(reinterpret_cast<const __m128i*>(b))));
        return _mm_cvtsi128_si32(sum) + _mm_cvtsi128_si32(_mm_srli_si128(sum, 8));
    }
    for (int y = 0; y < 8; ++y, a += sa, b += sb)
        sum = _mm_add_epi64(sum, _mm_sad_epu8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(a)),
                                              _mm_loadl_epi64(reinterpret_cast<const __m128i*>(b))));
    return _mm_cvtsi128_si32(sum);
}
#endif

int median3(int a, int b, int c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); }

} // namespace

void BlockMatcher::search(const Level& lv, int block, int step, float lambda, const cv::Mat& parents,
                          float parentScale, int parentStep, bool exhaustive, cv::Mat& field) {
    const int gw = (lv.width + step - 1) / step, gh = (lv.height + step - 1) / step;
    field.create(gh, gw, CV_32FC2);
    cv::Mat mv(gh, gw, CV_32SC2);
    const size_t sa = lv.a.step, sb = lv.b.step;
    const int offset = (step - block) / 2;   // centres each block on its grid cell

    for (int gy = 0; gy < gh; ++gy) {
        auto* out = field.ptr<cv::Vec2f>(gy);
        for (int gx = 0; gx < gw; ++gx) {
            const int bx = gx * step + offset, by = gy * step + offset;
            const uchar* src = lv.a.ptr(by + kPad) + bx + kPad;
            const uchar* ref = lv.b.ptr(by + kPad) + bx + kPad;
            const int minX = -kPad - bx, maxX = lv.width + kPad - block - bx - 1;
            const int minY = -kPad - by, maxY = lv.height + kPad - block - by - 1;

            cv::Vec2i pred(0, 0);
            const cv::Vec2i left = gx ? mv.at<cv::Vec2i>(gy, gx - 1) : cv::Vec2i(0, 0);
            if (gy) {
                const cv::Vec2i top = mv.at<cv::Vec2i>(gy - 1, gx);
                const cv::Vec2i right = gx + 1 < gw ? mv.at<cv::Vec2i>(gy - 1, gx + 1) : top;
                pred = { median3(left[0], top[0], right[0]), median3(left[1], top[1], right[1]) };
            } else {
                pred = left;
            }

            cv::Vec2i best(0, 0);
            float bestCost = 1e30f;
            const auto raw = [&](int x, int y) { return sad(src, sa, ref + ptrdiff_t(y) * ptrdiff_t(sb) + x, sb, block); };
            const auto trial = [&](int x, int y) {
                if (x < minX || x > maxX || y < minY || y > maxY) return false;
                const float cost = float(raw(x, y)) + lambda * float(std::abs(x - pred[0]) + std::abs(y - pred[1]));
                if (cost >= bestCost) return false;
                bestCost = cost;
                best = { x, y };
                return true;
            };

            trial(0, 0);
            trial(pred[0], pred[1]);
            if (gx) trial(left[0], left[1]);
            if (gy) trial(mv.at<cv::Vec2i>(gy - 1, gx)[0], mv.at<cv::Vec2i>(gy - 1, gx)[1]);
            if (!parents.empty()) {
                const int px = std::min(gx * step / parentStep, parents.cols - 1);
                const int py = std::min(gy * step / parentStep, parents.rows - 1);
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int x = px + dx, y = py + dy;
                        if (x < 0 || y < 0 || x >= parents.cols || y >= parents.rows) continue;
                        const auto v = parents.at<cv::Vec2f>(y, x);
                        trial(cvRound(v[0] * parentScale), cvRound(v[1] * parentScale));
                    }
            }
            if (exhaustive)
                for (int y = -10; y <= 10; ++y)
                    for (int x = -10; x <= 10; ++x) trial(x, y);

            for (int it = 0; it < 12; ++it) {
                const cv::Vec2i c = best;
                bool moved = trial(c[0] - 1, c[1]);
                moved |= trial(c[0] + 1, c[1]);
                moved |= trial(c[0], c[1] - 1);
                moved |= trial(c[0], c[1] + 1);
                if (!moved) break;
            }
            mv.at<cv::Vec2i>(gy, gx) = best;

            // Sub-pixel position from a parabola through the neighbouring costs.
            cv::Vec2f sub{ float(best[0]), float(best[1]) };
            if (best[0] > minX && best[0] < maxX && best[1] > minY && best[1] < maxY) {
                const float c = float(raw(best[0], best[1]));
                const auto refine = [c](float m, float p) {
                    const float d = m + p - 2 * c;
                    return d > 1e-3f ? std::clamp(0.5f * (m - p) / d, -0.5f, 0.5f) : 0.f;
                };
                sub[0] += refine(float(raw(best[0] - 1, best[1])), float(raw(best[0] + 1, best[1])));
                sub[1] += refine(float(raw(best[0], best[1] - 1)), float(raw(best[0], best[1] + 1)));
            }
            out[gx] = sub;
        }
    }

    cv::Mat ch[2];
    cv::split(field, ch);
    for (auto& c : ch) cv::medianBlur(c, c, 3);
    cv::merge(ch, 2, field);
}

void BlockMatcher::estimate(const cv::Mat& a, const cv::Mat& b, cv::Mat& flow) {
    m_levels.clear();
    cv::Mat pa = a, pb = b;
    for (;;) {
        Level lv;
        lv.width = pa.cols;
        lv.height = pa.rows;
        cv::copyMakeBorder(pa, lv.a, kPad, kPad, kPad, kPad, cv::BORDER_REPLICATE);
        cv::copyMakeBorder(pb, lv.b, kPad, kPad, kPad, kPad, cv::BORDER_REPLICATE);
        m_levels.push_back(lv);
        if (std::min(pa.cols, pa.rows) < 96 || m_levels.size() >= 6) break;
        cv::Mat na, nb;
        cv::pyrDown(pa, na);
        cv::pyrDown(pb, nb);
        pa = na;
        pb = nb;
    }

    cv::Mat field, next;
    for (int i = int(m_levels.size()) - 1; i >= 0; --i) {
        const bool coarsest = i + 1 == int(m_levels.size());
        search(m_levels[i], 16, 8, 24.f, field, 2.f, 16, coarsest, next);
        std::swap(field, next);
    }
    constexpr int kFine = 4;
    search(m_levels[0], 8, kFine, 8.f, field, 1.f, 8, false, next);

    // Interpolating the vector grid gives the smooth, overlapped compensation that avoids block edges.
    cv::Mat dense;
    cv::resize(next, dense, cv::Size(next.cols * kFine, next.rows * kFine), 0, 0, cv::INTER_LINEAR);
    dense(cv::Rect(0, 0, a.cols, a.rows)).copyTo(flow);
}

} // namespace fm
