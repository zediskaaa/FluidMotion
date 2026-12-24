#pragma once
#include "ExportJob.h"
#include "MediaProbe.h"

namespace fm {

/// Fills in everything about a job that has one sensible answer for this clip: frame rate, method,
/// quality and encoder. Reads job.map; input, output and audio stay as they are. Plain rules.
void applyAutoSettings(const MediaInfo& info, ExportSettings& job);

/// Source frames shown per second of output where the video is slowest.
double sourceFramesPerSecond(const MediaInfo& info, const TimeMap& map);

/// Below this most of what is shown is estimated, and fast motion starts to look wrong.
inline constexpr double kFewSourceFrames = 2.0;

} // namespace fm
