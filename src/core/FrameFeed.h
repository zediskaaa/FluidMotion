#pragma once
#include "TimeMap.h"
#include "VideoReader.h"

namespace fm {

/// Source frames prepared for slow motion, where every irregularity of the source becomes visible.
///
/// Many clips repeat frames to reach their nominal rate (24 fps film in a 30 fps file repeats every
/// fifth). Slowed down, each repeat is a stop. The feed drops repeats and spreads the remaining
/// frames evenly over the same time. A cut has no motion to interpolate either, so the last frames
/// before it are stretched to reach it, instead of freezing. Timestamps move by less than two
/// frames and never accumulate, so sound stays in sync. Real pauses are left alone.
class FrameFeed {
public:
    struct Options {
        bool even = true;           ///< false hands the frames through untouched
        bool cuts = true;           ///< find cuts and stretch towards them
        int cutSensitivity = 50;
        bool operator==(const Options&) const = default;
    };
    FrameFeed(VideoReader& reader, Options options) : m_reader(reader), m_options(options) {}

    /// Evening out only makes sense where new frames are created between the source frames.
    static Options optionsFor(const InterpolationSettings& s, const TimeMap& map, AVRational fps, double sourceFrameDuration);

    /// The next call to next() returns the frame on screen at `seconds`.
    void seek(double seconds);
    /// nullptr at the end of the stream.
    FramePtr next();
    int64_t repeatsRemoved() const { return m_repeats; }

    /// Upper bound of the frames held to look ahead.
    static constexpr int kMaxHeld = 22;

private:
    struct Raw {
        std::shared_ptr<Frame> frame;
        cv::Mat thumb;
        double pts = 0, change = 0;     ///< change: difference to the preceding frame
    };
    struct Unique {
        std::shared_ptr<Frame> frame;
        cv::Mat thumb;
        double pts = 0;
        double repeated = 0;            ///< time taken by all repeats before this frame
        int64_t shot = 0;               ///< index of the first frame of this shot
        double cutScore = 0;            ///< of the first frame of a shot
        double startOffset = 0;         ///< valid once the first frame of the shot was delivered
    };
    bool readRaw();
    bool isRepeat(size_t index) const;
    double usualChange(size_t index) const;
    void markCut(Unique& frame, double score);
    void advance();
    Unique& at(int64_t index) { return m_unique[size_t(index - m_base)]; }
    int64_t end() const { return m_base + int64_t(m_unique.size()); }
    int periodAround(int64_t index);
    double evenTime(int64_t index);
    int64_t lastOfShot(int64_t index);
    FramePtr deliver();

    VideoReader& m_reader;
    Options m_options;
    std::deque<Raw> m_raw;
    size_t m_judge = 0;                 ///< next raw frame to classify
    std::deque<Unique> m_unique;
    int64_t m_base = 0, m_next = 0, m_repeats = 0;
    bool m_rawEnd = false, m_fromStart = true;
    double m_last = -1e9;
    std::deque<FramePtr> m_ready;
};

} // namespace fm
