#include "ExportJob.h"
#include "MediaProbe.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUuid>

#include <chrono>
#include <cmath>

namespace fm {

namespace {

QDir recordFolder() {
    QDir dir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/FluidMotion/unfinished");
    dir.mkpath(".");
    return dir;
}

/// Owns the partial output file and a record of it that survives a crash.
class TemporaryOutput {
public:
    explicit TemporaryOutput(const QString& target) : m_target(target) {
        const QFileInfo info(target);
        if (!QDir().mkpath(info.absolutePath())) throw Error("The output folder cannot be created.");
        const QString id = QUuid::createUuid().toString(QUuid::Id128);
        m_path = info.absoluteDir().filePath(info.completeBaseName() + "." + id.left(8) + ".partial." + info.suffix());
        m_record = recordFolder().filePath(id + ".txt");
        m_lock = std::make_unique<QLockFile>(m_record + ".lock");
        m_lock->setStaleLockTime(0);
        m_lock->tryLock(0);
        QFile f(m_record);
        if (f.open(QIODevice::WriteOnly)) f.write(m_path.toUtf8());
    }
    ~TemporaryOutput() {
        QFile::remove(m_path);
        QFile::remove(m_record);
        m_lock->unlock();
    }
    const QString& path() const { return m_path; }
    void commit() {
        if (QFile::exists(m_target) && !QFile::remove(m_target)) throw Error("The existing output file is in use and cannot be replaced.");
        if (!QFile::rename(m_path, m_target)) throw Error("The finished file could not be renamed.");
    }

private:
    QString m_target, m_path, m_record;
    std::unique_ptr<QLockFile> m_lock;
};

QString verify(const ExportSettings& s, int width, int height, int64_t frames, bool audio, ExportResult& result) {
    const MediaInfo info = probeMedia(s.output);
    result.duration = info.duration;
    result.audioDuration = info.audioDuration;
    result.frameRate = info.frameRate;
    result.width = info.width;
    result.height = info.height;
    const double fps = av_q2d(s.fps), expected = double(frames) / fps;
    QStringList issues;
    if (info.width != width || info.height != height) issues << QString("resolution is %1×%2").arg(info.width).arg(info.height);
    if (std::abs(info.frameRate - fps) > fps * 0.005) issues << QString("frame rate is %1").arg(info.frameRate, 0, 'f', 2);
    if (info.frameCount > 0 && info.frameCount != frames) issues << QString("%1 of %2 frames were written").arg(info.frameCount).arg(frames);
    if (std::abs(info.duration - expected) > std::max(0.05, 1.5 / fps)) issues << QString("duration is %1 s").arg(info.duration, 0, 'f', 2);
    if (audio && !info.hasAudio) issues << QString("audio is missing");
    if (audio && info.audioDuration > 0 && std::abs(info.audioDuration - info.duration) > 0.1)
        issues << QString("audio length differs by %1 s").arg(info.audioDuration - info.duration, 0, 'f', 2);
    return issues.join(", ");
}

} // namespace

int cleanStaleTemporaryFiles() {
    int removed = 0;
    QDir dir = recordFolder();
    for (const QString& name : dir.entryList({ "*.txt" }, QDir::Files)) {
        const QString record = dir.filePath(name);
        QLockFile lock(record + ".lock");
        if (!lock.tryLock(0)) continue;   // another running instance is still writing it
        QFile f(record);
        if (f.open(QIODevice::ReadOnly)) {
            const QString path = QString::fromUtf8(f.readAll());
            f.close();
            if (path.contains(".partial.") && QFile::remove(path)) ++removed;
        }
        QFile::remove(record);
    }
    return removed;
}

bool runExport(const ExportSettings& s, const std::atomic<bool>& cancelled,
               const std::function<void(const ExportProgress&)>& onProgress, ExportResult& result) {
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    if (QFileInfo(s.input) == QFileInfo(s.output)) throw Error("The output file must differ from the source file.");

    TemporaryOutput temporary(s.output);
    const bool withAudio = s.audio != AudioMode::Mute && probeMedia(s.input).hasAudio;
    if (!renderFile(s, temporary.path(), withAudio, cancelled, onProgress, result)) return false;
    temporary.commit();
    const int width = result.width, height = result.height;     // verify() replaces them by what it measures
    result.seconds = std::chrono::duration<double>(Clock::now() - started).count();
    result.warning = verify(s, width, height, result.frames, withAudio, result);
    return true;
}

} // namespace fm
