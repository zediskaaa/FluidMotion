#pragma once
#include <vector>

namespace fm {

struct SpeedKey {
    double time;    ///< source seconds
    double speed;   ///< playback rate, 1.0 = original
};

/// Maps output time to source time for a constant or ramped speed.
///
/// Speed is piecewise linear in source time, for which both the forward integral
/// T = ∫ ds / v(s) and its inverse have closed forms. No numerical drift accumulates, so audio
/// and video that both sample this map stay in sync for any length.
class TimeMap {
public:
    static constexpr double kMinSpeed = 0.05;
    static constexpr double kMaxSpeed = 1.0;

    TimeMap() = default;
    static TimeMap constant(double in, double out, double speed);
    /// Outside the first and last key the speed is held. `smooth` eases between keys.
    static TimeMap ramp(double in, double out, std::vector<SpeedKey> keys, bool smooth);
    static double speedFromKeys(const std::vector<SpeedKey>& keys, double time, bool smooth);

    double inPoint() const { return m_in; }
    double outPoint() const { return m_out; }
    double duration() const { return m_duration; }       ///< output seconds
    double sourceAt(double outputTime) const;
    double outputAt(double sourceTime) const;
    double speedAt(double sourceTime) const;

private:
    struct Segment { double s0, t0, v0, slope, s1; };
    const Segment& segmentForSource(double s) const;
    void append(double s0, double s1, double v0, double v1);

    std::vector<Segment> m_segments;
    double m_in = 0, m_out = 0, m_duration = 0;
};

} // namespace fm
