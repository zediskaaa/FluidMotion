#pragma once
#include "TimeMap.h"

#include <optional>

namespace fm {

enum class SpeedPreset { Hero, Bullet, Montage, Pulse, SlowStart, SlowEnd };
inline constexpr int kSpeedPresets = 6;

/// A ready-made speed curve stretched over the given range.
std::vector<SpeedKey> presetKeys(SpeedPreset preset, double in, double out);

/// Places normal → slow → normal around `time`, or in the nearest stretch that still runs at normal
/// speed. Returns the index of the first slow key, or nothing if the range has no room left.
std::optional<int> addSlowPart(std::vector<SpeedKey>& keys, double in, double out, double time, double speed);

} // namespace fm
