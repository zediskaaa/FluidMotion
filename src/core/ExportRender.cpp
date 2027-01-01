#include "ExportJob.h"

#include <chrono>
#include <cmath>
#include <deque>

namespace fm {

bool renderFile(const ExportSettings& s, const Text& path, bool withAudio, const std::atomic<bool>& cancelled,
                const std::function<void(const ExportProgress&)>& onProgress, ExportResult& result) {
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    RenderRequest request;
    request.path = s.input;
    request.map = s.map;
    request.fps = s.fps;
    request.interpolation = s.interpolation;
    request.reader.width = s.width;
    request.reader.height = s.height;
    request.reader.hardware = s.hardwareDecoding;
    request.threads = s.threads;

    std::unique_ptr<AudioStretcher> audio;
    if (withAudio) audio = std::make_unique<AudioStretcher>(s.input, s.map, s.audio);

    RenderPipeline pipeline(request);
    const int width = result.width = pipeline.width(), height = result.height = pipeline.height();
    const int64_t total = pipeline.frameCount();
    const double fps = av_q2d(s.fps);

    std::unique_ptr<Encoder> encoder;
    std::vector<float> samples;
    int64_t audioDone = 0;
    std::deque<std::pair<Clock::time_point, int64_t>> history{ { Clock::now(), 0 } };
    auto lastReport = Clock::now();

    for (int64_t done = 0; done < total;) {
        if (cancelled) return false;
        RenderedFrame frame;
        if (!pipeline.next(frame)) break;
        if (!encoder) {
            EncoderInput in;
            in.width = width;
            in.height = height;
            in.fps = s.fps;
            in.layout = pipeline.layout();
            in.color = frame.frame->color;
            in.audioChannels = audio ? audio->channels() : 0;
            encoder = std::make_unique<Encoder>(path, s.encoder, in);
            result.encoder = encoder->videoEncoderName();
            result.hardwareDecoder = pipeline.usingHardwareDecoder();
        }
        encoder->writeVideo(frame.frame);
        ++done;
        if (audio) {
            const int64_t until = std::llround(double(done) / fps * AudioSource::kRate);
            const int n = int(until - audioDone);
            samples.resize(size_t(n) * audio->channels());
            audio->read(samples.data(), n);
            encoder->writeAudio(samples.data(), n);
            audioDone = until;
        }

        const auto now = Clock::now();
        if (onProgress && (now - lastReport > std::chrono::milliseconds(150) || done == total)) {
            lastReport = now;
            history.emplace_back(now, done);
            while (history.size() > 2 && now - history.front().first > std::chrono::seconds(8)) history.pop_front();
            ExportProgress p;
            p.framesDone = done;
            p.framesTotal = total;
            const double span = std::chrono::duration<double>(now - history.front().first).count();
            if (span > 0.05) p.framesPerSecond = double(done - history.front().second) / span;
            if (std::chrono::duration<double>(now - started).count() > 1.0 && p.framesPerSecond > 0)
                p.secondsRemaining = double(total - done) / p.framesPerSecond;
            onProgress(p);
        }
        result.frames = done;
    }
    if (cancelled) return false;
    if (!encoder) throw Error("No frames were rendered.");
    encoder->finish();
    result.sceneCuts = pipeline.sceneCuts();
    return true;
}

} // namespace fm
