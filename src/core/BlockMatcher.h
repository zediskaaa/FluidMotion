#pragma once
#include <opencv2/core.hpp>

namespace fm {

/// Hierarchical block matching with predictive diamond search, a smoothness cost, variable block
/// size (16 px, refined to 8 px at the finest level) and half-pixel parabolic refinement.
class BlockMatcher {
public:
    /// Dense displacement field (CV_32FC2) such that a(x) ≈ b(x + flow(x)). Inputs are 8-bit luma.
    void estimate(const cv::Mat& a, const cv::Mat& b, cv::Mat& flow);

private:
    struct Level { cv::Mat a, b; int width, height; };
    void search(const Level& level, int block, int step, float lambda, const cv::Mat& parents,
                float parentScale, int parentStep, bool exhaustive, cv::Mat& field);
    std::vector<Level> m_levels;
};

} // namespace fm
