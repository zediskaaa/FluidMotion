#include "RenderPipeline.h"

#include <algorithm>
#include <cmath>

namespace fm {

int64_t RenderPipeline::frameCount(const TimeMap& map, AVRational fps) {
    return std::max<int64_t>(1, std::llround(map.duration() * av_q2d(fps)));
}

RenderPipeline::RenderPipeline(RenderRequest request) : m_request(std::move(request)) {
    m_reader = std::make_unique<VideoReader>(m_request.path, m_request.reader);
    m_usingHardware = m_reader->usingHardware();
    m_frameCount = frameCount(m_request.map, m_request.fps);
    const auto evening = FrameFeed::optionsFor(m_request.interpolation, m_request.map, m_request.fps, m_reader->nominalFrameDuration());
    m_feed = std::make_unique<FrameFeed>(*m_reader, evening);

    const int threads = m_request.threads > 0 ? m_request.threads : hardwareThreads();
    // A slot can pin an output frame plus its share of source frames and motion fields.
    const size_t luma = size_t(m_reader->width()) * m_reader->height() * (m_reader->layout().bits > 8 ? 2 : 1);
    const size_t perSlot = luma * 4 + 16'000'000;
    size_t budget = std::min<size_t>(physicalMemoryBytes() / 5, size_t(3) << 30);
    if (evening.even) budget -= std::min(budget / 2, luma * 3 / 2 * FrameFeed::kMaxHeld);
    m_window = std::clamp<size_t>(budget / perSlot, 6, size_t(threads) * 3);

    m_workers = std::make_unique<ThreadPool>(threads, m_request.background);
    m_scheduler = std::thread([this] {
        if (m_request.background) lowerCurrentThreadPriority();
        try { schedule(); }
        catch (...) { fail(std::current_exception()); }
        std::lock_guard lock(m_mutex);
        m_done = true;
        m_changed.notify_all();
    });
}

RenderPipeline::~RenderPipeline() {
    cancel();
    m_scheduler.join();
    m_workers->stop();   // running tasks may still submit follow-ups, so the pool must stay alive here
}

void RenderPipeline::cancel() {
    std::lock_guard lock(m_mutex);
    m_cancelled = true;
    m_changed.notify_all();
}

void RenderPipeline::fail(std::exception_ptr error) {
    std::lock_guard lock(m_mutex);
    if (!m_error) m_error = error;
    m_changed.notify_all();
}

void RenderPipeline::finish(const std::shared_ptr<Slot>& slot, FramePtr frame) {
    std::lock_guard lock(m_mutex);
    slot->out.frame = std::move(frame);
    slot->ready = true;
    m_changed.notify_all();
}

void RenderPipeline::schedule() {
    const double step = av_q2d(av_inv_q(m_request.fps));
    const auto first = std::clamp<int64_t>(std::llround(m_request.startOutputTime / step), 0, m_frameCount - 1);
    m_feed->seek(m_request.map.sourceAt(double(first) * step));

    auto pair = std::make_shared<Pair>();
    pair->a = m_feed->next();
    if (!pair->a) throw Error("No video frames could be decoded.");
    pair->b = m_feed->next();
    m_usingHardware = m_reader->usingHardware();
    bool analysing = false;
    auto settings = m_request.interpolation;

    for (int64_t n = first; n < m_frameCount; n += stride()) {
        if (m_economy > 1) settings.quality = Quality::Fast;
        const double outTime = double(n) * step;
        const double source = m_request.map.sourceAt(outTime);
        while (pair->b && pair->b->pts <= source + 1e-6) {
            auto following = std::make_shared<Pair>();
            following->a = pair->b;
            following->b = m_feed->next();
            pair = std::move(following);
            if (pair->a->shotStart == 1) ++m_sceneCuts;
            analysing = false;
            if (m_cancelled) return;
        }

        auto slot = std::make_shared<Slot>();
        slot->out.index = n;
        slot->out.outputTime = outTime;
        slot->out.sourceTime = source;
        slot->out.original = pair->a;
        double t = 0;
        if (pair->b) t = std::clamp((source - pair->a->pts) / (pair->b->pts - pair->a->pts), 0.0, 1.0);
        const bool direct = !pair->b || t <= 0.002 || t >= 0.998 || settings.mode == InterpolationMode::Repeat;
        if (direct) {
            slot->out.frame = t >= 0.998 && settings.mode != InterpolationMode::Repeat ? pair->b : pair->a;
            slot->ready = true;
        }
        {
            std::unique_lock lock(m_mutex);
            m_changed.wait(lock, [this] { return m_cancelled || m_error || m_slots.size() < m_window; });
            if (m_cancelled || m_error) return;
            m_slots.push_back(slot);
            if (direct) m_changed.notify_all();
        }
        if (direct) continue;

        auto render = [this, pair, slot, t, settings] {
            if (m_cancelled) return;
            try { finish(slot, interpolate(pair->a, pair->b, pair->motion, t, settings, m_pool)); }
            catch (...) { fail(std::current_exception()); }
        };
        if (!analysing) {
            analysing = true;
            pair->waiting.push_back(std::move(render));
            m_workers->submit([this, pair, settings] {
                if (m_cancelled) return;
                try {
                    pair->motion = analysePair(*pair->a, *pair->b, settings);
                    if (pair->motion.sceneCut && pair->b->shotStart < 0) ++m_sceneCuts;
                } catch (...) { fail(std::current_exception()); return; }
                std::vector<std::function<void()>> ready;
                {
                    std::lock_guard lock(pair->mutex);
                    pair->ready = true;
                    ready.swap(pair->waiting);
                }
                // Reverse order: urgent tasks go to the front of the queue.
                for (auto it = ready.rbegin(); it != ready.rend(); ++it) m_workers->submit(std::move(*it), true);
            });
        } else {
            std::unique_lock lock(pair->mutex);
            if (pair->ready) {
                lock.unlock();
                m_workers->submit(std::move(render));
            } else {
                pair->waiting.push_back(std::move(render));
            }
        }
    }
}

bool RenderPipeline::next(RenderedFrame& out) {
    std::unique_lock lock(m_mutex);
    m_changed.wait(lock, [this] {
        return m_cancelled || m_error || (!m_slots.empty() && m_slots.front()->ready) || (m_done && m_slots.empty());
    });
    if (m_error) std::rethrow_exception(m_error);
    if (m_cancelled || m_slots.empty()) return false;
    out = std::move(m_slots.front()->out);
    m_slots.pop_front();
    m_changed.notify_all();
    return true;
}

} // namespace fm
