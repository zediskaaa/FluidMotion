#include "FrameFeed.h"
#include "Interpolator.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>

namespace fm {

namespace {
constexpr int kNear = 5;            // neighbours that show how much this footage normally changes
constexpr int kMaxRepeats = 4;      // 12 fps in a 60 fps file; longer runs are real pauses
constexpr int kMaxPeriod = 8, kHalf = kMaxPeriod / 2;
constexpr int kStretch = 6;         // frames that share the gap at a cut
constexpr int kHistory = 28;
constexpr double kInstant = 1e-4;   // seconds between the last frame of a shot and the next shot

cv::Mat thumbnail(const Frame& f) {
    const double scale = std::min(1.0, 256.0 / std::max(f.width, f.height));
    cv::Mat small, out;
    cv::resize(f.plane[0], small, { std::max(16, cvRound(f.width * scale)), std::max(16, cvRound(f.height * scale)) }, 0, 0, cv::INTER_AREA);
    if (f.layout.bits > 8) small.convertTo(out, CV_8U, 0.25);
    else out = small;
    return out;
}

/// Mean difference of the most changed percent of the picture, so small moving objects count.
double changeBetween(const cv::Mat& a, const cv::Mat& b) {
    cv::Mat d;
    cv::absdiff(a, b, d);
    int histogram[256] = {};
    for (int y = 0; y < d.rows; ++y) {
        const auto* r = d.ptr(y);
        for (int x = 0; x < d.cols; ++x) ++histogram[r[x]];
    }
    const int wanted = std::max(1, int(d.total() / 100));
    int count = 0;
    double sum = 0;
    for (int v = 255; v >= 0 && count < wanted; --v) {
        const int n = std::min(histogram[v], wanted - count);
        count += n;
        sum += double(n) * v;
    }
    return sum / wanted;
}
} // namespace

FrameFeed::Options FrameFeed::optionsFor(const InterpolationSettings& s, const TimeMap& map, AVRational fps, double sourceFrameDuration) {
    const bool slower = map.duration() > (map.outPoint() - map.inPoint()) * 1.0005;
    const bool denser = av_q2d(fps) * sourceFrameDuration > 1.01;
    return { s.mode != InterpolationMode::Repeat && (slower || denser), s.sceneDetection, s.sceneSensitivity };
}

void FrameFeed::seek(double seconds) {
    m_raw.clear();
    m_unique.clear();
    m_ready.clear();
    m_judge = 0;
    m_base = m_next = 0;
    m_rawEnd = false;
    m_last = -1e9;
    if (!m_options.even) {
        m_reader.seek(seconds);
        return;
    }
    // Start early: the rhythm of the repeats has to be known before the first frame is handed out.
    const double from = seconds - std::clamp(24 * m_reader.nominalFrameDuration(), 0.4, 1.0);
    m_fromStart = from <= 0;
    m_reader.seek(std::max(0.0, from));
    FramePtr current = deliver();
    while (current) {
        FramePtr following = deliver();
        if (following && following->pts <= seconds + 1e-6) {
            current = std::move(following);
            continue;
        }
        m_ready.push_back(std::move(current));
        if (following) m_ready.push_back(std::move(following));
        break;
    }
}

FramePtr FrameFeed::next() {
    if (!m_options.even) return m_reader.next();
    if (!m_ready.empty()) {
        FramePtr f = std::move(m_ready.front());
        m_ready.pop_front();
        return f;
    }
    return deliver();
}

bool FrameFeed::readRaw() {
    if (m_rawEnd) return false;
    auto frame = m_reader.next();
    if (!frame) {
        m_rawEnd = true;
        return false;
    }
    Raw r;
    r.pts = frame->pts;
    r.thumb = thumbnail(*frame);
    r.change = m_raw.empty() ? 255 : changeBetween(m_raw.back().thumb, r.thumb);
    r.frame = std::move(frame);
    m_raw.push_back(std::move(r));
    return true;
}

/// Second largest change nearby: the largest may be a cut.
double FrameFeed::usualChange(size_t i) const {
    double first = 0, second = 0;
    for (size_t j = i > size_t(kNear) ? i - kNear : 0; j <= i + kNear && j < m_raw.size(); ++j) {
        const double c = m_raw[j].change;
        if (c > first) { second = first; first = c; }
        else second = std::max(second, c);
    }
    return second;
}

bool FrameFeed::isRepeat(size_t i) const {
    const double limit = std::min(6.0, 0.25 * usualChange(i));
    if (m_raw[i].change >= limit) return false;
    // During a pause only compression noise is left, and that varies from frame to frame.
    const auto quiet = [&](size_t j) { return m_raw[j].change < std::max(limit, 1.5); };
    int run = 1;
    for (size_t j = i; j-- > 0 && run <= kMaxRepeats && quiet(j);) ++run;
    for (size_t j = i + 1; j < m_raw.size() && run <= kMaxRepeats && quiet(j); ++j) ++run;
    return run <= kMaxRepeats;
}

/// Flashes and muzzle fire look like a burst of cuts. Of several candidates within a few frames only
/// the clear ones count, because a frame that is a shot of its own can only be shown frozen.
void FrameFeed::markCut(Unique& u, double score) {
    constexpr int kShortestShot = 5;
    constexpr double kClear = 0.70;
    const int64_t index = end();
    const int64_t start = m_unique.back().shot;
    const bool close = start > m_base && index - start < kShortestShot && at(start).cutScore > 0;
    // After a flash the picture is back to what it was a few frames ago.
    if (close) score = std::min(score, sceneCutScore(at(start).thumb, u.thumb));
    if (close && score < kClear && score <= at(start).cutScore) return;
    if (close && at(start).cutScore < kClear && at(start).cutScore < score && start > m_next) {
        const int64_t earlier = at(start - 1).shot;
        at(start).frame->shotStart = 0;
        for (int64_t i = start; i < index; ++i) at(i).shot = earlier;
    }
    u.frame->shotStart = 1;
    u.shot = index;
    u.cutScore = score;
}

/// Classifies one raw frame.
void FrameFeed::advance() {
    while (m_raw.size() <= m_judge + kNear + kMaxRepeats && readRaw()) {}
    if (m_judge >= m_raw.size()) return;
    Raw& r = m_raw[m_judge];
    const double pts = r.pts;
    if (!m_unique.empty() && isRepeat(m_judge)) {
        ++m_repeats;
        r.frame.reset();
    } else {
        Unique u;
        u.pts = pts;
        u.thumb = r.thumb;
        u.shot = end();
        u.frame = std::move(r.frame);
        u.frame->shotStart = m_options.cuts ? 0 : -1;
        if (!m_unique.empty()) {
            // Repeats since the previous unique frame sit directly before this one in m_raw.
            const auto& previous = m_unique.back();
            double lastShown = previous.pts;
            for (size_t j = m_judge; j-- > 0 && m_raw[j].pts > previous.pts;) lastShown = std::max(lastShown, m_raw[j].pts);
            u.repeated = previous.repeated + (lastShown - previous.pts);
            u.shot = previous.shot;
            if (m_options.cuts && r.change > 12) {
                const double score = sceneCutScore(previous.thumb, u.thumb);
                if (score >= sceneCutThreshold(m_options.cutSensitivity)) markCut(u, score);
            }
        }
        m_unique.push_back(std::move(u));
    }
    ++m_judge;
    while (m_judge > size_t(kNear + kMaxRepeats)) {
        m_raw.pop_front();
        --m_judge;
    }
}

int64_t FrameFeed::lastOfShot(int64_t index) {
    int64_t last = index;
    while (last + 1 < end() && at(last + 1).shot == at(index).shot) ++last;
    return last;
}

/// Number of unique frames after which the pattern of repeats starts over (4 for 24 fps in 30 fps).
int FrameFeed::periodAround(int64_t index) {
    const int64_t lo = std::max(m_base, index - 14), hi = std::min(end() - 1, index + kHalf);
    std::vector<double> gap;
    double mean = 0;
    for (int64_t i = lo; i < hi; ++i) mean += gap.emplace_back(at(i + 1).repeated - at(i).repeated);
    if (gap.empty() || mean <= 0) return 1;
    mean /= double(gap.size());
    double error[kMaxPeriod + 1] = {}, best = 1e9;
    for (int p = 1; p <= kMaxPeriod && size_t(p) < gap.size(); ++p) {
        for (size_t i = size_t(p); i < gap.size(); ++i) error[p] += std::abs(gap[i] - gap[i - p]);
        error[p] /= double(gap.size() - p);
        best = std::min(best, error[p]);
    }
    if (best > mean) return kMaxPeriod;     // no rhythm: spread as widely as possible
    for (int p = 1; p < kMaxPeriod; ++p)
        if (error[p] <= best + 0.15 * mean) return p;
    return kMaxPeriod;
}

/// Time of a frame once the time taken by repeats is spread over a whole period.
double FrameFeed::evenTime(int64_t k) {
    const int period = periodAround(k);
    const Unique& u = at(k);
    if (period == 1) {
        // Every frame repeats equally often, or never.
        return u.pts;
    }
    const int64_t first = std::max(m_base, u.shot), last = lastOfShot(k);
    // Continue the rhythm beyond the ends of the shot.
    const auto repeated = [&](int64_t j) {
        double offset = 0;
        if (last - first >= period) {
            while (j > last) { j -= period; offset += at(last).repeated - at(last - period).repeated; }
            while (j < first) { j += period; offset -= at(first + period).repeated - at(first).repeated; }
        }
        return at(std::clamp(j, first, last)).repeated + offset;
    };
    const int half = period / 2;
    double sum = 0;
    for (int i = -half; i <= half; ++i) sum += repeated(k + i) * (period % 2 == 0 && std::abs(i) == half ? 0.5 : 1.0);
    return u.pts - u.repeated + sum / period;
}

FramePtr FrameFeed::deliver() {
    while (end() <= m_next + kStretch + kHalf) {
        const bool pending = m_judge < m_raw.size();
        advance();
        if (!pending && m_judge >= m_raw.size() && m_rawEnd) break;
    }
    if (m_next >= end()) return nullptr;

    const int64_t k = m_next++;
    Unique& u = at(k);
    double time = evenTime(k);
    const bool shotKnown = u.shot > 0 || m_fromStart;
    if (u.shot == k) u.startOffset = shotKnown ? u.pts - time : 0;
    else u.startOffset = at(k - 1).startOffset;

    const int64_t last = lastOfShot(k);
    const bool cutAhead = last + 1 < end();
    const double reach = double(cutAhead ? std::min<int64_t>(kStretch, last - u.shot) : kStretch);
    const auto weight = [&](int64_t distance) { return reach > 0 ? std::max(0.0, 1 - double(distance) / reach) : 0.0; };
    double shift = 0;
    if (k == u.shot) shift = u.startOffset;             // a shot starts exactly where it did
    else {
        shift = u.startOffset * weight(k - u.shot);
        if (cutAhead) shift += (at(last + 1).pts - kInstant - evenTime(last)) * weight(last - k);
    }
    time = std::max(time + shift, m_last + kInstant / 2);
    m_last = time;
    u.frame->pts = time;
    FramePtr out = std::move(u.frame);
    while (m_base < m_next - kHistory) {
        m_unique.pop_front();
        ++m_base;
    }
    return out;
}

} // namespace fm
