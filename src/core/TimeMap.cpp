#include "TimeMap.h"

#include <algorithm>
#include <cmath>

namespace fm {

namespace {
double clampSpeed(double v) { return std::clamp(v, TimeMap::kMinSpeed, TimeMap::kMaxSpeed); }
constexpr double kFlat = 1e-9;
}

void TimeMap::append(double s0, double s1, double v0, double v1) {
    if (s1 - s0 <= 1e-9) return;
    const double slope = (v1 - v0) / (s1 - s0);
    m_segments.push_back({ s0, m_duration, v0, slope, s1 });
    m_duration += std::abs(slope) < kFlat ? (s1 - s0) / v0 : std::log(v1 / v0) / slope;
}

TimeMap TimeMap::constant(double in, double out, double speed) {
    return ramp(in, out, { { in, speed } }, false);
}

double TimeMap::speedFromKeys(const std::vector<SpeedKey>& keys, double time, bool smooth) {
    if (keys.empty()) return 1.0;
    if (time <= keys.front().time) return clampSpeed(keys.front().speed);
    if (time >= keys.back().time) return clampSpeed(keys.back().speed);
    const auto hi = std::upper_bound(keys.begin(), keys.end(), time,
                                     [](double t, const SpeedKey& k) { return t < k.time; });
    const auto lo = hi - 1;
    double f = (time - lo->time) / std::max(hi->time - lo->time, 1e-9);
    if (smooth) f = f * f * (3 - 2 * f);
    return clampSpeed(lo->speed) + (clampSpeed(hi->speed) - clampSpeed(lo->speed)) * f;
}

TimeMap TimeMap::ramp(double in, double out, std::vector<SpeedKey> keys, bool smooth) {
    std::sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    TimeMap map;
    map.m_in = in;
    map.m_out = std::max(in, out);

    std::vector<double> cuts{ in };
    for (size_t i = 0; i < keys.size(); ++i) {
        cuts.push_back(keys[i].time);
        if (!smooth || i + 1 == keys.size()) continue;
        constexpr int kSub = 24;   // eased spans become short linear pieces
        for (int j = 1; j < kSub; ++j)
            cuts.push_back(keys[i].time + (keys[i + 1].time - keys[i].time) * j / kSub);
    }
    cuts.push_back(map.m_out);
    for (auto& c : cuts) c = std::clamp(c, in, map.m_out);
    std::sort(cuts.begin(), cuts.end());
    for (size_t i = 0; i + 1 < cuts.size(); ++i)
        map.append(cuts[i], cuts[i + 1], speedFromKeys(keys, cuts[i], smooth), speedFromKeys(keys, cuts[i + 1], smooth));
    return map;
}

const TimeMap::Segment& TimeMap::segmentForSource(double s) const {
    auto it = std::upper_bound(m_segments.begin(), m_segments.end(), s,
                               [](double v, const Segment& g) { return v < g.s0; });
    return it == m_segments.begin() ? *it : *(it - 1);
}

double TimeMap::sourceAt(double t) const {
    if (m_segments.empty()) return m_in;
    if (t <= 0) return m_in;
    if (t >= m_duration) return m_out;
    const auto it = std::upper_bound(m_segments.begin(), m_segments.end(), t,
                                     [](double v, const Segment& g) { return v < g.t0; }) - 1;
    const double dt = t - it->t0;
    const double s = std::abs(it->slope) < kFlat ? it->s0 + dt * it->v0
                                                 : it->s0 + it->v0 * std::expm1(it->slope * dt) / it->slope;
    return std::clamp(s, it->s0, it->s1);
}

double TimeMap::outputAt(double s) const {
    if (m_segments.empty() || s <= m_in) return 0;
    if (s >= m_out) return m_duration;
    const auto& g = segmentForSource(s);
    const double ds = s - g.s0;
    return g.t0 + (std::abs(g.slope) < kFlat ? ds / g.v0 : std::log1p(g.slope * ds / g.v0) / g.slope);
}

double TimeMap::speedAt(double s) const {
    if (m_segments.empty()) return 1.0;
    const auto& g = segmentForSource(std::clamp(s, m_in, m_out));
    return clampSpeed(g.v0 + g.slope * (std::clamp(s, m_in, m_out) - g.s0));
}

} // namespace fm
