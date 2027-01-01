#pragma once
#include "AudioStretcher.h"
#include "Encoder.h"
#include "RenderPipeline.h"

namespace fm {

struct ExportSettings {
    Text input, output;
    TimeMap map;
    AVRational fps{ 60, 1 };
    int width = 0, height = 0;             ///< 0 = as source
    InterpolationSettings interpolation;
    EncoderSettings encoder;
    AudioMode audio = AudioMode::PreservePitch;
    bool hardwareDecoding = true;
    int threads = 0;
};

struct ExportProgress {
    int64_t framesDone = 0, framesTotal = 0;
    double framesPerSecond = 0;            ///< over the last few seconds
    double secondsRemaining = -1;          ///< -1 while there is not enough data
};

struct ExportResult {
    int64_t frames = 0;
    double seconds = 0;                    ///< wall clock
    double duration = 0, audioDuration = 0, frameRate = 0;   ///< measured in the written file
    int width = 0, height = 0;
    int64_t sceneCuts = 0;
    bool hardwareDecoder = false;
    std::string encoder;
    Text warning;                          ///< set when the written file differs from what was asked
};

/// Renders everything into `path` as it is: the part of an export that is the same on every system.
/// Returns false when `cancelled` became true. Throws fm::Error.
bool renderFile(const ExportSettings& settings, const Text& path, bool withAudio, const std::atomic<bool>& cancelled,
                const std::function<void(const ExportProgress&)>& onProgress, ExportResult& result);

/// Renders and writes one file, then checks it. Blocking. Writes to a temporary name
/// and renames on success, so a cancelled or failed export never leaves a broken file.
/// Returns false when `cancelled` became true. Throws fm::Error.
bool runExport(const ExportSettings& settings, const std::atomic<bool>& cancelled,
               const std::function<void(const ExportProgress&)>& onProgress, ExportResult& result);

/// Removes unfinished files left behind by a crash or power loss. Returns how many were removed.
int cleanStaleTemporaryFiles();

} // namespace fm
