#include "SpeedCurve.h"

#include <algorithm>
#include <cmath>

namespace fm {

std::optional<int> SpeedCurve::markAt(double time) const {
    std::optional<int> found;
    for (int i = 0; i < int(m_marks.size()); ++i)
        if (const double d = std::abs(m_marks[i] - time); d <= kMinGap && (!found || d < std::abs(m_marks[*found] - time))) found = i;
    return found;
}

int SpeedCurve::partAt(double time) const {
    if (const auto mark = markAt(time)) {
        const int before = *mark, after = *mark + 1;
        if (enclosed(after)) return after;
        if (enclosed(before)) return before;
        return length(after) > kMinGap ? after : before;
    }
    return int(std::upper_bound(m_marks.begin(), m_marks.end(), time) - m_marks.begin());
}

bool SpeedCurve::addMark(double time) {
    time = std::clamp(time, 0.0, m_duration);
    if (markAt(time)) return false;
    const int part = int(std::upper_bound(m_marks.begin(), m_marks.end(), time) - m_marks.begin());
    m_marks.insert(m_marks.begin() + part, time);
    m_parts.insert(m_parts.begin() + part, m_parts[part]);
    return true;
}

void SpeedCurve::removeMark(int mark) {
    SpeedPart joined = m_parts[m_parts[mark].speed >= m_parts[mark + 1].speed ? mark : mark + 1];
    joined.rampIn = m_parts[mark].rampIn;
    joined.rampOut = m_parts[mark + 1].rampOut;
    m_marks.erase(m_marks.begin() + mark);
    m_parts.erase(m_parts.begin() + mark);
    m_parts[mark] = joined;
}

void SpeedCurve::moveMark(int mark, double time) {
    const double low = mark > 0 ? m_marks[mark - 1] + kMinGap : 0, high = mark + 1 < int(m_marks.size()) ? m_marks[mark + 1] - kMinGap : m_duration;
    m_marks[mark] = std::clamp(time, low, std::max(low, high));
}

void SpeedCurve::moveBy(int part, double by) {
    if (!enclosed(part)) return;
    const double low = part > 1 ? m_marks[part - 2] + kMinGap : 0, high = part + 1 < int(m_marks.size()) ? m_marks[part + 1] - kMinGap : m_duration;
    by = std::max(std::min(by, high - m_marks[part]), low - m_marks[part - 1]);
    m_marks[part - 1] += by;
    m_marks[part] += by;
}

void SpeedCurve::setSpeed(int part, double speed) {
    if (!enclosed(part)) return;
    SpeedPart& p = m_parts[part];
    if (p.speed == 1) p.rampIn = p.rampOut = std::min(0.3, length(part) / 4);   // most of the part is as slow as asked
    p.speed = std::clamp(speed, TimeMap::kMinSpeed, TimeMap::kMaxSpeed);
}

void SpeedCurve::setRamps(int part, double in, double out) {
    m_parts[part].rampIn = std::max(0.0, in);
    m_parts[part].rampOut = std::max(0.0, out);
}

void SpeedCurve::clearPart(int part) {
    m_parts[part] = {};
    // Keyframes that no longer separate anything go too, the later one first so that indices stay valid.
    for (const int mark : { part, part - 1 })
        if (mark >= 0 && mark < int(m_marks.size()) && (m_parts[mark].speed == m_parts[mark + 1].speed)) removeMark(mark);
}

std::pair<double, double> SpeedCurve::ramps(int i) const {
    const auto faster = [&](int other) { return other >= 0 && other < int(m_parts.size()) && length(other) >= kMinGap && m_parts[other].speed > m_parts[i].speed; };
    double in = faster(i - 1) ? m_parts[i].rampIn : 0, out = faster(i + 1) ? m_parts[i].rampOut : 0;
    if (in + out > length(i)) {
        const double fit = length(i) / (in + out);
        in *= fit;
        out *= fit;
    }
    return { in, out };
}

std::vector<SpeedKey> SpeedCurve::keys() const {
    std::vector<SpeedKey> keys;
    for (int i = 0; i < int(m_parts.size()); ++i) {
        if (length(i) < kMinGap && m_parts.size() > 1) continue;
        const double v = m_parts[i].speed;
        const auto [in, out] = ramps(i);
        if (in > 0 && !keys.empty()) keys.push_back({ start(i), keys.back().speed });
        keys.push_back({ start(i) + in, v });
        keys.push_back({ end(i) - out, v });
        if (out > 0) {      // up to the speed of the next part that has a length
            int next = i + 1;
            while (next + 1 < int(m_parts.size()) && length(next) < kMinGap) ++next;
            keys.push_back({ end(i), m_parts[next].speed });
        }
    }
    return keys;
}

SpeedCurve SpeedCurve::scaled(double duration) const {
    SpeedCurve c = *this;
    const double f = m_duration > 0 ? duration / m_duration : 1;
    c.m_duration = duration;
    for (auto& m : c.m_marks) m *= f;
    for (auto& p : c.m_parts) { p.rampIn *= f; p.rampOut *= f; }
    return c;
}

int SpeedCurve::slowDown(double from, double to, SpeedPart part) {
    addMark(from);
    addMark(to);
    const int i = partAt((from + to) / 2);
    m_parts[i] = part;
    return i;
}

SpeedCurve SpeedCurve::preset(SpeedPreset preset, double duration, double in, double out) {
    SpeedCurve c(duration);
    const double range = out - in;
    // Start, end and both ramps as fractions of the range.
    const auto slow = [&](double from, double to, double speed, double rampIn, double rampOut) {
        c.slowDown(in + range * from, in + range * to, { speed, range * rampIn, range * rampOut });
    };
    switch (preset) {
    case SpeedPreset::Hero:      slow(0.3, 0.7, 0.25, 0.1, 0.1); break;
    case SpeedPreset::Bullet:    slow(0.4, 0.6, 0.1, 0.02, 0.02); break;
    case SpeedPreset::Montage:   slow(0.12, 0.42, 0.25, 0.07, 0.07); slow(0.58, 0.88, 0.25, 0.07, 0.07); break;
    case SpeedPreset::Pulse:     for (const double at : { 0.07, 0.4, 0.73 }) slow(at, at + 0.2, 0.25, 0.1, 0.1); break;
    case SpeedPreset::SlowStart: slow(0, 0.45, 0.2, 0, 0.12); break;
    case SpeedPreset::SlowEnd:   slow(0.55, 1, 0.2, 0.12, 0); break;
    }
    return c;
}

std::optional<int> SpeedCurve::addSlowPart(double in, double out, double time, double speed) {
    const double range = out - in;
    const double preferred = std::min(range, std::clamp(range * 0.3, 0.4, 2.0));
    for (const double length : { preferred, preferred / 2, preferred / 4 }) {
        if (length < 0.1) break;
        std::optional<double> best;
        for (int i = 0; i < int(m_parts.size()); ++i) {
            if (m_parts[i].speed < 1) continue;
            // Some normal speed stays between two slow parts.
            const double from = std::max(in, start(i) + (i > 0 && m_parts[i - 1].speed < 1 ? 0.1 : 0)), to = std::min(out, end(i) - (i + 1 < int(m_parts.size()) && m_parts[i + 1].speed < 1 ? 0.1 : 0));
            if (to - from < length) continue;
            const double at = std::clamp(time - length / 2, from, to - length);
            if (!best || std::abs(at + length / 2 - time) < std::abs(*best + length / 2 - time)) best = at;
        }
        if (best) return slowDown(*best, *best + length, { speed, length / 5, length / 5 });
    }
    return {};
}

} // namespace fm
