#pragma once
#include <opencv2/core.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
#include <libavutil/pixfmt.h>
#include <libavutil/rational.h>
}

namespace fm {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// Planar YUV layout used for all processing. Staying in YUV avoids colour round trips.
struct PixelLayout {
    int bits = 8;     ///< 8, or 10 (stored in 16-bit words)
    int shiftX = 1;   ///< log2 horizontal chroma subsampling
    int shiftY = 1;   ///< log2 vertical chroma subsampling

    AVPixelFormat avFormat() const;
    int cvType() const { return bits > 8 ? CV_16UC1 : CV_8UC1; }
    bool operator==(const PixelLayout& o) const { return bits == o.bits && shiftX == o.shiftX && shiftY == o.shiftY; }
};

struct ColorInfo {
    AVColorSpace space = AVCOL_SPC_UNSPECIFIED;
    AVColorRange range = AVCOL_RANGE_MPEG;
    AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
    AVColorTransferCharacteristic transfer = AVCOL_TRC_UNSPECIFIED;
};

struct Frame {
    int width = 0, height = 0;
    PixelLayout layout;
    ColorInfo color;
    double pts = 0;         ///< seconds, relative to the first video frame
    int shotStart = -1;     ///< 1 when this frame starts a new shot, 0 when not, -1 when unknown
    cv::Mat plane[3];

    size_t bytes() const;
};
using FramePtr = std::shared_ptr<const Frame>;

/// Recycles frame memory. 4K planes are large enough that allocating them per frame costs real time
/// in page faults. Frames may outlive the pool.
class FramePool {
public:
    explicit FramePool(size_t maxIdle = 8);
    std::shared_ptr<Frame> acquire(int width, int height, PixelLayout layout);

private:
    struct State {
        std::mutex mutex;
        std::vector<std::unique_ptr<Frame>> idle;
        size_t maxIdle;
    };
    std::shared_ptr<State> m_state;
};

enum class InterpolationMode { OpticalFlow, MotionCompensated, Blend, Repeat };
enum class Quality { Fast, Balanced, High };

struct InterpolationSettings {
    InterpolationMode mode = InterpolationMode::OpticalFlow;
    Quality quality = Quality::Balanced;
    int artifactReduction = 60;       ///< 0..100
    bool sceneDetection = true;
    int sceneSensitivity = 50;        ///< 0..100, higher finds more cuts
    bool gpuFlow = false;             ///< run dense optical flow through OpenCL when available
};

std::string avErrorString(int code);
inline int checkAv(int code, const char* what) {
    if (code < 0) throw Error(std::string(what) + ": " + avErrorString(code));
    return code;
}

} // namespace fm
