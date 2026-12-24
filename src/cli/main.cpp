// Command-line front end to the same engine as the desktop app. Used for scripted verification.
#include "ExportJob.h"
#include "MediaProbe.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>

#include <cstdio>

using namespace fm;

static AVRational parseFps(const QString& text) {
    const auto p = text.split('/');
    if (p.size() == 2) return { p[0].toInt(), p[1].toInt() };
    return av_d2q(text.toDouble(), 100000);
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    cv::setNumThreads(1);
    av_log_set_level(AV_LOG_ERROR);
    QCommandLineParser args;
    args.setApplicationDescription("Renders slow motion with the FluidMotion engine.");
    args.addHelpOption();
    args.addPositionalArgument("input", "Source video");
    args.addPositionalArgument("output", "Target .mp4, .mkv or .mov");
    const QList<QCommandLineOption> options{
        { "speed", "0.05 to 1.0", "x", "0.25" }, { "fps", "Output rate, e.g. 60 or 60000/1001", "fps", "60" },
        { "mode", "flow, block, blend or repeat", "mode", "flow" }, { "quality", "fast, balanced or high", "q", "balanced" },
        { "ramp", "time:speed,time:speed,...", "keys" }, { "smooth", "Ease between ramp keys" },
        { "in", "Trim start in seconds", "s", "0" }, { "out", "Trim end in seconds", "s" },
        { "height", "Output height", "px" }, { "codec", "h264, hevc or prores", "codec", "h264" },
        { "encoder", "auto, software or hardware", "choice", "auto" }, { "encode-quality", "1 to 100", "n", "80" },
        { "audio", "pitch, natural or mute", "mode", "pitch" }, { "artifacts", "Artifact reduction 0 to 100", "n", "60" },
        { "no-scene", "Disable scene change detection" }, { "no-hw", "Decode on the CPU" }, { "gpu-flow", "OpenCL optical flow" },
        { "threads", "Worker threads", "n", "0" }, { "probe", "Print metadata and exit" }, { "encoders", "List hardware encoders and exit" },
    };
    args.addOptions(options);
    args.process(app);

    try {
        if (args.isSet("encoders")) {
            for (const auto c : { VideoCodec::H264, VideoCodec::Hevc })
                for (const auto& name : hardwareEncoders(c)) std::printf("%s\n", name.c_str());
            std::printf("OpenCL: %s\n", openClDeviceName().c_str());
            return 0;
        }
        const auto files = args.positionalArguments();
        if (files.isEmpty()) args.showHelp(2);
        const MediaInfo info = probeMedia(files[0]);
        if (args.isSet("probe")) {
            std::printf("%dx%d rot=%d %.3f fps %.3f s %s %s %d-bit audio=%s\n", info.width, info.height, info.rotation, info.frameRate,
                        info.duration, qPrintable(info.videoCodec), qPrintable(info.pixelFormat), info.bitDepth, qPrintable(info.audioCodec));
            return 0;
        }
        if (files.size() < 2) args.showHelp(2);

        ExportSettings s;
        s.input = files[0];
        s.output = files[1];
        s.fps = parseFps(args.value("fps"));
        const double in = args.value("in").toDouble();
        const double out = args.isSet("out") ? args.value("out").toDouble() : info.duration;
        if (args.isSet("ramp")) {
            std::vector<SpeedKey> keys;
            for (const auto& k : args.value("ramp").split(',')) keys.push_back({ k.section(':', 0, 0).toDouble(), k.section(':', 1, 1).toDouble(), args.isSet("smooth") ? kEaseSmooth : kEaseLinear });
            s.map = TimeMap::curve(in, out, keys);
        } else {
            s.map = TimeMap::constant(in, out, args.value("speed").toDouble());
        }
        const auto mode = args.value("mode"), quality = args.value("quality"), codec = args.value("codec"), choice = args.value("encoder"), audio = args.value("audio");
        s.interpolation.mode = mode == "block" ? InterpolationMode::MotionCompensated : mode == "blend" ? InterpolationMode::Blend
                             : mode == "repeat" ? InterpolationMode::Repeat : InterpolationMode::OpticalFlow;
        s.interpolation.quality = quality == "fast" ? Quality::Fast : quality == "high" ? Quality::High : Quality::Balanced;
        s.interpolation.artifactReduction = args.value("artifacts").toInt();
        s.interpolation.sceneDetection = !args.isSet("no-scene");
        s.interpolation.gpuFlow = args.isSet("gpu-flow");
        s.encoder.codec = codec == "hevc" ? VideoCodec::Hevc : codec == "prores" ? VideoCodec::ProRes : VideoCodec::H264;
        s.encoder.choice = choice == "software" ? EncoderChoice::Software : choice == "hardware" ? EncoderChoice::Hardware : EncoderChoice::Auto;
        s.encoder.quality = args.value("encode-quality").toInt();
        s.audio = audio == "mute" ? AudioMode::Mute : audio == "natural" ? AudioMode::NaturalPitch : AudioMode::PreservePitch;
        s.hardwareDecoding = !args.isSet("no-hw");
        s.threads = args.value("threads").toInt();
        if (args.isSet("height")) {
            s.height = args.value("height").toInt();
            s.width = int(std::lround(double(info.width) * s.height / info.height / 2)) * 2;
        }
        std::atomic<bool> cancelled = false;
        ExportResult r;
        runExport(s, cancelled, [](const ExportProgress& p) {
            std::fprintf(stderr, "\r%lld/%lld  %.1f fps  %.0f s left   ", p.framesDone, p.framesTotal, p.framesPerSecond, p.secondsRemaining);
        }, r);
        std::fprintf(stderr, "\n");
        std::printf("frames=%lld size=%dx%d fps=%.3f duration=%.3f audio=%.3f cuts=%lld encoder=%s hwdec=%d wall=%.2f speed=%.1ffps warning=[%s]\n",
                    r.frames, r.width, r.height, r.frameRate, r.duration, r.audioDuration, r.sceneCuts, r.encoder.c_str(),
                    int(r.hardwareDecoder), r.seconds, double(r.frames) / r.seconds, qPrintable(r.warning));
        return r.warning.isEmpty() ? 0 : 3;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
