// Phase 5 Task 3: broad _charonos API delegates through the host tool bridge.

#include <pybind11/pybind11.h>

#include "plugins/HostContext.h"
#include "plugins/PluginHost.h"
#include "plugins/PythonPluginRuntime.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QtCore/private/qzipwriter_p.h>

#include <cstdio>

using namespace charonos::plugins;
namespace py = pybind11;

namespace {

int g_failures = 0;

void check(bool condition, const char* what)
{
    if (!condition) {
        std::printf("FAIL  %s\n", what);
        ++g_failures;
    }
}

bool makeZip(const QString& path, const QList<QPair<QString, QByteArray>>& files)
{
    QZipWriter writer(path);
    for (const auto& file : files) writer.addFile(file.first, file.second);
    writer.close();
    return QFile::exists(path);
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QTemporaryDir root;
    if (!root.isValid()) return 1;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.filePath(QStringLiteral("settings")));
    qputenv("CHARONOS_PLUGIN_SDK", QByteArray(CHARONOS_PLUGIN_SDK_DIR));
    QDir().mkpath(root.filePath(QStringLiteral("user")));

    const QByteArray manifest = R"({"id":"org.charonos.broad","name":"Broad","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"broad:activate"})";
    const QByteArray code = R"(
from charonos import export, media, project, timeline

def activate():
    media.open_source("clip.mp4")
    timeline.seek(42)
    timeline.play()
    project.save("out.frvm")
    export.export_frame("frame.png")
)";
    const QString archive = root.filePath(QStringLiteral("broad.zip"));
    check(makeZip(archive,
                  { { QStringLiteral("manifest.json"), manifest },
                    { QStringLiteral("broad.py"), code } }),
          "broad plugin archive is created");

    QStringList calls;
    PluginHost host(nullptr, root.path(), std::make_unique<PythonPluginRuntime>());
    host.setToolCaller([&calls](const QString& name, const QJsonObject&, QString* error) {
        calls.append(name);
        if (error) error->clear();
        return QJsonValue(QJsonObject{ { QStringLiteral("ok"), true } });
    });

    QString error;
    check(host.installArchive(archive, &error), "broad plugin installs");
    check(host.setEnabled(QStringLiteral("org.charonos.broad"), true, &error), "broad plugin enables");
    check(host.initialize(), "host initializes with broad plugin");
    check(calls.contains(QStringLiteral("open_media")), "media.open_source calls the host tool");
    check(calls.contains(QStringLiteral("go_to_frame")), "timeline.seek calls the host tool");
    check(calls.contains(QStringLiteral("playback")), "timeline.play calls the host tool");
    check(calls.contains(QStringLiteral("save_project")), "project.save calls the host tool");
    check(calls.contains(QStringLiteral("export_frame")), "export.export_frame calls the host tool");
    host.shutdown();

    if (g_failures == 0) {
        std::printf("plugin_broad_api_test: PASS\n");
        return 0;
    }
    std::printf("plugin_broad_api_test: %d failure(s)\n", g_failures);
    return 1;
}
