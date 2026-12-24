#include "MediaProbe.h"
#include "Types.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>

#include <cmath>

namespace fm {

namespace {
double ratio(const QString& text) {
    const auto parts = text.split(text.contains('/') ? '/' : ':');
    if (parts.size() != 2) return text.toDouble();
    const double d = parts[1].toDouble();
    return d > 0 ? parts[0].toDouble() / d : 0;
}
double number(const QJsonObject& o, const char* key) {
    const auto v = o.value(QLatin1String(key));
    return v.isString() ? v.toString().toDouble() : v.toDouble();
}
}

QString findFfprobe() {
    const QString local = QDir(QCoreApplication::applicationDirPath()).filePath("ffprobe.exe");
    return QFileInfo::exists(local) ? local : QStandardPaths::findExecutable("ffprobe");
}

MediaInfo probeMedia(const QString& path) {
    if (!QFileInfo::exists(path)) throw Error("The file does not exist.");
    const QString exe = findFfprobe();
    if (exe.isEmpty())
        throw Error("ffprobe.exe is missing from the FluidMotion folder. Reinstall FluidMotion to restore it.");

    QProcess process;
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start(exe, { "-v", "error", "-of", "json", "-show_format", "-show_streams", QDir::toNativeSeparators(path) });
    if (!process.waitForStarted(10000)) throw Error("ffprobe could not be started.");
    if (!process.waitForFinished(30000)) {
        process.kill();
        process.waitForFinished(2000);
        throw Error("Reading the file information timed out.");
    }
    const auto root = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
    if (process.exitCode() != 0 || root.isEmpty()) throw Error("This is not a media file FluidMotion can read.");

    MediaInfo info;
    info.path = path;
    const auto format = root["format"].toObject();
    info.container = format["format_long_name"].toString();
    double videoStart = 0;

    bool haveVideo = false;
    for (const auto& value : root["streams"].toArray()) {
        const auto s = value.toObject();
        if (s["codec_type"].toString() != "video" || haveVideo) continue;
        if (s["disposition"].toObject()["attached_pic"].toInt() == 1) continue;   // cover art
        haveVideo = true;
        info.videoCodec = s["codec_name"].toString();
        info.pixelFormat = s["pix_fmt"].toString();
        info.codedWidth = s["width"].toInt();
        info.codedHeight = s["height"].toInt();
        info.frameRate = ratio(s["avg_frame_rate"].toString());
        if (info.frameRate <= 0) info.frameRate = ratio(s["r_frame_rate"].toString());
        info.frameCount = qint64(number(s, "nb_frames"));
        info.duration = number(s, "duration");
        videoStart = number(s, "start_time");
        const auto& f = info.pixelFormat;
        info.bitDepth = f.contains("12") && !f.contains("nv12") ? 12
                      : f.contains("16le") || f.contains("16be") ? 16
                      : f.contains("p10") || f.contains("p010") || f.contains("p210") ? 10 : 8;
        const QString order = s["field_order"].toString();
        info.interlaced = !order.isEmpty() && order != "progressive" && order != "unknown";

        for (const auto& sd : s["side_data_list"].toArray()) {
            const auto o = sd.toObject();
            if (o.contains("rotation")) {
                const int ccw = int(std::lround(o["rotation"].toDouble() / 90.0)) * 90;
                info.rotation = ((-ccw) % 360 + 360) % 360;
            }
        }
        double sar = ratio(s["sample_aspect_ratio"].toString());
        if (sar <= 0) sar = 1;
        info.width = int(std::lround(info.codedWidth * sar));
        info.height = info.codedHeight;
        if (info.rotation % 180) std::swap(info.width, info.height);
    }
    if (!haveVideo || info.codedWidth <= 0) throw Error("The file has no video stream.");

    for (const auto& value : root["streams"].toArray()) {
        const auto s = value.toObject();
        if (s["codec_type"].toString() != "audio" || number(s, "channels") <= 0) continue;
        info.hasAudio = true;
        info.audioCodec = s["codec_name"].toString();
        info.audioChannels = s["channels"].toInt();
        info.sampleRate = int(number(s, "sample_rate"));
        info.audioDuration = number(s, "duration");
        info.audioStart = number(s, "start_time") - videoStart;
        break;
    }
    if (info.duration <= 0) info.duration = number(format, "duration");
    if (info.duration <= 0 && info.frameCount > 0 && info.frameRate > 0) info.duration = info.frameCount / info.frameRate;
    return info;
}

} // namespace fm
