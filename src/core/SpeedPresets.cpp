#include "SpeedPresets.h"

#include <algorithm>
#include <cmath>

namespace fm {

std::vector<SpeedKey> presetKeys(SpeedPreset preset, double in, double out) {
    std::vector<SpeedKey> keys;
    Ease ease = kEaseSmooth;
    switch (preset) {   // times as fractions of the range
    case SpeedPreset::Hero:      keys = { { 0, 1 }, { 0.3, 1 }, { 0.42, 0.25 }, { 0.6, 0.25 }, { 0.72, 1 }, { 1, 1 } }; break;
    case SpeedPreset::Bullet:    keys = { { 0, 1 }, { 0.4, 1 }, { 0.46, 0.1 }, { 0.56, 0.1 }, { 0.62, 1 }, { 1, 1 } }; ease = kEaseSharp; break;
    case SpeedPreset::Montage:   keys = { { 0, 1 }, { 0.12, 1 }, { 0.2, 0.25 }, { 0.35, 0.25 }, { 0.43, 1 }, { 0.57, 1 }, { 0.65, 0.25 }, { 0.8, 0.25 }, { 0.88, 1 }, { 1, 1 } }; break;
    case SpeedPreset::Pulse:     keys = { { 0, 1 }, { 0.17, 0.3 }, { 0.33, 1 }, { 0.5, 0.3 }, { 0.67, 1 }, { 0.83, 0.3 }, { 1, 1 } }; break;
    case SpeedPreset::SlowStart: keys = { { 0, 0.2 }, { 0.3, 0.2 }, { 0.5, 1 }, { 1, 1 } }; break;
    case SpeedPreset::SlowEnd:   keys = { { 0, 1 }, { 0.5, 1 }, { 0.7, 0.2 }, { 1, 0.2 } }; break;
    }
    for (auto& k : keys) {
        k.time = in + (out - in) * k.time;
        k.ease = ease;
    }
    return keys;
}

std::optional<int> addSlowPart(std::vector<SpeedKey>& keys, double in, double out, double time, double speed) {
    const double range = out - in;
    if (range <= 0) return {};
    const auto normal = [&](double from, double to) {
        for (int i = 0; i <= 40; ++i)
            if (TimeMap::speedFromKeys(keys, from + (to - from) * i / 40) < 0.95) return false;
        return std::none_of(keys.begin(), keys.end(), [&](const SpeedKey& k) { return k.time > from && k.time < to && k.speed < 0.95; });
    };
    const double preferred = std::min(range, std::clamp(range * 0.3, 0.4, 2.0));
    for (const double length : { preferred, preferred / 2, preferred / 4 }) {
        if (length < 0.1) break;
        double best = -1;
        for (int i = 0; i <= 200; ++i) {
            // The wanted place first, then an even search over the range.
            const double from = i == 0 ? std::clamp(time - length / 2, in, out - length) : in + (range - length) * (i - 1) / 199;
            if (best >= 0 && std::abs(from + length / 2 - time) >= std::abs(best + length / 2 - time)) continue;
            if (normal(from, from + length)) best = from;
            if (i == 0 && best >= 0) break;
        }
        if (best < 0) continue;
        if (keys.empty()) keys = { { in, 1 }, { out, 1 } };
        const double a = best, d = best + length, ramp = length * 0.2, gap = 0.02;
        const double before = TimeMap::speedFromKeys(keys, a), after = TimeMap::speedFromKeys(keys, d);
        std::erase_if(keys, [&](const SpeedKey& k) { return k.time > a - gap && k.time < d + gap; });
        const auto at = std::lower_bound(keys.begin(), keys.end(), a, [](const SpeedKey& k, double t) { return k.time < t; });
        const auto first = keys.insert(at, { { a, before }, { a + ramp, speed }, { d - ramp, speed }, { d, after } });
        return int(first - keys.begin()) + 1;
    }
    return {};
}

} // namespace fm
