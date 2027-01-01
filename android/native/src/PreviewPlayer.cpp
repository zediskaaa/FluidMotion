#include "PreviewPlayer.h"
#include "AudioOutput.h"

#include <android/choreographer.h>
#include <android/looper.h>
#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

using namespace fm;

/// Planar YUV to the pixels of a surface, reusing the conversion context.
class PreviewPlayer::Converter {
public:
    bool convert(const Frame& f, uint8_t* out, int stride) {
        if (!m_sws || m_width != f.width || m_height != f.height || m_space != f.color.space || m_range != f.color.range) {
            m_sws.reset(sws_getContext(f.width, f.height, f.layout.avFormat(), f.width, f.height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr));
            if (!m_sws) return false;
            m_width = f.width;
            m_height = f.height;
            m_space = f.color.space;
            m_range = f.color.range;
            const int space = f.color.space == AVCOL_SPC_UNSPECIFIED ? (f.height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601) : int(f.color.space);
            sws_setColorspaceDetails(m_sws.get(), sws_getCoefficients(space), f.color.range == AVCOL_RANGE_JPEG,
                                     sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
        }
        const uint8_t* data[4] = { f.plane[0].data, f.plane[1].data, f.plane[2].data, nullptr };
        const int from[4] = { int(f.plane[0].step), int(f.plane[1].step), int(f.plane[2].step), 0 };
        uint8_t* to[4] = { out, nullptr, nullptr, nullptr };
        const int toStride[4] = { stride, 0, 0, 0 };
        return sws_scale(m_sws.get(), data, from, 0, f.height, to, toStride) > 0;
    }

private:
    SwsPtr m_sws;
    int m_width = 0, m_height = 0, m_space = -1, m_range = -1;
};

namespace {

/// Short sides of the picture while playing. A phone that cannot keep up gets the next one.
constexpr int kPlaySizes[] = { 540, 432, 360 };
constexpr int kStillSize = 720;

VideoReaderOptions previewReader(const MediaInfo& info, int shortSide) {
    VideoReaderOptions o;
    const double scale = std::min({ 1.0, double(shortSide) / std::min(info.width, info.height), shortSide * 16.0 / 9 / std::max(info.width, info.height) });
    o.width = std::max(2, int(std::lround(info.width * scale)) & ~1);
    o.height = std::max(2, int(std::lround(info.height * scale)) & ~1);
    o.hardware = false;
    o.forceEightBit420 = true;
    return o;
}

/// Lets a thread wait for the moments at which the display takes a new picture.
class Vsync {
public:
    Vsync() {
        ALooper_prepare(0);
        m_choreographer = AChoreographer_getInstance();
    }
    /// Nanoseconds on the monotonic clock. Falls back to a timer while the display is off.
    int64_t wait() {
        m_time = 0;
        if (m_choreographer && !m_pending) {
            m_pending = true;
            AChoreographer_postFrameCallback64(m_choreographer, [](int64_t time, void* self) {
                static_cast<Vsync*>(self)->m_time = time;
                static_cast<Vsync*>(self)->m_pending = false;
            }, this);
        }
        for (int tries = 0; !m_time && tries < 5; ++tries) ALooper_pollOnce(10, nullptr, nullptr, nullptr);
        return m_time ? m_time : now();
    }
    ~Vsync() {
        // The callback refers to this object, so it has to come before the object goes.
        for (int tries = 0; m_pending && tries < 50; ++tries) ALooper_pollOnce(10, nullptr, nullptr, nullptr);
    }
    static int64_t now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

private:
    AChoreographer* m_choreographer = nullptr;
    int64_t m_time = 0;
    bool m_pending = false;
};

/// Asks for a refresh rate the video fits into. Exists since Android 11.
void requestFrameRate(ANativeWindow* window, float rate) {
    using Function = int32_t (*)(ANativeWindow*, float, int8_t);
    static const auto set = reinterpret_cast<Function>(dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate"));
    if (set && window) set(window, rate, 1 /* fixed source */);
}

} // namespace

PreviewPlayer::PreviewPlayer() : m_converter(std::make_unique<Converter>()), m_otherConverter(std::make_unique<Converter>()) {
    m_stillThread = std::thread([this] { stillLoop(); });
}

PreviewPlayer::~PreviewPlayer() {
    pause();
    {
        std::lock_guard lock(m_stillMutex);
        m_quit = true;
    }
    m_stillWake.notify_one();
    m_stillThread.join();
    setWindow(nullptr);
}

// ---------------------------------------------------------------- drawing

void PreviewPlayer::setWindow(ANativeWindow* window) {
    std::lock_guard lock(m_windowMutex);
    if (m_window) ANativeWindow_release(m_window);
    m_window = window;
    draw();
}

void PreviewPlayer::setCompare(Compare mode, float split) {
    std::lock_guard lock(m_windowMutex);
    m_compare = mode;
    m_split = std::clamp(split, 0.f, 1.f);
    if (!m_playing) draw();
}

void PreviewPlayer::show(const FramePtr& processed, const FramePtr& original) {
    std::lock_guard lock(m_windowMutex);
    m_processed = processed;
    m_original = original;
    draw();
}

void PreviewPlayer::draw() {
    const FramePtr& frame = m_compare == Original ? m_original : m_processed;
    if (!m_window || !frame) return;
    ANativeWindow_setBuffersGeometry(m_window, frame->width, frame->height, AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM);
    ANativeWindow_Buffer buffer;
    if (ANativeWindow_lock(m_window, &buffer, nullptr) != 0) return;
    auto* out = static_cast<uint8_t*>(buffer.bits);
    const int stride = buffer.stride * 4;
    if (buffer.width >= frame->width && buffer.height >= frame->height) {
        m_converter->convert(*frame, out, stride);
        if (m_compare == Wipe && m_original != m_processed && m_original->width == frame->width && m_original->height == frame->height) {
            const size_t row = size_t(frame->width) * 4, from = size_t(std::lround(float(frame->width) * m_split)) * 4;
            m_other.resize(row * frame->height + 64);
            if (m_otherConverter->convert(*m_original, m_other.data(), int(row)))     // the original on the right
                for (int y = 0; y < frame->height; ++y) std::memcpy(out + size_t(y) * stride + from, m_other.data() + y * row + from, row - from);
        }
    }
    ANativeWindow_unlockAndPost(m_window);
}

// ---------------------------------------------------------------- state

void PreviewPlayer::fail(const char* message) {
    std::lock_guard lock(m_errorMutex);
    m_error = message;
}

std::string PreviewPlayer::takeError() {
    std::lock_guard lock(m_errorMutex);
    return std::exchange(m_error, {});
}

PreviewPlayer::Statistics PreviewPlayer::statistics() const {
    Statistics s{ m_shown, m_skipped, m_waits, m_rate };
    const auto size = m_info.path.empty() ? VideoReaderOptions{} : previewReader(m_info, kPlaySizes[m_sizeStep]);
    s.width = size.width;
    s.height = size.height;
    return s;
}

void PreviewPlayer::setSource(const MediaInfo& info) {
    pause();
    m_info = info;
    m_economy = m_sizeStep = 0;
    {
        std::lock_guard lock(m_windowMutex);
        m_processed = m_original = nullptr;
    }
    if (info.path.empty()) {
        std::lock_guard lock(m_stillMutex);
        m_stillRequest = StillRequest{};
        m_stillWake.notify_one();
    }
}

void PreviewPlayer::setJob(const ExportSettings& job) { m_job = job; }

void PreviewPlayer::showFrame(double sourceTime) {
    if (m_info.path.empty()) return;
    m_position = sourceTime;
    {
        std::lock_guard lock(m_stillMutex);
        m_stillRequest = StillRequest{ m_info, m_job, sourceTime };
    }
    m_stillWake.notify_one();
}

// ---------------------------------------------------------------- paused

void PreviewPlayer::stillLoop() {
    std::unique_ptr<VideoReader> reader;
    std::unique_ptr<FrameFeed> feed;
    std::optional<FrameFeed::Options> feedOptions;
    std::string path;
    FramePtr a, b;
    PairMotion motion;
    std::optional<InterpolationSettings> motionSettings;
    FramePool pool(3);

    const auto sameMotion = [](const InterpolationSettings& x, const InterpolationSettings& y) {
        return x.mode == y.mode && x.quality == y.quality && x.sceneDetection == y.sceneDetection && x.sceneSensitivity == y.sceneSensitivity;
    };
    for (;;) {
        StillRequest r;
        {
            std::unique_lock lock(m_stillMutex);
            m_stillWake.wait(lock, [this] { return m_quit || m_stillRequest; });
            if (m_quit) return;
            r = std::move(*m_stillRequest);
            m_stillRequest.reset();
        }
        const auto superseded = [this] {
            std::lock_guard lock(m_stillMutex);
            return m_quit || m_stillRequest.has_value() || m_playing;
        };
        try {
            if (r.info.path != path) {
                feed.reset();
                reader.reset();
                a = b = nullptr;
                motionSettings.reset();
                path = r.info.path;
                if (path.empty()) continue;
                reader = std::make_unique<VideoReader>(path, previewReader(r.info, kStillSize));
            }
            if (!reader) continue;
            // Same preparation as the export, so a paused frame is the frame that gets rendered.
            const auto& settings = r.job.interpolation;
            const auto options = FrameFeed::optionsFor(settings, r.job.map, r.job.fps, reader->nominalFrameDuration());
            if (!feed || !feedOptions || *feedOptions != options) {
                feed = std::make_unique<FrameFeed>(*reader, options);
                feedOptions = options;
                a = b = nullptr;
            }
            const double s = std::max(0.0, r.sourceTime);
            if (!(a && s >= a->pts - 1e-6 && (!b || s < b->pts))) {
                motionSettings.reset();
                // Decoding forward a little is cheaper than a seek.
                if (!a || !b || s < a->pts || s > b->pts + 0.7) {
                    feed->seek(s);
                    a = feed->next();
                    b = a ? feed->next() : nullptr;
                }
                while (b && b->pts <= s + 1e-6) {
                    if (superseded()) break;
                    a = b;
                    b = feed->next();
                }
                if (b && b->pts <= s + 1e-6) continue;   // a newer request is waiting
            }
            if (!a) continue;
            FramePtr shown = a;
            if (b && settings.mode != InterpolationMode::Repeat) {
                const double t = std::clamp((s - a->pts) / (b->pts - a->pts), 0.0, 1.0);
                if (t > 0.002 && t < 0.998) {
                    if (!motionSettings || !sameMotion(*motionSettings, settings)) {
                        motion = analysePair(*a, *b, settings);
                        motionSettings = settings;
                    }
                    shown = interpolate(a, b, motion, t, settings, pool);
                }
            }
            if (!superseded()) show(shown, a);
        } catch (const std::exception& e) {
            feed.reset();
            reader.reset();
            path.clear();
            fail(e.what());
        }
    }
}

// ---------------------------------------------------------------- playing

void PreviewPlayer::play(double from) {
    pause();
    if (m_info.path.empty()) return;
    const auto& map = m_job.map;
    if (from < map.inPoint() || from >= map.outPoint() - 1e-3) from = map.inPoint();
    StillRequest r{ m_info, m_job, from };
    // Displays rarely show more than 60 pictures a second: skip whole frames instead of making what cannot be seen.
    while (av_q2d(r.job.fps) > 75) r.job.fps.den *= 2;
    r.job.interpolation.quality = Quality::Fast;        // at the size of the preview the finer ones look the same
    m_position = from;
    m_stopPlayback = false;
    m_ended = false;
    m_shown = m_skipped = m_waits = 0;
    m_playing = true;
    m_playThread = std::thread([this, r] { playLoop(r); });
}

void PreviewPlayer::pause() {
    m_stopPlayback = true;
    if (m_playThread.joinable()) m_playThread.join();
    m_playing = false;
}

void PreviewPlayer::playLoop(StillRequest r) {
    bool ended = false;
    try {
        const double startTime = r.job.map.outputAt(r.sourceTime), endTime = r.job.map.duration();
        RenderRequest request;
        request.path = r.info.path;
        request.map = r.job.map;
        request.fps = r.job.fps;
        request.interpolation = r.job.interpolation;
        request.reader = previewReader(r.info, kPlaySizes[m_sizeStep]);
        request.startOutputTime = startTime;
        request.background = false;     // somebody is watching
        RenderPipeline pipeline(request);

        struct Ready { FramePtr frame, original; double time, sourceTime; };
        std::mutex mutex;
        std::condition_variable changed;
        std::deque<Ready> ready;
        bool finished = false;
        std::exception_ptr error;
        // Planar frames are small, so more than a second can wait here. That carries the preview over hard moments.
        constexpr size_t kBuffered = 72, kResume = 10;
        pipeline.setEconomy(m_economy);
        m_rate = av_q2d(r.job.fps) / pipeline.stride();

        std::thread producer([&] {
            using Clock = std::chrono::steady_clock;
            try {
                RenderedFrame f;
                const auto roomy = [&] { return m_stopPlayback || ready.size() < kBuffered; };
                int measured = 0, unaffected = 0;   // frames that were under way before the last change
                Clock::time_point since;
                while (!m_stopPlayback && pipeline.next(f)) {
                    std::unique_lock lock(mutex);
                    // Fewer frames at an even pace look better than all of them with stops, so the rate goes down
                    // before the buffer runs dry.
                    if (unaffected > 0) --unaffected;
                    else if (!roomy() || measured++ == 0) { measured = 1; since = Clock::now(); }   // a full buffer: fast enough
                    else if (measured > 24 && ready.size() < kBuffered / 3) {
                        const double needed = av_q2d(r.job.fps) / pipeline.stride();
                        const double made = (measured - 1) / std::chrono::duration<double>(Clock::now() - since).count();
                        if (made < needed) {
                            // A smaller picture can only start with the next playback.
                            if (made < needed * 0.9 && m_sizeStep + 1 < int(std::size(kPlaySizes)) && (m_economy > 0 || made > needed * 0.6)) ++m_sizeStep;
                            if (m_economy < 1) {
                                pipeline.setEconomy(++m_economy);
                                m_rate = av_q2d(r.job.fps) / pipeline.stride();
                                unaffected = int(pipeline.window());
                            }
                            measured = 0;
                        }
                    }
                    changed.wait(lock, roomy);
                    ready.push_back({ std::move(f.frame), std::move(f.original), f.outputTime, f.sourceTime });
                    changed.notify_all();
                }
            } catch (...) { error = std::current_exception(); }
            std::lock_guard lock(mutex);
            finished = true;
            changed.notify_all();
        });

        AudioOutput audio;
        std::unique_ptr<AudioStretcher> stretcher;
        bool haveAudio = false;
        if (r.info.hasAudio && r.job.audio != AudioMode::Mute) {
            try {
                stretcher = std::make_unique<AudioStretcher>(r.info.path, r.job.map, r.job.audio);
                stretcher->seek(startTime);
                int64_t pulled = 0;
                haveAudio = audio.start(stretcher->channels(), AudioSource::kRate, [this, &stretcher, startTime, endTime, pulled](float* out, int n) mutable {
                    const size_t count = size_t(n) * stretcher->channels();
                    bool silent = m_muted;
                    try {
                        if (startTime + double(pulled) / AudioSource::kRate < endTime) stretcher->read(out, n);
                        else silent = true;
                    } catch (...) { silent = true; }
                    pulled += n;
                    if (silent) std::fill(out, out + count, 0.f);
                });
            } catch (const Error&) { haveAudio = false; }   // unreadable audio should not block the picture
        }

        {
            std::lock_guard lock(m_windowMutex);
            requestFrameRate(m_window, float(av_q2d(r.job.fps)));
        }
        Vsync vsync;
        // The clock follows the display and is pulled gently towards the sound. The position of the sound alone jumps
        // by a few milliseconds, which would show as frames that stay for too long or not at all.
        bool running = false, first = true;
        double anchorTime = startTime;      // output time at anchorAt
        int64_t anchorAt = 0;
        const auto clock = [&](int64_t at) { return anchorTime + (running ? double(at - anchorAt) * 1e-9 : 0); };

        while (!m_stopPlayback) {
            const int64_t at = vsync.wait();
            std::unique_lock lock(mutex);
            if (!running) {
                if (ready.size() < kResume && !finished) continue;
                if (ready.empty()) { ended = true; break; }
                // The first frame now, or as soon as the sound is out.
                anchorTime = ready.front().time - (haveAudio && first ? audio.latency() : 0);
                anchorAt = at;
                audio.setPaused(false);
                running = true;
                first = false;
            }
            const double now = clock(at);
            if (haveAudio && now > startTime + 0.1) {
                const double heard = audio.playedSeconds(at);
                const double off = startTime + heard - now;
                if (heard >= 0) anchorTime += std::abs(off) > 0.25 ? off : off * 0.02;
            }
            if (ready.empty()) {
                if (finished) { ended = true; break; }
                anchorTime = now;
                running = false;
                audio.setPaused(true);
                ++m_waits;
                continue;
            }
            // Half a frame early is as good as half a frame late.
            const double half = 0.5 * pipeline.stride() / av_q2d(r.job.fps);
            if (ready.front().time > now + half) continue;
            while (ready.size() > 1 && ready[1].time <= now + half) { ready.pop_front(); ++m_skipped; }
            Ready next = std::move(ready.front());
            ready.pop_front();
            changed.notify_all();
            lock.unlock();
            m_position = next.sourceTime;
            show(next.frame, next.original);
            ++m_shown;
        }
        {
            // The producer may be waiting for room or for the pipeline.
            std::lock_guard lock(mutex);
            if (!ended) m_stopPlayback = true;
            changed.notify_all();
        }
        pipeline.cancel();
        producer.join();
        audio.stop();
        if (error && ended) std::rethrow_exception(error);
    } catch (const std::exception& e) {
        fail(e.what());
        ended = true;
    }
    if (ended) {
        m_ended = true;
        m_playing = false;
    }
}
