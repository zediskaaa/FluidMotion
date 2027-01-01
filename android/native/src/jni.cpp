// Everything the Kotlin side calls. See Engine.kt for what the numbers mean.
#include "AutoSettings.h"
#include "ExportJob.h"
#include "MediaProbe.h"
#include "PreviewPlayer.h"
#include "SpeedCurve.h"

extern "C" {
#include <libavcodec/jni.h>
}

#include <android/bitmap.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <cmath>

using namespace fm;

namespace {

void throwJava(JNIEnv* env, const char* message) {
    if (!env->ExceptionCheck()) env->ThrowNew(env->FindClass("java/lang/RuntimeException"), message);
}

/// Runs `f` and turns what it throws into an exception in Kotlin.
template <class F> auto guarded(JNIEnv* env, F f) -> decltype(f()) {
    try { return f(); }
    catch (const std::bad_alloc&) { throwJava(env, "There is not enough memory for this video."); }
    catch (const std::exception& e) { throwJava(env, e.what()); }
    if constexpr (!std::is_void_v<decltype(f())>) return {};
}

std::string toString(JNIEnv* env, jstring text) {
    if (!text) return {};
    const char* chars = env->GetStringUTFChars(text, nullptr);
    std::string s = chars ? chars : "";
    if (chars) env->ReleaseStringUTFChars(text, chars);
    return s;
}

std::vector<double> toVector(JNIEnv* env, jdoubleArray array) {
    std::vector<double> v(size_t(env->GetArrayLength(array)));
    env->GetDoubleArrayRegion(array, 0, jsize(v.size()), v.data());
    return v;
}

jdoubleArray toArray(JNIEnv* env, const std::vector<double>& v) {
    jdoubleArray a = env->NewDoubleArray(jsize(v.size()));
    if (a) env->SetDoubleArrayRegion(a, 0, jsize(v.size()), v.data());
    return a;
}

// ---------------------------------------------------------------- speed curves as numbers: duration, keyframes, parts

SpeedCurve toCurve(const double* d, size_t n) {
    if (n < 2) return SpeedCurve(0);
    const int marks = int(d[1]);
    if (marks < 0 || n < size_t(2 + marks + 3 * (marks + 1))) throw Error("Damaged speed curve.");
    std::vector<SpeedPart> parts;
    for (int i = 0; i <= marks; ++i) {
        const double* p = d + 2 + marks + 3 * i;
        parts.push_back({ p[0], p[1], p[2] });
    }
    return SpeedCurve(d[0], std::vector<double>(d + 2, d + 2 + marks), std::move(parts));
}

std::vector<double> fromCurve(const SpeedCurve& c) {
    std::vector<double> d{ c.duration(), double(c.marks().size()) };
    d.insert(d.end(), c.marks().begin(), c.marks().end());
    for (const auto& p : c.parts()) d.insert(d.end(), { p.speed, p.rampIn, p.rampOut });
    return d;
}

// ---------------------------------------------------------------- jobs as numbers

enum JobField {
    kAuto, kIn, kOut, kCurved, kSpeed, kMode, kQuality, kArtifacts, kScene, kSensitivity, kFps, kShortSide, kCodec, kEncoder,
    kEncodeSpeed, kEncodeQuality, kAudio, kWidth, kHeight, kFrameRate, kBitDepth, kCurve
};

AVRational toRate(double v) {
    if (v <= 0) return { 60, 1 };
    for (const int base : { 24, 30, 48, 60, 120, 240 })
        if (std::abs(v - base * 1000.0 / 1001) < 0.006) return { base * 1000, 1001 };
    return av_d2q(std::clamp(v, 1.0, 480.0), 1000);
}

/// The same decisions as MainWindow::settingsFor on the desktop.
ExportSettings toJob(JNIEnv* env, jdoubleArray array) {
    const auto d = toVector(env, array);
    if (d.size() < size_t(kCurve)) throw Error("Incomplete settings.");
    ExportSettings job;
    job.map = d[kCurved] != 0 ? TimeMap::curve(d[kIn], d[kOut], toCurve(d.data() + kCurve, d.size() - kCurve).keys())
                              : TimeMap::constant(d[kIn], d[kOut], d[kSpeed]);
    job.audio = AudioMode(int(d[kAudio]));
    MediaInfo info;
    info.width = int(d[kWidth]);
    info.height = int(d[kHeight]);
    info.frameRate = d[kFrameRate];
    info.bitDepth = int(d[kBitDepth]);
    if (d[kAuto] != 0) {
        applyAutoSettings(info, job);
    } else {
        job.fps = toRate(d[kFps]);
        const int size = int(d[kShortSide]), shortSide = std::min(info.width, info.height);
        if (size > 0 && size < shortSide) {
            job.width = int(std::lround(double(info.width) * size / shortSide / 2)) * 2;
            job.height = int(std::lround(double(info.height) * size / shortSide / 2)) * 2;
        }
        job.interpolation.mode = InterpolationMode(int(d[kMode]));
        job.interpolation.quality = Quality(int(d[kQuality]));
        job.interpolation.artifactReduction = int(d[kArtifacts]);
        job.interpolation.sceneDetection = d[kScene] != 0;
        job.interpolation.sceneSensitivity = int(d[kSensitivity]);
        job.encoder.codec = VideoCodec(int(d[kCodec]));
        job.encoder.choice = EncoderChoice(int(d[kEncoder]));
        job.encoder.speed = EncodeSpeed(int(d[kEncodeSpeed]));
        job.encoder.quality = int(d[kEncodeQuality]);
    }
    job.hardwareDecoding = false;       // decoding is the small part, and the same on every phone this way
    return job;
}

PreviewPlayer* player(jlong handle) { return reinterpret_cast<PreviewPlayer*>(handle); }

struct Thumbnails {
    VideoReader reader;
    FramePtr last;
    bool exact;
};

VideoReaderOptions thumbnailReader(int w, int h, bool exact) {
    VideoReaderOptions o;
    o.width = w;
    o.height = h;
    o.hardware = false;
    o.forceEightBit420 = true;
    o.keyframesOnly = !exact;
    o.threads = 2;
    return o;
}

} // namespace

#define FM(name) JNIEXPORT JNICALL Java_ph_fluidmotion_app_Engine_##name

extern "C" {

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    av_jni_set_java_vm(vm, nullptr);
    av_log_set_level(AV_LOG_ERROR);
    av_log_set_callback([](void* context, int level, const char* format, va_list args) {
        if (level > av_log_get_level()) return;
        char line[512];
        int prefix = 1;
        av_log_format_line2(context, level, format, args, line, sizeof line, &prefix);
        __android_log_write(ANDROID_LOG_WARN, "FluidMotion", line);
    });
    cv::setNumThreads(1);       // the engine spreads the work itself
    return JNI_VERSION_1_6;
}

void FM(init)(JNIEnv* env, jobject, jobject context) { av_jni_set_android_app_ctx(env->NewGlobalRef(context), nullptr); }

/// width, height, frame rate, duration, bit depth, has audio, interlaced, rotation; the codec goes into names[0].
jdoubleArray FM(probe)(JNIEnv* env, jobject, jstring path, jobjectArray names) {
    return guarded(env, [&] {
        const MediaInfo i = probeMedia(toString(env, path));
        env->SetObjectArrayElement(names, 0, env->NewStringUTF(i.videoCodec.c_str()));
        return toArray(env, { double(i.width), double(i.height), i.frameRate, i.duration, double(i.bitDepth), double(i.hasAudio), double(i.interlaced), double(i.rotation) });
    });
}

// ---------------------------------------------------------------- curves

jdoubleArray FM(editCurve)(JNIEnv* env, jobject, jdoubleArray curve, jint edit, jdouble a, jdouble b, jdouble c, jdouble d) {
    return guarded(env, [&]() -> jdoubleArray {
        const auto v = toVector(env, curve);
        SpeedCurve s = toCurve(v.data(), v.size());
        const int i = int(a), count = int(s.parts().size());
        const auto check = [&](int limit) { if (i < 0 || i >= limit) throw Error("There is no such keyframe."); };
        switch (edit) {
        case 0: s.addMark(a); break;
        case 1: check(count - 1); s.removeMark(i); break;
        case 2: check(count - 1); s.moveMark(i, b); break;
        case 3: check(count); s.moveBy(i, b); break;
        case 4: check(count); s.setSpeed(i, b); break;
        case 5: check(count); s.setRamps(i, b, c); break;
        case 6: check(count); s.clearPart(i); break;
        case 7: s = SpeedCurve::preset(SpeedPreset(i), s.duration(), b, c); break;
        case 8: if (!s.addSlowPart(a, b, c, d)) return nullptr; break;
        case 9: s = s.scaled(a); break;
        default: break;
        }
        return toArray(env, fromCurve(s));
    });
}

/// The speed at evenly spaced times.
jdoubleArray FM(sampleCurve)(JNIEnv* env, jobject, jdoubleArray curve, jdouble from, jdouble to, jint count) {
    return guarded(env, [&] {
        const auto v = toVector(env, curve);
        const auto keys = toCurve(v.data(), v.size()).keys();
        std::vector<double> out(size_t(std::max(count, 2)));
        for (size_t i = 0; i < out.size(); ++i) out[i] = TimeMap::speedFromKeys(keys, from + (to - from) * double(i) / double(out.size() - 1));
        return toArray(env, out);
    });
}

/// For every part the ramps that are really used.
jdoubleArray FM(curveRamps)(JNIEnv* env, jobject, jdoubleArray curve) {
    return guarded(env, [&] {
        const auto v = toVector(env, curve);
        const SpeedCurve s = toCurve(v.data(), v.size());
        std::vector<double> out;
        for (int i = 0; i < int(s.parts().size()); ++i) { const auto [in, o] = s.ramps(i); out.push_back(in); out.push_back(o); }
        return toArray(env, out);
    });
}

/// The keyframe at a time, or -1, and the part meant there.
jintArray FM(locate)(JNIEnv* env, jobject, jdoubleArray curve, jdouble time) {
    return guarded(env, [&] {
        const auto v = toVector(env, curve);
        const SpeedCurve s = toCurve(v.data(), v.size());
        const jint out[2] = { s.markAt(time).value_or(-1), s.partAt(time) };
        jintArray a = env->NewIntArray(2);
        env->SetIntArrayRegion(a, 0, 2, out);
        return a;
    });
}

// ---------------------------------------------------------------- jobs

/// length, frames, frame rate, quality, codec, real frames per second where it is slowest
jdoubleArray FM(describe)(JNIEnv* env, jobject, jdoubleArray job) {
    return guarded(env, [&] {
        const ExportSettings s = toJob(env, job);
        const auto d = toVector(env, job);
        return toArray(env, { s.map.duration(), double(RenderPipeline::frameCount(s.map, s.fps)), av_q2d(s.fps), double(s.interpolation.quality),
                              double(s.encoder.codec), d[kFrameRate] * s.map.slowest() });
    });
}

jdouble FM(outputAt)(JNIEnv* env, jobject, jdoubleArray job, jdouble source) { return guarded(env, [&] { return toJob(env, job).map.outputAt(source); }); }
jdouble FM(sourceAt)(JNIEnv* env, jobject, jdoubleArray job, jdouble output) { return guarded(env, [&] { return toJob(env, job).map.sourceAt(output); }); }

/// Blocks. Returns nothing when `progress` asked to stop, by returning false.
jdoubleArray FM(export)(JNIEnv* env, jobject, jstring input, jstring output, jdoubleArray numbers, jobject progress, jobjectArray texts) {
    return guarded(env, [&]() -> jdoubleArray {
        ExportSettings job = toJob(env, numbers);
        job.input = toString(env, input);
        job.output = toString(env, output);
        const jmethodID report = env->GetMethodID(env->GetObjectClass(progress), "report", "(JJDD)Z");
        std::atomic<bool> cancelled = false;
        ExportResult r;
        const bool done = runExport(job, cancelled, [&](const ExportProgress& p) {     // called on this thread
            if (!env->CallBooleanMethod(progress, report, jlong(p.framesDone), jlong(p.framesTotal), p.framesPerSecond, p.secondsRemaining) || env->ExceptionCheck())
                cancelled = true;
        }, r);
        if (!done) return nullptr;
        env->SetObjectArrayElement(texts, 0, env->NewStringUTF(r.encoder.c_str()));
        env->SetObjectArrayElement(texts, 1, env->NewStringUTF(r.warning.c_str()));
        return toArray(env, { double(r.frames), r.seconds, r.duration, double(r.width), double(r.height), r.frameRate, r.audioDuration, double(r.sceneCuts) });
    });
}

// ---------------------------------------------------------------- preview

jlong FM(createPlayer)(JNIEnv*, jobject) { return reinterpret_cast<jlong>(new PreviewPlayer); }
void FM(destroyPlayer)(JNIEnv*, jobject, jlong p) { delete player(p); }
void FM(setSurface)(JNIEnv* env, jobject, jlong p, jobject surface) { player(p)->setWindow(surface ? ANativeWindow_fromSurface(env, surface) : nullptr); }

void FM(setSource)(JNIEnv* env, jobject, jlong p, jstring path) {
    guarded(env, [&] {
        const std::string file = toString(env, path);
        player(p)->setSource(file.empty() ? MediaInfo{} : probeMedia(file));
    });
}

void FM(setJob)(JNIEnv* env, jobject, jlong p, jdoubleArray job) { guarded(env, [&] { player(p)->setJob(toJob(env, job)); }); }
void FM(setMuted)(JNIEnv*, jobject, jlong p, jboolean muted) { player(p)->setMuted(muted); }
void FM(setCompare)(JNIEnv*, jobject, jlong p, jint mode, jfloat split) { player(p)->setCompare(PreviewPlayer::Compare(mode), split); }
void FM(showFrame)(JNIEnv*, jobject, jlong p, jdouble time) { player(p)->showFrame(time); }
void FM(play)(JNIEnv* env, jobject, jlong p, jdouble time) { guarded(env, [&] { player(p)->play(time); }); }
void FM(pause)(JNIEnv*, jobject, jlong p) { player(p)->pause(); }
jdouble FM(position)(JNIEnv*, jobject, jlong p) { return player(p)->position(); }
jboolean FM(takeEnded)(JNIEnv*, jobject, jlong p) { return player(p)->takeEnded(); }

jstring FM(takeError)(JNIEnv* env, jobject, jlong p) {
    const std::string e = player(p)->takeError();
    return e.empty() ? nullptr : env->NewStringUTF(e.c_str());
}

jdoubleArray FM(statistics)(JNIEnv* env, jobject, jlong p) {
    const auto s = player(p)->statistics();
    return toArray(env, { double(s.shown), double(s.skipped), double(s.waits), s.rate, double(s.width), double(s.height) });
}

// ---------------------------------------------------------------- thumbnails

jlong FM(openThumbnails)(JNIEnv* env, jobject, jstring path, jint width, jint height, jboolean exact) {
    return guarded(env, [&] { return reinterpret_cast<jlong>(new Thumbnails{ VideoReader(toString(env, path), thumbnailReader(width, height, exact)), nullptr, bool(exact) }); });
}

void FM(closeThumbnails)(JNIEnv*, jobject, jlong t) { delete reinterpret_cast<Thumbnails*>(t); }

jboolean FM(thumbnail)(JNIEnv* env, jobject, jlong handle, jdouble time, jobject bitmap) {
    return guarded(env, [&]() -> jboolean {
        auto& t = *reinterpret_cast<Thumbnails*>(handle);
        if (t.exact && t.last && time >= t.last->pts && time - t.last->pts < 3) {
            while (t.last->pts < time - 0.5 * t.reader.nominalFrameDuration()) {
                auto following = t.reader.next();
                if (!following) break;
                t.last = following;
            }
        } else {
            t.reader.seek(time);
            if (auto f = t.reader.next()) t.last = f;
        }
        if (!t.last) return false;
        AndroidBitmapInfo info{};
        void* pixels = nullptr;
        const Frame& f = *t.last;
        if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || int(info.width) != f.width || int(info.height) != f.height) return false;
        SwsPtr sws(sws_getContext(f.width, f.height, f.layout.avFormat(), f.width, f.height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr));
        if (!sws || AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return false;
        const uint8_t* data[4] = { f.plane[0].data, f.plane[1].data, f.plane[2].data, nullptr };
        const int stride[4] = { int(f.plane[0].step), int(f.plane[1].step), int(f.plane[2].step), 0 };
        uint8_t* out[4] = { static_cast<uint8_t*>(pixels), nullptr, nullptr, nullptr };
        const int outStride[4] = { int(info.stride), 0, 0, 0 };
        sws_scale(sws.get(), data, stride, 0, f.height, out, outStride);
        AndroidBitmap_unlockPixels(env, bitmap);
        return true;
    });
}

} // extern "C"
