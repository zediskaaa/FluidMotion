#pragma once
#include <utility>
#include <vector>

namespace fm {

/// Cubic Bezier easing from (0,0) to (1,1), as in motion graphics tools. Handles set by hand are 0 to 1,
/// so the curve never runs backwards in time and never leaves the two speeds it connects. Halves of a
/// split curve keep that property, although their handles may lie outside.
struct Ease {
    double x1 = 0.45, y1 = 0, x2 = 0.55, y2 = 1;

    double at(double x) const;                  ///< eased progress at the given fraction of time
    std::pair<Ease, Ease> split(double x) const;        ///< the same curve as two, joined at the given fraction of time
    /// Undoes split: one curve for two that meet at the given fractions of time and progress.
    static Ease join(const Ease& first, const Ease& second, double x, double y);
    bool operator==(const Ease&) const = default;
};
inline constexpr Ease kEaseLinear{ 1.0 / 3, 1.0 / 3, 2.0 / 3, 2.0 / 3 }, kEaseSmooth{}, kEaseIn{ 0.5, 0, 0.8, 0.6 },
                      kEaseOut{ 0.2, 0.4, 0.5, 1 }, kEaseSharp{ 0.85, 0, 0.15, 1 };

struct SpeedKey {
    double time = 0;    ///< source seconds
    double speed = 1;   ///< playback rate, 1.0 = original
    Ease ease{};        ///< towards the next key

    bool operator==(const SpeedKey&) const = default;
};

/// Maps output time to source time for a constant speed or a speed curve.
///
/// A curve is cut into short pieces with linear speed, for which both the forward integral
/// T = ∫ ds / v(s) and its inverse have closed forms. No numerical drift accumulates, so audio
/// and video that both sample this map stay in sync for any length.
class TimeMap {
public:
    static constexpr double kMinSpeed = 0.05;
    static constexpr double kMaxSpeed = 1.0;

    TimeMap() = default;
    static TimeMap constant(double in, double out, double speed);
    /// Outside the first and last key the speed is held.
    static TimeMap curve(double in, double out, std::vector<SpeedKey> keys);
    /// Speed changes by equal ratios, matching the logarithmic axis of the graph. Keys must be in order.
    static double speedFromKeys(const std::vector<SpeedKey>& keys, double time);

    double inPoint() const { return m_in; }
    double outPoint() const { return m_out; }
    double duration() const { return m_duration; }       ///< output seconds
    double sourceAt(double outputTime) const;
    double outputAt(double sourceTime) const;
    double speedAt(double sourceTime) const;
    double slowest() const;

private:
    struct Segment { double s0, t0, v0, slope, s1; };
    const Segment& segmentForSource(double s) const;
    void append(double s0, double s1, double v0, double v1);

    std::vector<Segment> m_segments;
    double m_in = 0, m_out = 0, m_duration = 0;
};

} // namespace fm
