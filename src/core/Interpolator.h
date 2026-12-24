#pragma once
#include "Types.h"

namespace fm {

/// Everything about the motion between two source frames that does not depend on the position of
/// the intermediate frame. Computed once per source pair and shared by all frames between them.
struct PairMotion {
    bool sceneCut = false;
    double cutScore = 0;          ///< 0..1
    bool reliable = false;        ///< false: motion could not be estimated, so blend instead
    double inconsistency = 0;     ///< share of pixels failing the forward-backward check
    cv::Mat gray0, gray1;         ///< 8-bit luma at analysis resolution
    cv::Mat flow01, flow10;       ///< CV_32FC2 displacement in analysis pixels
    cv::Mat hidden0, hidden1;     ///< CV_32F, 1 where a pixel has no counterpart in the other frame
    cv::Mat doubt0, doubt1;       ///< CV_32F, 1 in regions where the motion explains nothing
    cv::Mat fixed;                ///< CV_8U, set on detail that stays in place, such as captions
};

/// Estimates motion between a and b. Thread-safe.
PairMotion analysePair(const Frame& a, const Frame& b, const InterpolationSettings& settings);

/// 0..1 likelihood that b starts a new shot. Thread-safe.
double sceneCutScore(const cv::Mat& gray0, const cv::Mat& gray1);
double sceneCutThreshold(int sensitivity);

/// Renders the frame at position t in (0, 1) between a and b. Thread-safe.
FramePtr interpolate(const FramePtr& a, const FramePtr& b, const PairMotion& motion, double t,
                     const InterpolationSettings& settings, FramePool& pool);

bool openClFlowAvailable();
std::string openClDeviceName();

} // namespace fm
