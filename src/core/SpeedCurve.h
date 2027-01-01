#pragma once
#include "TimeMap.h"

#include <optional>
#include <utility>

namespace fm {

/// The stretch between two keyframes. Its speed concerns nothing outside of it.
struct SpeedPart {
    double speed = 1;
    double rampIn = 0.3, rampOut = 0.3;     ///< seconds of source taken to get to this speed and back

    bool operator==(const SpeedPart&) const = default;
};

enum class SpeedPreset { Hero, Bullet, Montage, Pulse, SlowStart, SlowEnd };
inline constexpr int kSpeedPresets = 6;

/// Each part between two keyframes has its own speed. Before the first and after the last keyframe the
/// clip always runs at normal speed. Changes of speed happen inside
/// the slower of two neighbours, so a part at normal speed is normal from end to end.
class SpeedCurve {
public:
    static constexpr double kMinGap = 0.02;     ///< closest distance of two keyframes in seconds

    explicit SpeedCurve(double duration = 0) : m_duration(duration) {}
    /// One that was stored as numbers. Needs one more part than keyframes.
    SpeedCurve(double duration, std::vector<double> marks, std::vector<SpeedPart> parts)
        : m_duration(duration), m_marks(std::move(marks)), m_parts(std::move(parts)) {}

    double duration() const { return m_duration; }
    const std::vector<double>& marks() const { return m_marks; }
    /// One more than there are keyframes: part i ends at keyframe i.
    const std::vector<SpeedPart>& parts() const { return m_parts; }
    double start(int part) const { return part > 0 ? m_marks[part - 1] : 0; }
    double end(int part) const { return part < int(m_marks.size()) ? m_marks[part] : m_duration; }
    double length(int part) const { return end(part) - start(part); }
    bool enclosed(int part) const { return part > 0 && part < int(m_marks.size()); }

    std::optional<int> markAt(double time) const;
    /// The part that is meant with the playhead at `time`. On a keyframe a part between two
    /// keyframes comes first, so the second keyframe of a pair means what lies between them.
    int partAt(double time) const;

    bool addMark(double time);                  ///< changes no speed; false if there is no room
    /// Joins the parts on both sides at the faster speed: slow motion never spreads by removing something.
    void removeMark(int mark);
    void moveMark(int mark, double time);       ///< stays between its neighbours
    void moveBy(int part, double seconds);      ///< both keyframes of an enclosed part
    void setSpeed(int part, double speed);      ///< only for enclosed parts
    void setRamps(int part, double in, double out);
    void clearPart(int part);                   ///< back to normal speed, without its keyframes

    /// The ramps as used: none beside slower or equal neighbours, shortened if the part is too short.
    std::pair<double, double> ramps(int part) const;
    std::vector<SpeedKey> keys() const;
    SpeedCurve scaled(double duration) const;   ///< stretched to a clip of another length

    static SpeedCurve preset(SpeedPreset preset, double duration, double in, double out);
    /// Slow motion around `time`, or in the nearest stretch of in..out that still has normal speed.
    /// Returns the new part, or nothing if there is no room left.
    std::optional<int> addSlowPart(double in, double out, double time, double speed);

    bool operator==(const SpeedCurve&) const = default;

private:
    int slowDown(double from, double to, SpeedPart part);

    double m_duration = 0;
    std::vector<double> m_marks;
    std::vector<SpeedPart> m_parts{ SpeedPart{} };
};

} // namespace fm
