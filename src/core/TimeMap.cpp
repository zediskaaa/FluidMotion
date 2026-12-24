#include "TimeMap.h"

#include <algorithm>
#include <array>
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

static double bezier(double a, double b, double u) { return ((1 - u) * 3 * a + u * 3 * b) * u * (1 - u) + u * u * u; }

static double parameterAt(const Ease& e, double x) {
    double lo = 0, hi = 1;      // x grows with u, so halving always converges
    for (int i = 0; i < 40; ++i) {
        const double u = (lo + hi) / 2;
        (bezier(e.x1, e.x2, u) < x ? lo : hi) = u;
    }
    return (lo + hi) / 2;
}

double Ease::at(double x) const {
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    return bezier(y1, y2, parameterAt(*this, x));
}

std::pair<Ease, Ease> Ease::split(double x) const {
    const double u = parameterAt(*this, std::clamp(x, 0.0, 1.0));
    // De Casteljau's construction, with both halves scaled back to 0..1.
    const auto halves = [u](double p1, double p2) {
        const double b = p1 + (p2 - p1) * u, a1 = p1 * u, a2 = a1 + (b - a1) * u;
        const double c2 = p2 + (1 - p2) * u, c1 = b + (c2 - b) * u, mid = a2 + (c1 - a2) * u;
        const auto left = [mid](double v) { return mid > 1e-9 ? v / mid : 0.5; };
        const auto right = [mid](double v) { return mid < 1 - 1e-9 ? (v - mid) / (1 - mid) : 0.5; };
        return std::array{ left(a1), left(a2), right(c1), right(c2) };
    };
    const auto h = halves(x1, x2), v = halves(y1, y2);
    return { { h[0], v[0], h[1], v[1] }, { h[2], v[2], h[3], v[3] } };
}

Ease Ease::join(const Ease& a, const Ease& b, double x, double y) {
    if (x <= 0 || x >= 1 || y <= 0 || y >= 1) return a;     // the middle point is no part of a single ramp
    // The meeting point divides the line between its two handles like the parameter it was cut at.
    const double before = std::hypot(x * (1 - a.x2), y * (1 - a.y2)), after = std::hypot((1 - x) * b.x1, (1 - y) * b.y1);
    if (before + after < 1e-9) return a;
    const double u = std::clamp(before / (before + after), 0.02, 0.98);
    const auto in = [](double v) { return std::clamp(v, 0.0, 1.0); };
    return { in(a.x1 * x / u), in(a.y1 * y / u), in(1 - (1 - x) * (1 - b.x2) / (1 - u)), in(1 - (1 - y) * (1 - b.y2) / (1 - u)) };
}

TimeMap TimeMap::constant(double in, double out, double speed) { return curve(in, out, { { in, speed } }); }

static double between(const SpeedKey& a, const SpeedKey& b, double eased) {
    const double v0 = clampSpeed(a.speed), v1 = clampSpeed(b.speed);
    return v0 * std::pow(v1 / v0, eased);
}

double TimeMap::speedFromKeys(const std::vector<SpeedKey>& keys, double time) {
    if (keys.empty()) return 1.0;
    if (time <= keys.front().time) return clampSpeed(keys.front().speed);
    if (time >= keys.back().time) return clampSpeed(keys.back().speed);
    const auto hi = std::upper_bound(keys.begin(), keys.end(), time,
                                     [](double t, const SpeedKey& k) { return t < k.time; });
    const auto lo = hi - 1;
    return between(*lo, *hi, lo->ease.at((time - lo->time) / std::max(hi->time - lo->time, 1e-9)));
}

TimeMap TimeMap::curve(double in, double out, std::vector<SpeedKey> keys) {
    std::stable_sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    TimeMap map;
    map.m_in = in;
    map.m_out = std::max(in, out);

    double s = in, v = speedFromKeys(keys, in);
    const auto to = [&](double time, double speed) {
        if (time <= s || time >= map.m_out) return;
        map.append(s, time, v, speed);
        s = time;
        v = speed;
    };
    for (size_t i = 0; i < keys.size(); ++i) {
        to(keys[i].time, clampSpeed(keys[i].speed));
        if (i + 1 == keys.size() || keys[i].speed == keys[i + 1].speed) continue;
        // Even steps along the curve rather than in time, so steep parts get as many pieces as they need.
        constexpr int kPieces = 48;
        const Ease& e = keys[i].ease;
        for (int j = 1; j < kPieces; ++j) {
            const double u = double(j) / kPieces;
            to(keys[i].time + (keys[i + 1].time - keys[i].time) * bezier(e.x1, e.x2, u), between(keys[i], keys[i + 1], bezier(e.y1, e.y2, u)));
        }
    }
    map.append(s, map.m_out, v, speedFromKeys(keys, map.m_out));
    return map;
}

double TimeMap::slowest() const {
    double v = m_segments.empty() ? 1.0 : kMaxSpeed;
    for (const auto& g : m_segments) v = std::min({ v, g.v0, g.v0 + g.slope * (g.s1 - g.s0) });
    return v;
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
