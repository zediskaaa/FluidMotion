// The Android counterpart of src/core/ExportJob.cpp. Writes into the private folder of the app; the app moves the
// finished file to the gallery, so an interrupted export never shows up there.
#include "ExportJob.h"
#include "MediaProbe.h"

#include <android/log.h>

#include <chrono>
#include <cmath>
#include <cstdio>

namespace fm {

static std::string verify(const ExportSettings& s, int width, int height, int64_t frames, bool audio, ExportResult& result) {
    const MediaInfo info = probeMedia(s.output);
    result.duration = info.duration;
    result.audioDuration = info.audioDuration;
    result.frameRate = info.frameRate;
    result.width = info.width;
    result.height = info.height;
    const double fps = av_q2d(s.fps), expected = double(frames) / fps;
    std::string issues;
    const auto add = [&](const char* format, auto... values) {
        char text[120];
        std::snprintf(text, sizeof text, format, values...);
        issues += (issues.empty() ? "" : ", ") + std::string(text);
    };
    if (info.width != width || info.height != height) add("resolution is %d×%d", info.width, info.height);
    if (std::abs(info.frameRate - fps) > fps * 0.005) add("frame rate is %.2f", info.frameRate);
    if (info.frameCount > 0 && info.frameCount != frames) add("%lld of %lld frames were written", (long long)info.frameCount, (long long)frames);
    if (std::abs(info.duration - expected) > std::max(0.05, 1.5 / fps)) add("duration is %.2f s", info.duration);
    if (audio && !info.hasAudio) add("%s", "audio is missing");
    if (audio && info.audioDuration > 0 && std::abs(info.audioDuration - info.duration) > 0.1) add("audio length differs by %.2f s", info.audioDuration - info.duration);
    return issues;
}

bool runExport(const ExportSettings& settings, const std::atomic<bool>& cancelled,
               const std::function<void(const ExportProgress&)>& onProgress, ExportResult& result) {
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    ExportSettings s = settings;
    const bool withAudio = s.audio != AudioMode::Mute && probeMedia(s.input).hasAudio;
    struct Partial {
        std::string path;
        bool keep = false;
        ~Partial() { if (!keep) std::remove(path.c_str()); }
    } partial{ s.output };

    for (;;) {
        std::string problem;
        try {
            result = {};
            if (!renderFile(s, s.output, withAudio, cancelled, onProgress, result)) return false;
            const int width = result.width, height = result.height;
            result.warning = verify(s, width, height, result.frames, withAudio, result);
            if (result.warning.empty() || !result.encoder.ends_with("_mediacodec")) break;
            problem = result.warning;
        } catch (const Error& e) {
            if (!result.encoder.ends_with("_mediacodec")) throw;
            problem = e.what();
        }
        // Encoders built into phones differ a lot, and some fail halfway. The one in the app works everywhere.
        __android_log_print(ANDROID_LOG_WARN, "FluidMotion", "%s failed (%s), using the CPU", result.encoder.c_str(), problem.c_str());
        s.encoder.choice = EncoderChoice::Software;
    }
    partial.keep = true;
    result.seconds = std::chrono::duration<double>(Clock::now() - started).count();
    return true;
}

int cleanStaleTemporaryFiles() { return 0; }     // the app empties its private folder when it starts

} // namespace fm
