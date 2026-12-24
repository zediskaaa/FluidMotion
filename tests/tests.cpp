// Engine tests against synthetic footage whose ground truth is known exactly.
#include "AutoSettings.h"
#include "ExportJob.h"
#include "MediaProbe.h"
#include "SpeedCurve.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <opencv2/imgproc.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <map>

using namespace fm;

static int g_failures = 0;
#define CHECK(cond, ...)                                             \
    do {                                                             \
        const bool ok_ = (cond);                                     \
        std::printf("%s ", ok_ ? "  ok  " : " FAIL ");               \
        std::printf(__VA_ARGS__);                                    \
        std::printf("\n");                                           \
        std::fflush(stdout);                                         \
        if (!ok_) ++g_failures;                                      \
    } while (0)

// ---------------------------------------------------------------- synthetic footage

static cv::Mat texture(int w, int h, int seed, double lo, double hi) {
    cv::Mat out(h, w, CV_32F, cv::Scalar(0));
    cv::RNG rng(seed);
    for (int cell : { 64, 24, 10, 5 }) {
        cv::Mat noise(h / cell + 3, w / cell + 3, CV_32F), up;
        rng.fill(noise, cv::RNG::UNIFORM, 0, 1);
        cv::resize(noise, up, { w, h }, 0, 0, cv::INTER_CUBIC);
        out += up * (cell / 64.0 + 0.25);
    }
    cv::normalize(out, out, lo, hi, cv::NORM_MINMAX);
    return out;
}

/// Panning background, a faster foreground disc that occludes it, and a fixed caption.
struct Scene {
    int w, h;
    cv::Mat background, object;
    double pan, speed;
    bool caption;
    Scene(int w_, int h_, int seed, double pan_ = 60, double speed_ = 240, bool caption_ = true)
        : w(w_), h(h_), background(texture(w_ * 2, h_ + 64, seed, 40, 170)), object(texture(h_ / 2, h_ / 2, seed + 1, 90, 235)),
          pan(pan_), speed(speed_), caption(caption_) {}

    std::shared_ptr<Frame> render(double t, FramePool& pool, int bits = 8) const {
        cv::Mat img;
        cv::Mat shift = cv::Mat_<double>({ 2, 3 }, { 1, 0, -(20 + pan * t), 0, 1, -(20 + 8 * std::sin(t * 2)) });
        cv::warpAffine(background, img, shift, { w, h }, cv::INTER_CUBIC, cv::BORDER_REFLECT);
        const double d = object.cols, cx = w * 0.2 + speed * t, cy = h * 0.5 + h * 0.1 * std::sin(t * 3);
        cv::Mat place = cv::Mat_<double>({ 2, 3 }, { 1, 0, cx - d / 2, 0, 1, cy - d / 2 }), obj, mask;
        cv::warpAffine(object, obj, place, { w, h }, cv::INTER_CUBIC, cv::BORDER_REPLICATE);
        mask.create(h, w, CV_32F);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                mask.at<float>(y, x) = float(std::clamp(d * 0.45 - std::hypot(x - cx, y - cy) + 0.5, 0.0, 1.0));
        img = img.mul(1 - mask) + obj.mul(mask);
        if (caption) cv::putText(img, "FIXED CAPTION", { w / 20, h - h / 12 }, cv::FONT_HERSHEY_SIMPLEX, h / 360.0, cv::Scalar(235), std::max(1, h / 200), cv::LINE_AA);
        auto f = pool.acquire(w, h, { bits, 1, 1 });
        const double gain = bits > 8 ? 4 : 1;
        img.convertTo(f->plane[0], f->plane[0].type(), gain);
        cv::Mat half;
        cv::resize(img, half, f->plane[1].size(), 0, 0, cv::INTER_AREA);
        half.convertTo(f->plane[1], f->plane[1].type(), 0.3 * gain, 90 * gain);
        half.convertTo(f->plane[2], f->plane[2].type(), -0.3 * gain, 160 * gain);
        f->pts = t;
        f->color.space = AVCOL_SPC_BT709;
        return f;
    }
};

static double psnr(const cv::Mat& a, const cv::Mat& b, double peak = 255) {
    cv::Mat d;
    cv::absdiff(a, b, d);
    d.convertTo(d, CV_64F);
    return 10 * std::log10(peak * peak / std::max(d.dot(d) / double(d.total()), 1e-9));
}

static const std::pair<const char*, InterpolationMode> kModes[] = {
    { "flow", InterpolationMode::OpticalFlow }, { "block", InterpolationMode::MotionCompensated },
    { "blend", InterpolationMode::Blend }, { "repeat", InterpolationMode::Repeat } };

/// Writes a clip with a white flash and a 1 kHz beep at the start of every second.
static void writeSyncClip(const QString& path, int w, int h, double seconds, AVRational fps, VideoCodec codec = VideoCodec::H264, int bits = 8, int cutAt = -1) {
    FramePool pool;
    const Scene one(w, h, 5), two(w, h, 99, 30, 100);
    EncoderSettings es;
    es.codec = codec;
    es.choice = EncoderChoice::Software;
    es.speed = EncodeSpeed::Fast;
    EncoderInput in;
    in.width = w; in.height = h; in.fps = fps;
    in.layout = { bits, 1, 1 };
    in.color.space = AVCOL_SPC_BT709;
    in.audioChannels = 2;
    Encoder enc(path, es, in);
    const int n = int(std::lround(seconds * av_q2d(fps)));
    int64_t audio = 0;
    for (int i = 0; i < n; ++i) {
        const double t = i / av_q2d(fps);
        auto f = (cutAt >= 0 && i >= cutAt ? two : one).render(t, pool, bits);
        if (std::fmod(t + 1e-6, 1.0) < 0.1) f->plane[0](cv::Rect(0, 0, w / 4, h / 4)) = cv::Scalar(bits > 8 ? 940 : 235);
        else f->plane[0](cv::Rect(0, 0, w / 4, h / 4)) = cv::Scalar(bits > 8 ? 64 : 16);
        enc.writeVideo(f);
        const int64_t until = std::llround((i + 1) / av_q2d(fps) * 48000);
        std::vector<float> s;
        for (; audio < until; ++audio) {
            const double at = audio / 48000.0;
            const float v = std::fmod(at, 1.0) < 0.1 ? float(0.6 * std::sin(2 * CV_PI * 1000 * at)) : 0.f;
            s.push_back(v);
            s.push_back(v);
        }
        enc.writeAudio(s.data(), int(s.size() / 2));
    }
    enc.finish();
}

// ---------------------------------------------------------------- tests

static void testTimeMap() {
    for (double v : { 0.05, 0.1, 0.25, 0.5, 1.0 }) {
        const auto m = TimeMap::constant(1, 5, v);
        CHECK(std::abs(m.duration() - 4 / v) < 1e-9, "constant %.2fx: 4 s become %.3f s", v, m.duration());
    }
    const std::pair<const char*, Ease> eases[] = { { "linear", kEaseLinear }, { "smooth", kEaseSmooth }, { "ease in", kEaseIn }, { "ease out", kEaseOut },
                                                   { "sharp", kEaseSharp }, { "vertical", { 1, 0, 0, 1 } }, { "corner", { 0, 1, 0, 1 } } };
    for (const auto& [name, ease] : eases) {
        const std::vector<SpeedKey> keys{ { 1, 1.0, ease }, { 2, 0.1, ease }, { 3, 0.1, ease }, { 4, 0.8, ease } };
        const auto m = TimeMap::curve(0.5, 6, keys);
        double integral = 0, worst = 0, off = 0, previous = -1;
        const int n = 200'000;
        for (int i = 0; i < n; ++i) integral += 5.5 / n / TimeMap::speedFromKeys(keys, 0.5 + 5.5 * (i + 0.5) / n);
        bool monotonic = true;
        for (int i = 0; i <= 2000; ++i) {
            const double t = m.duration() * i / 2000, s = m.sourceAt(t);
            worst = std::max(worst, std::abs(m.outputAt(s) - t));
            // The engine must run at the speed the graph shows. Compared a hair apart in time, since a curve may be vertical.
            const double a = TimeMap::speedFromKeys(keys, s - 0.002), b = TimeMap::speedFromKeys(keys, s + 0.002), v = m.speedAt(s);
            off = std::max(off, std::max(std::min(a, b) - v, v - std::max(a, b)) / v);
            monotonic &= s > previous;
            previous = s;
        }
        CHECK(std::abs(integral - m.duration()) < 0.02, "curve %s: duration %.4f, numeric integral %.4f", name, m.duration(), integral);
        CHECK(worst < 1e-6 && monotonic && off < 0.01, "curve %s: inverse error %.2e, monotonic, off the graph by %.3f %%", name, worst, off * 100);
    }
    {   // normal parts really are normal, and a trim inside a ramp changes nothing about the rest
        const std::vector<SpeedKey> keys{ { 1, 1 }, { 2, 0.25 }, { 3, 0.25 }, { 4, 1 } };
        const auto whole = TimeMap::curve(0, 6, keys), part = TimeMap::curve(1.5, 3.5, keys);
        CHECK(std::abs(whole.outputAt(1) - 1) < 1e-9 && std::abs(whole.outputAt(6) - whole.outputAt(4) - 2) < 1e-9 && std::abs(whole.outputAt(3) - whole.outputAt(2) - 4) < 1e-9, "normal parts keep their length, one slow second takes four");
        CHECK(std::abs((whole.outputAt(3.5) - whole.outputAt(1.5)) - part.duration()) < 0.002, "trimming inside a ramp: %.4f s of %.4f s", part.duration(), whole.outputAt(3.5) - whole.outputAt(1.5));
        CHECK(std::abs(whole.slowest() - 0.25) < 1e-9, "slowest point of the curve");
    }
}

static void testSpeedCurve() {
    // Two keyframes, slow in between: everything outside stays exactly as it was.
    SpeedCurve c(100);
    CHECK(c.marks().empty() && TimeMap::curve(0, 100, c.keys()).duration() == 100, "without keyframes the clip runs at normal speed");
    CHECK(c.addMark(10) && c.addMark(12) && !c.addMark(12.01) && c.marks().size() == 2, "keyframes can be placed, but not on top of each other");
    CHECK(TimeMap::curve(0, 100, c.keys()).duration() == 100, "placing keyframes changes nothing");
    CHECK(c.partAt(12) == 1 && c.partAt(10) == 1 && c.partAt(11) == 1 && c.partAt(5) == 0 && c.partAt(12.5) == 2, "on either keyframe the part between them is meant");
    c.setSpeed(1, 0.08);
    auto m = TimeMap::curve(0, 100, c.keys());
    CHECK(std::abs(m.outputAt(10) - 10) < 1e-9 && std::abs(m.duration() - m.outputAt(12) - 88) < 1e-9 && m.speedAt(9.999) == 1 && m.speedAt(12.001) == 1, "slowing it leaves everything before and after alone");
    CHECK(std::abs(m.speedAt(11) - 0.08) < 1e-9 && std::abs(m.speedAt(10.31) - 0.08) < 1e-9 && m.speedAt(10.1) > 0.3, "inside, the speed is reached after a short ramp");
    c.setRamps(1, 0, 0);
    m = TimeMap::curve(0, 100, c.keys());
    CHECK(std::abs(m.duration() - (98 + 2 / 0.08)) < 1e-6 && std::abs(m.sourceAt(m.outputAt(10.5)) - 10.5) < 1e-9, "instant changes: %.3f s", m.duration());
    CHECK(std::abs(TimeMap::curve(10, 12, c.keys()).duration() - 25) < 1e-6, "trimmed to exactly the slow part: all of it is slow");
    c.setRamps(1, 5, 15);
    CHECK(std::abs(c.ramps(1).first - 0.5) < 1e-9 && std::abs(c.ramps(1).second - 1.5) < 1e-9, "ramps longer than the part share it");

    auto split = c;
    split.setRamps(1, 0.2, 0.3);
    const double before = TimeMap::curve(0, 100, split.keys()).duration();
    split.addMark(11);
    CHECK(std::abs(TimeMap::curve(0, 100, split.keys()).duration() - before) < 1e-9 && split.parts().size() == 4, "a keyframe inside the slow part changes nothing");
    split.setSpeed(1, 0.5);
    CHECK(split.parts()[2].speed == 0.08 && TimeMap::curve(0, 100, split.keys()).speedAt(10.99) == 0.5, "neighbouring slow parts keep their own speeds");
    split.removeMark(1);
    CHECK(split.parts().size() == 3 && split.parts()[1].speed == 0.5, "removing a keyframe keeps the faster speed");
    split.removeMark(0);
    split.removeMark(0);
    CHECK(TimeMap::curve(0, 100, split.keys()).duration() == 100, "without keyframes all is normal again");
    c.clearPart(1);
    CHECK(c == SpeedCurve(100), "a slow part can be undone with its keyframes");

    SpeedCurve one(10);
    one.addMark(4);
    one.setSpeed(0, 0.1);
    one.setSpeed(1, 0.1);
    CHECK(TimeMap::curve(0, 10, one.keys()).duration() == 10, "a single keyframe cannot slow anything down");

    SpeedCurve edge(10);
    edge.addMark(0);
    edge.addMark(3);
    edge.setSpeed(edge.partAt(0), 0.25);
    CHECK(TimeMap::curve(0, 10, edge.keys()).speedAt(0) == 0.25 && TimeMap::curve(0, 10, edge.keys()).speedAt(5) == 1, "slow from the very first frame");
    edge.moveMark(1, 20);
    CHECK(edge.marks()[1] == 10 && TimeMap::curve(0, 10, edge.keys()).speedAt(10) == 0.25, "and up to the very last one");
    edge.removeMark(0);
    CHECK(TimeMap::curve(0, 10, edge.keys()).duration() == 10, "removing the keyframe at the start brings back normal speed");
    const auto batch = c.scaled(50);
    CHECK(batch.duration() == 50, "curves stretch to other clips");

    for (int i = 0; i < kSpeedPresets; ++i) {
        const auto preset = SpeedCurve::preset(SpeedPreset(i), 60, 2, 10);
        const auto map = TimeMap::curve(2, 10, preset.keys());
        const auto whole = TimeMap::curve(0, 60, preset.keys());
        CHECK(map.slowest() < 0.31 && std::abs(whole.outputAt(2) - 2) < 1e-9 && std::abs(whole.duration() - whole.outputAt(10) - 50) < 1e-9, "preset %d: 8 s become %.1f s, nothing outside of the trim changes", i, map.duration());
    }
    const double starts = TimeMap::curve(2, 10, SpeedCurve::preset(SpeedPreset::SlowStart, 60, 2, 10).keys()).duration(), ends = TimeMap::curve(2, 10, SpeedCurve::preset(SpeedPreset::SlowEnd, 60, 2, 10).keys()).duration();
    CHECK(std::abs(starts - ends) < 0.01, "slow start and slow end mirror each other: %.3f s, %.3f s", starts, ends);
    SpeedCurve slow(10);
    std::vector<double> centres;
    for (const double at : { 5.0, 5.0, 0.0, 10.0 })
        if (const auto part = slow.addSlowPart(0, 10, at, 0.25)) centres.push_back((slow.start(*part) + slow.end(*part)) / 2);
    CHECK(centres.size() == 4 && std::abs(centres[0] - 5) < 1e-6 && std::abs(centres[1] - 5) < 2.2 && centres[2] < 1.1 && centres[3] > 8.9, "slow parts go to the wanted place, or beside one already there");
    for (const double at : centres) CHECK(slow.parts()[slow.partAt(at)].speed == 0.25 && TimeMap::speedFromKeys(slow.keys(), at) == 0.25, "part at %.2f s is still slow", at);
    int more = 0;
    while (more < 100 && slow.addSlowPart(0, 10, 5, 0.25)) ++more;
    CHECK(more < 100 && std::is_sorted(slow.marks().begin(), slow.marks().end()), "adding stops when no room is left (%d more fitted)", more);

}

static void testAutoSettings() {
    const auto pick = [](int w, int h, double rate, int bits, const TimeMap& map) {
        MediaInfo info;
        info.width = w; info.height = h; info.frameRate = rate; info.bitDepth = bits;
        ExportSettings job;
        job.map = map;
        job.audio = AudioMode::Mute;
        job.width = 100;
        job.interpolation.mode = InterpolationMode::Repeat;
        job.interpolation.gpuFlow = true;
        applyAutoSettings(info, job);
        return job;
    };
    const auto slow = TimeMap::constant(0, 4, 0.25), normal = TimeMap::constant(0, 4, 1);
    const auto small = pick(1382, 576, 30, 8, slow), hd = pick(1920, 1080, 29.97, 8, slow), tall = pick(720, 1280, 30, 8, slow), uhd = pick(3840, 2160, 24, 10, slow);
    CHECK(small.fps.num == 60 && small.fps.den == 1 && small.interpolation.mode == InterpolationMode::OpticalFlow && !small.interpolation.gpuFlow && small.width == 0, "slow motion: optical flow, 60 fps, source size");
    CHECK(small.interpolation.quality == Quality::High && tall.interpolation.quality == Quality::High && hd.interpolation.quality == Quality::Balanced && uhd.interpolation.quality == Quality::Balanced, "finest analysis up to 720p, balanced above");
    CHECK(small.encoder.codec == VideoCodec::H264 && uhd.encoder.codec == VideoCodec::Hevc, "10-bit video becomes HEVC, other video H.264");
    CHECK(small.audio == AudioMode::Mute, "the choice of sound is left alone");
    const auto same = pick(1920, 1080, 29.97, 8, normal), pal = pick(1920, 1080, 25, 8, normal);
    CHECK(same.fps.num == 30000 && same.fps.den == 1001 && pal.fps.num == 25 && pal.fps.den == 1, "nothing slowed down: the frame rate of the source");
    MediaInfo info;
    info.frameRate = 30;
    const auto ramp = TimeMap::curve(0, 4, { { 1, 1 }, { 2, 0.05 }, { 3, 1 } });
    CHECK(std::abs(sourceFramesPerSecond(info, slow) - 7.5) < 1e-9 && std::abs(sourceFramesPerSecond(info, ramp) - 1.5) < 0.1, "real frames per second at 0.25x: %.1f, at the slowest point of a ramp: %.1f", sourceFramesPerSecond(info, slow), sourceFramesPerSecond(info, ramp));
}

static void testInterpolation() {
    FramePool pool;
    const Scene scene(960, 540, 3);
    const double dt = 1.0 / 30;
    std::map<std::string, double> score;
    for (const auto& [name, mode] : kModes)
        for (const auto q : { Quality::Fast, Quality::Balanced, Quality::High }) {
            if (q != Quality::Balanced && (mode == InterpolationMode::Blend || mode == InterpolationMode::Repeat)) continue;
            InterpolationSettings s;
            s.mode = mode;
            s.quality = q;
            double y = 0, u = 0;
            int n = 0;
            double analyse = 0, synth = 0;
            for (double start : { 0.3, 1.1, 1.7 }) {
                const FramePtr a = scene.render(start, pool), b = scene.render(start + dt, pool);
                int64 t0 = cv::getTickCount();
                const auto m = analysePair(*a, *b, s);
                analyse += double(cv::getTickCount() - t0) / cv::getTickFrequency();
                CHECK(!m.sceneCut, "%s: no false cut (score %.2f)", name, m.cutScore);
                for (double t : { 0.25, 0.5, 0.75 }) {
                    t0 = cv::getTickCount();
                    const auto out = interpolate(a, b, m, t, s, pool);
                    synth += double(cv::getTickCount() - t0) / cv::getTickFrequency();
                    const auto truth = scene.render(start + dt * t, pool);
                    y += psnr(out->plane[0], truth->plane[0]);
                    u += psnr(out->plane[1], truth->plane[1]);
                    ++n;
                }
            }
            score[std::string(name) + std::to_string(int(q))] = y / n;
            std::printf("       %-7s q%d  luma %.2f dB  chroma %.2f dB  analysis %.0f ms  synthesis %.0f ms\n", name, int(q), y / n, u / n, analyse / 3 * 1000, synth / n * 1000);
        }
    CHECK(score["flow1"] > score["blend1"] + 6, "optical flow beats blending by %.1f dB", score["flow1"] - score["blend1"]);
    CHECK(score["block1"] > score["blend1"] + 5, "block matching beats blending by %.1f dB", score["block1"] - score["blend1"]);
    CHECK(score["blend1"] > score["repeat1"], "blending beats repetition by %.1f dB", score["blend1"] - score["repeat1"]);

    // Large motion and 10-bit processing.
    const Scene fast(960, 540, 11, 600, 1500, false);
    InterpolationSettings s, blend;
    blend.mode = InterpolationMode::Blend;
    for (int bits : { 8, 10 }) {
        const FramePtr a = fast.render(0.1, pool, bits), b = fast.render(0.1 + dt, pool, bits), truth = fast.render(0.1 + dt / 2, pool, bits);
        const double peak = bits > 8 ? 1020 : 255;
        const auto m = analysePair(*a, *b, s);
        const double f = psnr(interpolate(a, b, m, 0.5, s, pool)->plane[0], truth->plane[0], peak);
        const double c = psnr(interpolate(a, b, m, 0.5, blend, pool)->plane[0], truth->plane[0], peak);
        CHECK(!m.sceneCut && f > c + 4, "fast motion (50 px/frame), %d-bit: flow %.1f dB, blend %.1f dB", bits, f, c);
    }
}

static void testArtifacts() {
    // The caption must stay put while the picture moves underneath, and exact frames pass through.
    FramePool pool;
    const Scene scene(960, 540, 21, 300, 500);
    const FramePtr a = scene.render(0.2, pool), b = scene.render(0.2 + 1.0 / 30, pool), truth = scene.render(0.2 + 0.5 / 30, pool);
    const cv::Rect caption(40, 540 - 80, 420, 50);
    InterpolationSettings off, on;
    off.artifactReduction = 0;
    on.artifactReduction = 60;
    off.quality = on.quality = Quality::Fast;   // coarse motion is what drags captions along
    const auto m = analysePair(*a, *b, on);
    const double without = psnr(interpolate(a, b, m, 0.5, off, pool)->plane[0](caption), truth->plane[0](caption));
    const double with = psnr(interpolate(a, b, m, 0.5, on, pool)->plane[0](caption), truth->plane[0](caption));
    CHECK(with > without + 3, "caption: %.1f dB with artifact reduction, %.1f dB without", with, without);
    CHECK(interpolate(a, b, m, 0.0, on, pool) == a && interpolate(a, b, m, 1.0, on, pool) == b, "source frames pass through unchanged");
    // A flickering light crossing a flat background, while a flare lights up elsewhere. The background is
    // identical before and after the object passes, which must not punch holes into it.
    const auto flat = [&](double cx, double flare, double light) {
        auto f = pool.acquire(960, 540, { 8, 1, 1 });
        cv::Mat img(540, 960, CV_32F, cv::Scalar(30));
        cv::ellipse(img, cv::Point(int(cx), 200), { 16, 10 }, 20, 0, 360, cv::Scalar(light), -1, cv::LINE_AA);
        for (int y = 0; y < 540 && flare > 0; ++y)
            for (int x = 500; x < 960; ++x) img.at<float>(y, x) += float(flare * std::exp(-(std::pow(x - 740., 2) + std::pow(y - 380., 2)) / 9000));
        img.convertTo(f->plane[0], CV_8U);
        f->plane[1].setTo(128);
        f->plane[2].setTo(128);
        return f;
    };
    for (const auto& [name, mode] : kModes) {
        if (mode == InterpolationMode::Blend || mode == InterpolationMode::Repeat) continue;
        for (const auto q : { Quality::Fast, Quality::Balanced }) {
            InterpolationSettings s = on;
            s.mode = mode;
            s.quality = q;
            s.artifactReduction = 100;
            s.sceneDetection = false;
            const FramePtr p0 = flat(200, 0, 230), p1 = flat(236, 200, 212);
            const auto out = interpolate(p0, p1, analysePair(*p0, *p1, s), 0.5, s, pool);
            double darkest = 0;
            cv::minMaxLoc(out->plane[0](cv::Rect(212, 196, 12, 8)), &darkest);
            const cv::Rect around(160, 150, 116, 100), glow(560, 240, 380, 280);
            const double body = psnr(out->plane[0](around), flat(218, 0, 221)->plane[0](around));
            cv::Mat half;
            cv::addWeighted(p0->plane[0], 0.5, p1->plane[0], 0.5, 0, half);
            const double flare = psnr(out->plane[0](glow), half(glow));
            CHECK(darkest > 200 && body > 24, "%s q%d: moving object has no holes (darkest %.0f, %.1f dB)", name, int(q), darkest, body);
            CHECK(flare > 24, "%s q%d: a flare fades in without tearing (%.1f dB)", name, int(q), flare);
        }
    }
    const FramePtr same = scene.render(0.2, pool);
    const auto still = analysePair(*a, *same, on);
    CHECK(psnr(interpolate(a, same, still, 0.5, on, pool)->plane[0], a->plane[0]) > 55, "identical frames stay identical");
}

static void testSceneCuts() {
    FramePool pool;
    InterpolationSettings s;
    int missed = 0, total = 0;
    double lowest = 1, highest = 0;
    std::vector<Scene> scenes;
    for (int i = 0; i < 6; ++i) scenes.emplace_back(640, 360, 100 + i * 7, 100 + 60 * i, 200 + 100 * i);
    for (int i = 0; i < 6; ++i)
        for (int j = 0; j < 6; ++j) {
            const auto a = scenes[i].render(0.5, pool);
            const auto b = scenes[j].render(i == j ? 0.5 + 1.0 / 24 : 0.5, pool);
            const auto m = analysePair(*a, *b, s);
            if (i == j) { highest = std::max(highest, m.cutScore); continue; }
            ++total;
            missed += !m.sceneCut;
            lowest = std::min(lowest, m.cutScore);
        }
    CHECK(missed == 0, "found %d of %d cuts between similar-looking shots (lowest score %.2f)", total - missed, total, lowest);
    CHECK(highest < sceneCutThreshold(50), "motion within a shot is not a cut (highest score %.2f, threshold %.2f)", highest, sceneCutThreshold(50));
    // A brightness step is not a new shot.
    auto a = scenes[0].render(0.5, pool), b = scenes[0].render(0.54, pool);
    b->plane[0].convertTo(b->plane[0], -1, 1.1, 8);
    CHECK(!analysePair(*a, *b, s).sceneCut, "exposure change is not a cut (score %.2f)", analysePair(*a, *b, s).cutScore);
}

/// Onsets of flashes and beeps in a rendered file, in output seconds.
static void findEvents(const QString& path, double duration, std::vector<double>& flashes, std::vector<double>& beeps) {
    VideoReaderOptions o;
    o.hardware = false;
    VideoReader v(path, o);
    bool lit = false;
    while (const auto f = v.next()) {
        const bool now = cv::mean(f->plane[0](cv::Rect(f->width / 16, f->height / 16, f->width / 16, f->height / 16)))[0] > (f->layout.bits > 8 ? 500 : 125);
        if (now && !lit) flashes.push_back(f->pts);
        lit = now;
    }
    AudioSource a(path);
    const int total = int(duration * AudioSource::kRate);
    std::vector<float> s(size_t(total) * a.channels());
    a.read(0, total, s.data());
    int quiet = 1 << 30;
    for (int i = 0; i < total; ++i) {
        if (std::abs(s[size_t(i) * a.channels()]) > 0.12f) {
            if (quiet > 4800) beeps.push_back(double(i) / AudioSource::kRate);
            quiet = 0;
        } else ++quiet;
    }
}

static void testExport() {
    QTemporaryDir dir;
    const QString src = dir.filePath(QString::fromUtf8("quelle \xC3\xA4\xE6\x97\xA5.mp4"));   // non-ASCII path
    writeSyncClip(src, 640, 360, 4, { 30, 1 });
    const auto info = probeMedia(src);
    CHECK(info.width == 640 && std::abs(info.frameRate - 30) < 0.01 && std::abs(info.duration - 4) < 0.05 && info.hasAudio, "source clip reads back: %dx%d %.2f fps %.2f s", info.width, info.height, info.frameRate, info.duration);

    struct Case { const char* name; TimeMap map; AVRational fps; AudioMode audio; InterpolationMode mode; const char* ext; };
    const Case cases[] = {
        { "0.5x to 60 fps", TimeMap::constant(0, 4, 0.5), { 60, 1 }, AudioMode::PreservePitch, InterpolationMode::OpticalFlow, "mp4" },
        { "0.25x to 24 fps, trimmed", TimeMap::constant(0.5, 3.5, 0.25), { 24, 1 }, AudioMode::NaturalPitch, InterpolationMode::Blend, "mkv" },
        { "1.0x to 59.94 fps", TimeMap::constant(0, 4, 1), { 60000, 1001 }, AudioMode::PreservePitch, InterpolationMode::MotionCompensated, "mov" },
        { "0.5x to 240 fps", TimeMap::constant(0, 2, 0.5), { 240, 1 }, AudioMode::PreservePitch, InterpolationMode::Repeat, "mp4" },
        { "0.05x to 30 fps", TimeMap::constant(0.9, 1.4, 0.05), { 30, 1 }, AudioMode::PreservePitch, InterpolationMode::OpticalFlow, "mp4" },
        { "ramp 1.0-0.2-1.0 to 120 fps", TimeMap::curve(0, 4, { { 0.5, 1 }, { 1.5, 0.2 }, { 2.5, 0.2 }, { 3.5, 1 } }), { 120, 1 }, AudioMode::PreservePitch, InterpolationMode::Blend, "mp4" },
        { "bullet preset to 60 fps", TimeMap::curve(0, 4, SpeedCurve::preset(SpeedPreset::Bullet, 4, 0, 4).keys()), { 60, 1 }, AudioMode::PreservePitch, InterpolationMode::OpticalFlow, "mp4" },
        { "instant change at keyframes", TimeMap::curve(0, 4, { { 0, 1 }, { 1.5, 1 }, { 1.5, 0.2 }, { 2.5, 0.2 }, { 2.5, 1 } }), { 60, 1 }, AudioMode::PreservePitch, InterpolationMode::OpticalFlow, "mp4" },
    };
    int index = 0;
    for (const auto& c : cases) {
        ExportSettings s;
        s.input = src;
        s.output = dir.filePath(QString("out%1.%2").arg(index++).arg(c.ext));
        s.map = c.map;
        s.fps = c.fps;
        s.audio = c.audio;
        s.interpolation.mode = c.mode;
        s.interpolation.sceneDetection = false;
        s.encoder.choice = EncoderChoice::Software;
        s.encoder.speed = EncodeSpeed::Fast;
        ExportResult r;
        const std::atomic<bool> no = false;
        runExport(s, no, {}, r);
        CHECK(r.warning.isEmpty() && std::abs(r.duration - c.map.duration()) <= 1.5 / av_q2d(c.fps), "%s: %.3f s video, %.3f s audio, expected %.3f s %s", c.name, r.duration, r.audioDuration, c.map.duration(), qPrintable(r.warning));

        std::vector<double> flashes, beeps;
        findEvents(s.output, r.duration, flashes, beeps);
        double worstVideo = 0, worstAudio = 0;
        size_t matched = 0;
        // Blending lights the flash halfway between two source frames, up to one source frame early.
        for (int second = int(std::ceil(c.map.inPoint() + 0.04)); second < c.map.outPoint(); ++second) {
            const double expected = c.map.outputAt(second), slack = 1.0 / 30 / c.map.speedAt(second) + 1 / av_q2d(c.fps);
            for (double f : flashes) if (std::abs(f - expected) < 0.3 + slack) { worstVideo = std::max(worstVideo, std::abs(f - expected) - slack); ++matched; break; }
            for (double b : beeps) if (std::abs(b - expected) < 0.5) { worstAudio = std::max(worstAudio, std::abs(b - expected)); ++matched; break; }
        }
        const size_t events = size_t(std::max(0, int(std::ceil(c.map.outPoint())) - int(std::ceil(c.map.inPoint() + 0.04))));
        CHECK(matched == events * 2, "%s: found all %zu flashes and beeps", c.name, events);
        // Slowing stretches the 20 ms half-grain too, so judge sound in source time, where one frame lasts 33 ms.
        double slowest = 1;
        for (int second = 1; second < 4; ++second) if (second > c.map.inPoint() && second < c.map.outPoint()) slowest = std::min(slowest, c.map.speedAt(second));
        CHECK(worstVideo <= 0.002 && worstAudio < std::max(0.03, 0.022 / slowest), "%s: video on its frame, audio onset off by %.0f ms (%.0f ms of source)", c.name, worstAudio * 1000, worstAudio * slowest * 1000);
    }

    // Cancelling leaves nothing behind.
    ExportSettings s;
    s.input = src;
    s.output = dir.filePath("cancelled.mp4");
    s.map = TimeMap::constant(0, 4, 0.1);
    s.encoder.choice = EncoderChoice::Software;
    std::atomic<bool> stop = false;
    ExportResult r;
    const bool finished = runExport(s, stop, [&](const ExportProgress& p) { if (p.framesDone > 20) stop = true; }, r);
    CHECK(!finished && QDir(dir.path()).entryList({ "*cancelled*" }).isEmpty(), "cancelled export removes its temporary file");
}

/// Film with 24 pictures per second in a 30 fps file: every fifth frame is a repeat.
static void testEvenMotion() {
    QTemporaryDir dir;
    const QString src = dir.filePath("pulldown.mp4");
    const int kCut = 63;            // 30 fps frame that starts the second shot
    const Scene one(640, 360, 5, 90, 200), two(640, 360, 99, 120, 160);
    {
        FramePool pool;
        EncoderSettings es;
        es.choice = EncoderChoice::Software;
        es.speed = EncodeSpeed::Fast;
        EncoderInput in;
        in.width = 640; in.height = 360; in.fps = { 30, 1 };
        in.color.space = AVCOL_SPC_BT709;
        Encoder enc(src, es, in);
        for (int i = 0; i < 120; ++i) enc.writeVideo((i < kCut ? one : two).render((i * 4 / 5) / 24.0, pool));
        enc.finish();
    }
    // Timestamps: without repeats, evenly spaced, at most one frame away from the original.
    VideoReaderOptions o;
    VideoReader reader(src, o);
    const auto collect = [&](double from) {
        FrameFeed feed(reader, {});
        feed.seek(from);
        std::vector<std::pair<double, int>> out;
        while (const auto f = feed.next()) out.push_back({ f->pts, f->shotStart });
        return out;
    };
    const auto all = collect(0);
    CHECK(all.size() == 96, "24 fps in 30 fps: %zu of 120 frames kept, 96 are unique", all.size());
    double shortest = 1, longest = 0, drift = 0, gap = 1;
    int cuts = 0;
    for (size_t i = 1; i < all.size(); ++i) {
        const double step = all[i].first - all[i - 1].first;
        if (all[i].second == 1) {
            ++cuts;
            gap = step;
            CHECK(std::abs(all[i].first - kCut / 30.0) < 0.002, "the cut stays where it was (%.4f s)", all[i].first);
            continue;
        }
        drift = std::max(drift, std::abs(all[i].first - std::ceil(i * 1.25) / 30));
        shortest = std::min(shortest, step);
        longest = std::max(longest, step);
    }
    CHECK(cuts == 1 && gap < 0.001, "no frozen gap at the cut (%.4f s)", gap);
    CHECK(shortest > 0.75 / 24 && longest < 1.35 / 24, "steps between %.1f and %.1f ms, ideal 41.7 ms", shortest * 1000, longest * 1000);
    CHECK(drift < 1.6 / 30, "at most %.1f ms away from the original time", drift * 1000);
    double worst = 0;
    for (double from : { 0.7, 1.5, 3.1 }) {
        const auto part = collect(from);
        const size_t skipped = all.size() - part.size();
        for (size_t i = 0; i < part.size(); ++i) worst = std::max(worst, std::abs(part[i].first - all[skipped + i].first));
        CHECK(part[0].first <= from + 1e-6 && part[1].first > from, "seeking to %.1f s lands on the frame shown there", from);
    }
    CHECK(worst < 0.004, "times after a seek agree within %.2f ms", worst * 1000);

    // Rendered result: the picture has to keep moving in every single frame.
    for (const auto mode : { InterpolationMode::OpticalFlow, InterpolationMode::MotionCompensated }) {
        RenderRequest q;
        q.path = src;
        q.map = TimeMap::constant(0.5, 3.5, 0.2);
        q.fps = { 60, 1 };
        q.interpolation.mode = mode;
        RenderPipeline pipeline(q);
        RenderedFrame f;
        FramePtr previous;
        std::vector<double> moved;
        while (pipeline.next(f)) {
            if (previous) moved.push_back(cv::norm(f.frame->plane[0], previous->plane[0], cv::NORM_L1) / f.frame->plane[0].total());
            previous = f.frame;
        }
        auto sorted = moved;
        std::sort(sorted.begin(), sorted.end());
        const double median = sorted[sorted.size() / 2];
        const auto stopped = std::count_if(moved.begin(), moved.end(), [&](double m) { return m < 0.3 * median; });
        CHECK(stopped == 0, "%s at 0.2x: %lld of %zu output frames stand still", mode == InterpolationMode::OpticalFlow ? "flow" : "block", (long long)stopped, moved.size());
    }

    // Footage without repeats is not touched, and neither is a real pause.
    const QString plain = dir.filePath("plain.mp4");
    {
        FramePool pool;
        EncoderSettings es;
        es.choice = EncoderChoice::Software;
        es.speed = EncodeSpeed::Fast;
        EncoderInput in;
        in.width = 640; in.height = 360; in.fps = { 30, 1 };
        in.color.space = AVCOL_SPC_BT709;
        Encoder enc(plain, es, in);
        for (int i = 0; i < 90; ++i) enc.writeVideo(one.render((i < 40 ? i : i < 60 ? 40 : i - 20) / 30.0, pool));
        enc.finish();
    }
    VideoReader second(plain, o);
    FrameFeed feed(second, {});
    feed.seek(0);
    int n = 0;
    double off = 0;
    while (const auto f = feed.next()) off = std::max(off, std::abs(f->pts - n++ / 30.0));
    CHECK(n == 90 && off < 1e-3, "clip with a real pause keeps all %d of 90 frames and times", n);
}

static void testFormats() {
    QTemporaryDir dir;
    struct Case { const char* name; VideoCodec codec; const char* ext; int bits; int w, h; AVRational fps; };
    const Case cases[] = {
        { "H.264 MP4 1280x720 25", VideoCodec::H264, "mp4", 8, 1280, 720, { 25, 1 } },
        { "HEVC 10-bit MKV 1920x1080 23.976", VideoCodec::Hevc, "mkv", 10, 1920, 1080, { 24000, 1001 } },
        { "ProRes MOV 640x480 50", VideoCodec::ProRes, "mov", 10, 640, 480, { 50, 1 } },
        { "H.264 portrait 360x640 60", VideoCodec::H264, "mkv", 8, 360, 640, { 60, 1 } },
    };
    for (const auto& c : cases) {
        const QString src = dir.filePath(QString("src.") + c.ext), out = dir.filePath(QString("out.") + c.ext);
        writeSyncClip(src, c.w, c.h, 1, c.fps, c.codec, c.bits);
        ExportSettings s;
        s.input = src;
        s.output = out;
        s.map = TimeMap::constant(0, 1, 0.5);
        s.fps = { 60, 1 };
        s.encoder.codec = c.codec;
        s.encoder.speed = EncodeSpeed::Fast;
        ExportResult r;
        const std::atomic<bool> no = false;
        runExport(s, no, {}, r);
        const auto info = probeMedia(out);
        CHECK(r.warning.isEmpty() && info.bitDepth == c.bits, "%s: %dx%d %.2f fps %.2f s %d-bit via %s, GPU decode %d %s", c.name, r.width, r.height, r.frameRate, r.duration, info.bitDepth, r.encoder.c_str(), r.hardwareDecoder, qPrintable(r.warning));
        QFile::remove(src);
        QFile::remove(out);
    }
    // A cut inside a file is detected and not smeared.
    const QString src = dir.filePath("cut.mp4"), out = dir.filePath("cut-out.mp4");
    writeSyncClip(src, 640, 360, 1.5, { 30, 1 }, VideoCodec::H264, 8, 20);
    ExportSettings s;
    s.input = src;
    s.output = out;
    s.map = TimeMap::constant(0, 1.5, 0.5);
    s.encoder.choice = EncoderChoice::Software;
    ExportResult r;
    const std::atomic<bool> no = false;
    runExport(s, no, {}, r);
    CHECK(r.sceneCuts == 1, "one cut in the file, %lld detected", (long long)r.sceneCuts);
}

static void testReader() {
    QTemporaryDir dir;
    const QString src = dir.filePath("seek.mp4");
    writeSyncClip(src, 640, 360, 6, { 30, 1 });
    for (bool hardware : { false, true }) {
        VideoReaderOptions o;
        o.hardware = hardware;
        VideoReader reader(src, o);
        std::vector<FramePtr> reference;
        while (auto f = reader.next()) reference.push_back(f);
        CHECK(reference.size() == 180, "%s decoder: %zu frames", hardware ? "GPU" : "CPU", reference.size());
        bool exact = true;
        for (int n : { 90, 3, 179, 0, 61, 62, 150 }) {
            reader.seek(n / 30.0 + 0.01);
            const auto f = reader.next();
            exact &= f && std::abs(f->pts - n / 30.0) < 1e-3 && cv::norm(f->plane[0], reference[n]->plane[0], cv::NORM_INF) == 0;
        }
        CHECK(exact, "%s decoder: seeking is frame-exact", hardware ? "GPU" : "CPU");
    }
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    cv::setNumThreads(1);
    av_log_set_level(AV_LOG_ERROR);
    const std::map<std::string, std::function<void()>> tests{
        { "timemap", testTimeMap }, { "speedcurve", testSpeedCurve }, { "autosettings", testAutoSettings }, { "interpolation", testInterpolation }, { "artifacts", testArtifacts },
        { "scenecuts", testSceneCuts }, { "evenmotion", testEvenMotion }, { "reader", testReader }, { "export", testExport }, { "formats", testFormats } };
    for (const auto& [name, run] : tests) {
        if (argc > 1 && name != argv[1]) continue;
        std::printf("[%s]\n", name.c_str());
        try { run(); }
        catch (const std::exception& e) { CHECK(false, "exception: %s", e.what()); }
    }
    std::printf(g_failures ? "\n%d check(s) failed\n" : "\nAll checks passed\n", g_failures);
    return g_failures != 0;
}
