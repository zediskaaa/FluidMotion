#include "AutoSettings.h"

#include <algorithm>
#include <cmath>

namespace fm {

void applyAutoSettings(const MediaInfo& info, ExportSettings& job) {
    // 60 fps is what screens and players show. Without any slowing down there is nothing to add.
    const bool slowed = job.map.duration() > (job.map.outPoint() - job.map.inPoint()) * 1.0005;
    job.fps = { 60, 1 };
    if (!slowed && info.frameRate > 0) {
        job.fps = av_d2q(info.frameRate, 1000);
        for (const int base : { 24, 30, 48, 60, 120, 240 })
            if (std::abs(info.frameRate - base * 1000.0 / 1001) < 0.006) job.fps = { base * 1000, 1001 };
    }
    job.width = job.height = 0;

    job.interpolation = {};
    job.interpolation.mode = InterpolationMode::OpticalFlow;
    // Up to 720p the finest analysis costs little. Above it, the gain no longer shows.
    job.interpolation.quality = std::min(info.width, info.height) <= 720 ? Quality::High : Quality::Balanced;

    job.encoder = {};
    // Few players can show 10-bit H.264, while 10-bit HEVC is common.
    job.encoder.codec = info.bitDepth > 8 ? VideoCodec::Hevc : VideoCodec::H264;
    job.hardwareDecoding = true;
}

double sourceFramesPerSecond(const MediaInfo& info, const TimeMap& map) {
    double slowest = TimeMap::kMaxSpeed;
    for (int i = 0; i <= 200; ++i)
        slowest = std::min(slowest, map.speedAt(map.inPoint() + (map.outPoint() - map.inPoint()) * i / 200));
    return info.frameRate * slowest;
}

} // namespace fm
