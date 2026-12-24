#include "PreviewEngine.h"
#include "AudioOutput.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>

using namespace fm;

namespace {

/// Planar YUV to a QImage, reusing the conversion context.
class ImageConverter {
public:
    QImage convert(const Frame& f) {
        QImage image(f.width, f.height, QImage::Format_RGB32);
        if (!m_sws || m_size != image.size()) {
            m_sws.reset(sws_getContext(f.width, f.height, f.layout.avFormat(), f.width, f.height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr));
            m_size = image.size();
            if (!m_sws) return {};
            const int space = f.color.space == AVCOL_SPC_UNSPECIFIED ? (f.height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601) : int(f.color.space);
            sws_setColorspaceDetails(m_sws.get(), sws_getCoefficients(space), f.color.range == AVCOL_RANGE_JPEG,
                                     sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
        }
        const uint8_t* data[4] = { f.plane[0].data, f.plane[1].data, f.plane[2].data, nullptr };
        const int stride[4] = { int(f.plane[0].step), int(f.plane[1].step), int(f.plane[2].step), 0 };
        uint8_t* out[4] = { image.bits(), nullptr, nullptr, nullptr };
        const int outStride[4] = { int(image.bytesPerLine()), 0, 0, 0 };
        sws_scale(m_sws.get(), data, stride, 0, f.height, out, outStride);
        return image;
    }

private:
    SwsPtr m_sws;
    QSize m_size;
};

VideoReaderOptions previewReader(QSize size, bool hardware) {
    VideoReaderOptions o;
    o.width = size.width();
    o.height = size.height();
    o.hardware = hardware;
    o.forceEightBit420 = true;
    return o;
}

} // namespace

PreviewEngine::PreviewEngine(QObject* parent) : QObject(parent) {
    qRegisterMetaType<PreviewFrame>();
    m_stillThread = std::thread([this] { stillLoop(); });
}

PreviewEngine::~PreviewEngine() {
    m_stopPlayback = true;
    if (m_playThread.joinable()) m_playThread.join();
    {
        std::lock_guard lock(m_stillMutex);
        m_quit = true;
    }
    m_stillWake.notify_one();
    m_stillThread.join();
}

QSize PreviewEngine::previewSize(const MediaInfo& info) {
    QSize size(info.width, info.height);
    const QSize box = info.width >= info.height ? QSize(1280, 720) : QSize(720, 1280);
    if (size.width() > box.width() || size.height() > box.height()) size.scale(box, Qt::KeepAspectRatio);
    return { std::max(2, size.width() & ~1), std::max(2, size.height() & ~1) };
}

void PreviewEngine::setSource(const MediaInfo& info) {
    pause();
    m_info = info;
}

void PreviewEngine::clearSource() {
    pause();
    m_info = {};
    std::lock_guard lock(m_stillMutex);
    m_stillRequest = StillRequest{};   // empty path releases the file
    m_stillWake.notify_one();
}

void PreviewEngine::deliver(PreviewFrame frame) {
    {
        std::lock_guard lock(m_deliverMutex);
        const bool pending = m_latest.has_value();
        m_latest = std::move(frame);
        if (pending) return;
    }
    QMetaObject::invokeMethod(this, [this] {
        std::optional<PreviewFrame> next;
        {
            std::lock_guard lock(m_deliverMutex);
            next.swap(m_latest);
        }
        if (next) emit frameReady(*next);
    }, Qt::QueuedConnection);
}

/// Starting the GPU decoder takes longer than decoding a few smaller frames on the CPU.
bool PreviewEngine::gpuDecoding() const {
    return m_settings.hardwareDecoding && qint64(m_info.width) * m_info.height > 1920 * 1088;
}

void PreviewEngine::showFrame(double sourceTime) {
    if (m_info.path.isEmpty()) return;
    {
        std::lock_guard lock(m_stillMutex);
        m_stillRequest = StillRequest{ m_info.path, previewSize(m_info), sourceTime, m_settings };
        m_stillRequest->settings.hardwareDecoding = gpuDecoding();
    }
    m_stillWake.notify_one();
}

void PreviewEngine::stillLoop() {
    std::unique_ptr<VideoReader> reader;
    std::unique_ptr<FrameFeed> feed;
    std::optional<FrameFeed::Options> feedOptions;
    QString path;
    bool hardware = true;
    FramePtr a, b;
    PairMotion motion;
    std::optional<InterpolationSettings> motionSettings;
    FramePool pool(3);
    ImageConverter converter;

    const auto sameMotion = [](const InterpolationSettings& x, const InterpolationSettings& y) {
        return x.mode == y.mode && x.quality == y.quality && x.sceneDetection == y.sceneDetection &&
               x.sceneSensitivity == y.sceneSensitivity && x.gpuFlow == y.gpuFlow;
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
            return m_quit || m_stillRequest.has_value();
        };
        try {
            if (r.path != path || hardware != r.settings.hardwareDecoding) {
                feed.reset();
                reader.reset();
                a = b = nullptr;
                motionSettings.reset();
                path = r.path;
                hardware = r.settings.hardwareDecoding;
                if (path.isEmpty()) continue;
                reader = std::make_unique<VideoReader>(path, previewReader(r.size, hardware));
            }
            if (!reader) continue;
            // Same preparation as the export, so a paused frame is the frame that gets rendered.
            const auto options = FrameFeed::optionsFor(r.settings.interpolation, r.settings.map, r.settings.fps, reader->nominalFrameDuration());
            if (!feed || !feedOptions || *feedOptions != options) {
                feed = std::make_unique<FrameFeed>(*reader, options);
                feedOptions = options;
                a = b = nullptr;
            }
            const double s = std::max(0.0, r.sourceTime);
            const bool inside = a && s >= a->pts - 1e-6 && (!b || s < b->pts);
            if (!inside) {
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
            if (b && r.settings.interpolation.mode != InterpolationMode::Repeat) {
                const double t = std::clamp((s - a->pts) / (b->pts - a->pts), 0.0, 1.0);
                if (t > 0.002 && t < 0.998) {
                    if (!motionSettings || !sameMotion(*motionSettings, r.settings.interpolation)) {
                        motion = analysePair(*a, *b, r.settings.interpolation);
                        motionSettings = r.settings.interpolation;
                    }
                    shown = interpolate(a, b, motion, t, r.settings.interpolation, pool);
                }
            }
            PreviewFrame out;
            out.original = converter.convert(*a);
            out.processed = shown == a ? out.original : converter.convert(*shown);
            out.sourceTime = s;
            if (!superseded()) deliver(std::move(out));
        } catch (const std::exception& e) {
            feed.reset();
            reader.reset();
            path.clear();
            emit failed(QString::fromUtf8(e.what()));
        }
    }
}

void PreviewEngine::play(double fromSourceTime) {
    pause();
    if (m_info.path.isEmpty()) return;
    const auto& map = m_settings.map;
    if (fromSourceTime < map.inPoint() || fromSourceTime >= map.outPoint() - 1e-3) fromSourceTime = map.inPoint();
    StillRequest r{ m_info.path, previewSize(m_info), fromSourceTime, m_settings };
    r.settings.hardwareDecoding = gpuDecoding();
    // Displays rarely exceed 60 Hz: skip whole frames instead of rendering what cannot be seen.
    while (av_q2d(r.settings.fps) > 75) r.settings.fps.den *= 2;
    // Keep dense footage at near-original speed in real time.
    const double pairsPerSecond = m_info.frameRate * map.speedAt(fromSourceTime);
    auto& q = r.settings.interpolation.quality;
    if (pairsPerSecond > 20) q = Quality::Fast;
    else q = std::min(q, Quality::Balanced);

    m_stopPlayback = false;
    m_playing = true;
    const bool withAudio = m_info.hasAudio && m_settings.audio != AudioMode::Mute;
    m_playThread = std::thread([this, r, withAudio] { playLoop(r, withAudio); });
    emit playingChanged(true);
}

void PreviewEngine::pause() {
    m_stopPlayback = true;
    if (m_playThread.joinable()) m_playThread.join();
    ++m_playGeneration;
    if (m_playing) {
        m_playing = false;
        emit playingChanged(false);
    }
}

void PreviewEngine::playLoop(StillRequest r, bool withAudio) {
    using Clock = std::chrono::steady_clock;
    const int generation = m_playGeneration;
    bool ended = false;
    try {
        const double startTime = r.settings.map.outputAt(r.sourceTime);
        RenderRequest request;
        request.path = r.path;
        request.map = r.settings.map;
        request.fps = r.settings.fps;
        request.interpolation = r.settings.interpolation;
        request.reader = previewReader(r.size, r.settings.hardwareDecoding);
        request.startOutputTime = startTime;
        request.background = false;     // somebody is watching
        RenderPipeline pipeline(request);

        struct Ready { PreviewFrame frame; double time; };
        std::mutex mutex;
        std::condition_variable changed;
        std::deque<Ready> ready;
        bool finished = false;
        std::exception_ptr error;
        constexpr size_t kBuffered = 24, kResume = 6;
        // Fewer frames at an even pace look better than all of them with stops, so lower the rate
        // before the buffer runs dry.
        if (Clock::now() - m_economySet > std::chrono::minutes(1)) m_economy = 0;
        pipeline.setEconomy(m_economy);

        std::thread producer([&] {
            try {
                ImageConverter processed, original;
                FramePtr lastOriginal;
                QImage lastImage;
                RenderedFrame f;
                const auto roomy = [&] { return m_stopPlayback || ready.size() < kBuffered; };
                int measured = 0, unaffected = 0;   // frames that were under way before the last change
                Clock::time_point since;
                while (!m_stopPlayback && pipeline.next(f)) {
                    if (f.original != lastOriginal) {
                        lastOriginal = f.original;
                        lastImage = original.convert(*f.original);
                    }
                    Ready item{ { f.frame == f.original ? lastImage : processed.convert(*f.frame), lastImage, f.sourceTime }, f.outputTime };
                    std::unique_lock lock(mutex);
                    if (unaffected > 0) --unaffected;
                    else if (!roomy() || measured++ == 0) { measured = 1; since = Clock::now(); }   // a full buffer: fast enough
                    else if (measured > 10 && m_economy < 2 && ready.size() < kBuffered / 2) {
                        const double needed = av_q2d(r.settings.fps) / pipeline.stride();
                        if ((measured - 1) / std::chrono::duration<double>(Clock::now() - since).count() < needed) {
                            pipeline.setEconomy(++m_economy);
                            m_economySet = Clock::now();
                            unaffected = int(pipeline.window());
                            measured = 0;
                        }
                    }
                    changed.wait(lock, roomy);
                    ready.push_back(std::move(item));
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
        if (withAudio) {
            try {
                stretcher = std::make_unique<AudioStretcher>(r.path, r.settings.map, r.settings.audio);
                stretcher->seek(startTime);
                const double end = r.settings.map.duration();
                int64_t pulled = 0;
                haveAudio = audio.start(stretcher->channels(), AudioSource::kRate, [this, &stretcher, end, startTime, pulled](float* out, int n) mutable {
                    const size_t count = size_t(n) * stretcher->channels();
                    try {
                        if (startTime + double(pulled) / AudioSource::kRate < end) stretcher->read(out, n);
                        else std::fill(out, out + count, 0.f);
                    } catch (...) { std::fill(out, out + count, 0.f); }
                    pulled += n;
                    if (m_muted) std::fill(out, out + count, 0.f);
                });
            } catch (const Error&) { haveAudio = false; }   // unreadable audio should not block the picture
        }

        // The clock only runs while frames are available, so sound and picture wait for each other.
        bool running = false;
        double elapsed = 0;
        auto resumed = Clock::now();
        const auto clock = [&] {
            if (haveAudio) return startTime + audio.playedSeconds();
            return startTime + elapsed + (running ? std::chrono::duration<double>(Clock::now() - resumed).count() : 0);
        };
        const auto setRunning = [&](bool on) {
            if (on == running) return;
            if (haveAudio) audio.setPaused(!on);
            else if (on) resumed = Clock::now();
            else elapsed += std::chrono::duration<double>(Clock::now() - resumed).count();
            running = on;
        };

        while (!m_stopPlayback) {
            std::unique_lock lock(mutex);
            const size_t needed = running ? 1 : kResume;
            if (ready.size() < needed && !finished) {
                setRunning(false);
                changed.wait_for(lock, std::chrono::milliseconds(20));
                continue;
            }
            if (ready.empty()) { ended = true; break; }
            setRunning(true);
            const double now = clock();
            while (ready.size() > 1 && ready[1].time <= now) ready.pop_front();   // late: drop
            const double wait = ready.front().time - now;
            if (wait > 0.0015) {
                lock.unlock();
                std::this_thread::sleep_for(std::chrono::duration<double>(std::min(wait, 0.01)));
                continue;
            }
            PreviewFrame frame = std::move(ready.front().frame);
            ready.pop_front();
            changed.notify_all();
            lock.unlock();
            deliver(std::move(frame));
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
        emit failed(QString::fromUtf8(e.what()));
        ended = true;
    }
    if (ended)
        QMetaObject::invokeMethod(this, [this, generation] {
            if (generation != m_playGeneration) return;
            pause();
            emit reachedEnd();
        }, Qt::QueuedConnection);
}
