#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>

namespace charonos::plugins {

struct SourceMeta {
    QString id;
    QString fileName;
    int width = 0;
    int height = 0;
    double fps = 0.0;
    qint64 frameCount = 0;
    double duration = 0.0;
    QString codec;
    QString pixelFormat;
    QString decoderName;
    bool variableFrameRate = false;
    bool hasAudio = false;
    double startTime = 0.0;
};

// Read-only snapshot. It intentionally contains no MainWindow, FFmpeg,
// FrameCache or VideoFrame pointers.
struct HostContext {
    qint64 currentFrame = 0;
    qint64 totalFrames = 0;
    double fps = 0.0;
    bool playing = false;
    QString projectName;
    QString sessionName;
    QVector<SourceMeta> sources;
};

}  // namespace charonos::plugins