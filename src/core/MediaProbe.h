#pragma once
#include <QString>

namespace fm {

struct MediaInfo {
    QString path;
    QString container;
    double duration = 0;       ///< seconds of video
    int width = 0, height = 0; ///< as displayed: rotation and pixel aspect applied
    int codedWidth = 0, codedHeight = 0;
    int rotation = 0;          ///< clockwise degrees needed for display: 0, 90, 180, 270
    double frameRate = 0;
    qint64 frameCount = 0;     ///< from the container, 0 when not stored
    QString videoCodec, pixelFormat;
    int bitDepth = 8;
    bool interlaced = false;
    bool hasAudio = false;
    QString audioCodec;
    int audioChannels = 0, sampleRate = 0;
    double audioDuration = 0;
    double audioStart = 0;     ///< relative to the first video frame
};

/// Path of the bundled ffprobe.exe, or empty.
QString findFfprobe();

/// Reads metadata with ffprobe. Blocking: call from a worker thread. Throws fm::Error.
MediaInfo probeMedia(const QString& path);

} // namespace fm
