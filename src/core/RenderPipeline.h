#pragma once
#include "FrameFeed.h"
#include "Interpolator.h"
#include "ThreadPool.h"
#include "TimeMap.h"
#include "VideoReader.h"

#include <condition_variable>
#include <deque>
#include <thread>

namespace fm {

struct RenderRequest {
    QString path;
    TimeMap map;
    AVRational fps{ 60, 1 };
    InterpolationSettings interpolation;
    VideoReaderOptions reader;
    double startOutputTime = 0;     ///< skips ahead, for preview
    int threads = 0;                ///< 0 = automatic
    bool background = true;         ///< below-normal thread priority
};

struct RenderedFrame {
    int64_t index = 0;
    double outputTime = 0, sourceTime = 0;
    FramePtr frame;
    FramePtr original;              ///< source frame on screen at sourceTime
};

/// Decodes, estimates motion and interpolates in parallel, and hands out frames in order.
/// The number of frames in flight is bounded by memory, not by the length of the video.
class RenderPipeline {
public:
    explicit RenderPipeline(RenderRequest request);
    ~RenderPipeline();

    /// Blocks until the next frame is ready. False at the end or after cancel(). Throws fm::Error.
    bool next(RenderedFrame& out);
    void cancel();
    /// Less work per second for a preview that cannot keep up. 1: every other frame, unless there
    /// are few to begin with, 2: also Fast quality. Applies to frames not yet started. Not for exports.
    void setEconomy(int level) { m_economy = level; }
    int stride() const { return m_economy > 0 && av_q2d(m_request.fps) > 40 ? 2 : 1; }
    size_t window() const { return m_window; }

    int64_t frameCount() const { return m_frameCount; }
    static int64_t frameCount(const TimeMap& map, AVRational fps);
    int width() const { return m_reader->width(); }
    int height() const { return m_reader->height(); }
    PixelLayout layout() const { return m_reader->layout(); }
    bool usingHardwareDecoder() const { return m_usingHardware; }
    int64_t sceneCuts() const { return m_sceneCuts; }

private:
    struct Slot { RenderedFrame out; bool ready = false; };
    struct Pair {
        FramePtr a, b;
        PairMotion motion;
        std::mutex mutex;
        bool ready = false;
        std::vector<std::function<void()>> waiting;
    };
    void schedule();
    void finish(const std::shared_ptr<Slot>& slot, FramePtr frame);
    void fail(std::exception_ptr error);

    RenderRequest m_request;
    std::unique_ptr<VideoReader> m_reader;
    std::unique_ptr<FrameFeed> m_feed;
    FramePool m_pool{ 16 };
    int64_t m_frameCount = 0;
    size_t m_window = 8;

    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::deque<std::shared_ptr<Slot>> m_slots;
    std::exception_ptr m_error;
    bool m_done = false;
    std::atomic<bool> m_cancelled = false, m_usingHardware = false;
    std::atomic<int64_t> m_sceneCuts = 0;
    std::atomic<int> m_economy = 0;

    std::unique_ptr<ThreadPool> m_workers;
    std::thread m_scheduler;
};

} // namespace fm
