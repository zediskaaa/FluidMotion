#include "Types.h"

extern "C" {
#include <libavutil/error.h>
}

namespace fm {

AVPixelFormat PixelLayout::avFormat() const {
    const bool deep = bits > 8;
    if (shiftX == 0) return deep ? AV_PIX_FMT_YUV444P10LE : AV_PIX_FMT_YUV444P;
    if (shiftY == 0) return deep ? AV_PIX_FMT_YUV422P10LE : AV_PIX_FMT_YUV422P;
    return deep ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
}

size_t Frame::bytes() const {
    size_t n = 0;
    for (const auto& p : plane) n += p.total() * p.elemSize();
    return n;
}

FramePool::FramePool(size_t maxIdle) : m_state(std::make_shared<State>()) { m_state->maxIdle = maxIdle; }

std::shared_ptr<Frame> FramePool::acquire(int width, int height, PixelLayout layout) {
    std::unique_ptr<Frame> frame;
    {
        std::lock_guard lock(m_state->mutex);
        auto& idle = m_state->idle;
        if (!idle.empty()) {
            if (idle.back()->width == width && idle.back()->height == height && idle.back()->layout == layout) {
                frame = std::move(idle.back());
                idle.pop_back();
            } else {
                idle.clear();   // geometry changed: stale buffers are useless
            }
        }
    }
    if (!frame) {
        frame = std::make_unique<Frame>();
        frame->width = width;
        frame->height = height;
        frame->layout = layout;
        const int cw = (width + (1 << layout.shiftX) - 1) >> layout.shiftX;
        const int ch = (height + (1 << layout.shiftY) - 1) >> layout.shiftY;
        frame->plane[0].create(height, width, layout.cvType());
        frame->plane[1].create(ch, cw, layout.cvType());
        frame->plane[2].create(ch, cw, layout.cvType());
    }
    frame->pts = 0;
    frame->color = {};
    return { frame.release(), [state = m_state](Frame* f) {
        std::unique_ptr<Frame> owned(f);
        std::lock_guard lock(state->mutex);
        if (state->idle.size() < state->maxIdle) state->idle.push_back(std::move(owned));
    } };
}

std::string avErrorString(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, buf, sizeof buf);
    return buf;
}

} // namespace fm
