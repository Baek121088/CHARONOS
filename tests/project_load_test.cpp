// Security regression tests for project parsing (PL-1 unbounded arrays, PL-2 path traversal).
// Self-contained: every file is created in a temporary directory.
#include "model/Project.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cstdio>

static int g_fail = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

static QJsonObject mediaObject(const QString& path, const QString& relative, const QJsonArray& frames = {})
{
    QJsonObject m;
    if (!frames.isEmpty()) {
        m["type"] = QStringLiteral("imageSequence");
        m["frames"] = frames;
        m["relativeFrames"] = frames;
    } else {
        m["type"] = QStringLiteral("video");
        m["path"] = path;
        m["relativePath"] = relative;
    }
    return m;
}

static QJsonObject sourceObject(const QString& id, const QJsonObject& media)
{
    QJsonObject s;
    s["id"] = id;
    s["media"] = media;
    s["fps"] = 24.0;
    s["frameCount"] = 1;
    return s;
}

static QJsonObject projectWith(const QJsonArray& sources)
{
    QJsonObject session;
    session["id"] = QStringLiteral("session_test");
    session["name"] = QStringLiteral("Test");
    session["sources"] = sources;
    session["timeline"] = QJsonObject();
    session["folders"] = QJsonArray();
    session["layers"] = QJsonArray();

    QJsonObject o;
    o["version"] = 8;
    o["sessions"] = QJsonArray{ session };
    o["currentSession"] = 0;
    o["folders"] = QJsonArray();
    return o;
}

static bool writeJson(const QString& path, const QJsonObject& o)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    return f.write(QJsonDocument(o).toJson(QJsonDocument::Compact)) >= 0;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir projectDir;
    QTemporaryDir outsideDir;
    if (!projectDir.isValid() || !outsideDir.isValid()) return 2;

    const QString projectFile = projectDir.filePath(QStringLiteral("p.frvm"));
    const QString parent = QFileInfo(projectDir.path()).absolutePath();
    const QString outsideFile = QDir(parent).filePath(QStringLiteral("outside_%1.bin").arg(QCoreApplication::applicationPid()));
    {
        QFile f(outsideFile);
        CHECK(f.open(QIODevice::WriteOnly));
        CHECK(f.write("SECRET") == 6);
    }
    QFile inTree(projectDir.filePath(QStringLiteral("media/clip.mp4")));
    QDir().mkpath(projectDir.filePath(QStringLiteral("media")));
    CHECK(inTree.open(QIODevice::WriteOnly));
    CHECK(inTree.write("MEDIA") == 5);

    // --- PL-2: absolute out-of-tree path is treated as missing -----------------
    {
        Project p;
        QString err;
        CHECK(writeJson(projectFile, projectWith(QJsonArray{
                                            sourceObject(QStringLiteral("s_abs"), mediaObject(outsideFile, QString())) })));
        CHECK(p.load(projectFile, &err));
        CHECK(p.sources.size() == 1);
        if (p.sources.size() == 1) {
            CHECK(p.sources[0].media.path.isEmpty());       // rejected, not silently opened
            CHECK(!p.sources[0].media.exists());
        }
    }

    // --- PL-2: relative .. escape is treated as missing ------------------------
    {
        Project p;
        QString err;
        CHECK(writeJson(projectFile, projectWith(QJsonArray{
                                            sourceObject(QStringLiteral("s_rel"), mediaObject(QString(), QStringLiteral("../%1").arg(QFileInfo(outsideFile).fileName()))) })));
        CHECK(p.load(projectFile, &err));
        CHECK(p.sources.size() == 1);
        if (p.sources.size() == 1) {
            CHECK(p.sources[0].media.path.isEmpty());
            CHECK(!p.sources[0].media.exists());
        }
    }

    // --- PL-2: an in-project file still resolves -------------------------------
    {
        Project p;
        QString err;
        CHECK(writeJson(projectFile, projectWith(QJsonArray{
                                            sourceObject(QStringLiteral("s_in"), mediaObject(QString(), QStringLiteral("media/clip.mp4"))) })));
        CHECK(p.load(projectFile, &err));
        CHECK(p.sources.size() == 1);
        if (p.sources.size() == 1) {
            CHECK(!p.sources[0].media.path.isEmpty());
            CHECK(p.sources[0].media.exists());
        }
    }

    // --- PL-1: oversized image-sequence frame list is capped -------------------
    {
        QJsonArray frames;
        for (int i = 0; i <= Project::kMaxFrames; ++i) frames.append(QString());
        QJsonObject o = projectWith(QJsonArray{ sourceObject(QStringLiteral("s_frames"),
                                                             mediaObject(QString(), QString(), frames)) });
        CHECK(writeJson(projectFile, o));
        Project p;
        QString err;
        QElapsedTimer t;
        t.start();
        CHECK(p.load(projectFile, &err));
        const qint64 ms = t.elapsed();
        CHECK(p.sources.size() == 1);
        if (p.sources.size() == 1) CHECK(p.sources[0].media.frames.size() <= Project::kMaxFrames);
        CHECK(ms < 10000);  // bounded parse, not millions of resolvePath calls
        std::printf("PL-1 frames: %lld entries parsed in %lld ms (cap %d)\n",
                    (long long)(p.sources.isEmpty() ? 0 : p.sources[0].media.frames.size()), (long long)ms,
                    Project::kMaxFrames);
    }

    // --- PL-1: oversized source list is capped --------------------------------
    {
        QJsonArray srcs;
        for (int i = 0; i < Project::kMaxSources + 10; ++i)
            srcs.append(sourceObject(QStringLiteral("s%1").arg(i), mediaObject(QString(), QString())));
        CHECK(writeJson(projectFile, projectWith(srcs)));
        Project p;
        QString err;
        CHECK(p.load(projectFile, &err));
        CHECK(p.sources.size() <= Project::kMaxSources);
        std::printf("PL-1 sources: %d parsed (cap %d)\n", int(p.sources.size()), Project::kMaxSources);
    }

    // --- I18: unknown/corrupt JSON is rejected; valid v8/legacy still loads -------------
    {
        Project p;
        QString err;
        CHECK(writeJson(projectFile, QJsonObject{}));
        CHECK(!p.load(projectFile, &err));
        CHECK(!err.isEmpty());
    }
    {
        Project p;
        QString err;
        CHECK(writeJson(projectFile, QJsonObject{ { "version", 8 } }));
        CHECK(!p.load(projectFile, &err));
    }
    {
        Project p;
        QString err;
        QJsonObject o = projectWith(QJsonArray());
        o["sessions"] = QJsonArray();
        CHECK(writeJson(projectFile, o));
        CHECK(!p.load(projectFile, &err));
    }
    {
        Project p;
        QString err;
        QJsonObject o = projectWith(QJsonArray());
        o["version"] = 999;
        CHECK(writeJson(projectFile, o));
        CHECK(!p.load(projectFile, &err));
    }
    {
        Project p;
        QString err;
        CHECK(writeJson(projectFile, projectWith(QJsonArray())));
        CHECK(p.load(projectFile, &err));
        CHECK(p.sessions.size() == 1);
    }
    {
        Project p;
        QString err;
        QJsonObject legacy;
        legacy["version"] = 3;
        legacy["media"] = mediaObject(QString(), QStringLiteral("media/clip.mp4"));
        legacy["fps"] = 24.0;
        CHECK(writeJson(projectFile, legacy));
        CHECK(p.load(projectFile, &err));
        CHECK(p.sources.size() == 1);
    }

    // --- Moved media is still found by name inside the project (two folder levels) ---------
    {
        QDir().mkpath(projectDir.filePath(QStringLiteral("deep/a01")));
        QJsonArray frames;
        for (int i = 0; i < 5; ++i) {
            const QString name = QStringLiteral("seq_%1.png").arg(i, 3, 10, QLatin1Char('0'));
            QFile f(projectDir.filePath(QStringLiteral("deep/a01/") + name));
            CHECK(f.open(QIODevice::WriteOnly));
            f.write("PNG");
            frames.append(QStringLiteral("Z:/other-device/shots/") + name);  // the path on the old device
        }
        QJsonObject m = mediaObject(QString(), QString(), frames);
        m.remove(QStringLiteral("relativeFrames"));
        Project p;
        QString err;
        CHECK(writeJson(projectFile, projectWith(QJsonArray{ sourceObject(QStringLiteral("s_moved"), m) })));
        CHECK(p.load(projectFile, &err));
        CHECK(p.sources.size() == 1);
        if (p.sources.size() == 1) {
            CHECK(p.sources[0].media.frames.size() == 5);
            for (const QString& f : p.sources[0].media.frames) CHECK(f.contains(QStringLiteral("deep/a01/seq_")));
        }
    }

    // --- PL-1: missing frames in a folder with many subfolders load in bounded time --------
    // Each missing frame used to re-list up to 400 folders (~6 ms a frame on Windows): 20,000
    // frames took minutes, a crafted million-frame project froze the UI for hours.
    {
        for (int a = 0; a < 20; ++a)
            for (int b = 0; b < 10; ++b)
                QDir().mkpath(projectDir.filePath(QStringLiteral("many/d%1/e%2").arg(a).arg(b)));
        QJsonArray seq;
        for (int i = 0; i < 20000; ++i) seq.append(QStringLiteral("missing_%1.png").arg(i));
        QJsonObject legacy;
        legacy["version"] = 3;
        legacy["fps"] = 24.0;
        legacy["mode"] = QStringLiteral("imageSequence");
        legacy["imageSequence"] = QJsonObject{ { "width", 64 }, { "height", 64 }, { "frames", seq } };
        CHECK(writeJson(projectFile, legacy));
        Project p;
        QString err;
        QElapsedTimer t;
        t.start();
        CHECK(p.load(projectFile, &err));
        const qint64 ms = t.elapsed();
        std::printf("20000 missing frames, 220 subfolders: %lld ms\n", static_cast<long long>(ms));
        CHECK(ms < 5000);
        CHECK(p.sources.size() == 1);
        if (p.sources.size() == 1) CHECK(p.sources[0].media.frames.isEmpty());
    }

    // --- Item #26: project files over 256 MB are refused before parsing -------------------
    {
        CHECK(Project::kMaxProjectBytes == qint64(256) * 1024 * 1024);
        const QString big = projectDir.filePath(QStringLiteral("big.frvm"));
        QFile f(big);
        CHECK(f.open(QIODevice::WriteOnly));
        CHECK(f.resize(Project::kMaxProjectBytes + 1));  // sparse where supported; never parsed
        f.close();
        Project p;
        QString err;
        QElapsedTimer t;
        t.start();
        CHECK(!p.load(big, &err));
        CHECK(err.contains(QStringLiteral("too large")) || err.contains(QStringLiteral("너무 큽니다")));
        CHECK(t.elapsed() < 2000);
        QFile::remove(big);
    }

    QFile::remove(outsideFile);
    std::printf("project_load_test: %s (%d failure(s))\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
