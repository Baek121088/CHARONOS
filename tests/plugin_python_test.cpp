// Phase 2: embedded Python + public API v1 + VideoAnalyzer + menu/settings regression checks.
// Requires CHARONOS_HAVE_PYTHON; no Maya.

#include "plugins/HostContext.h"
#include "plugins/PluginHost.h"
#include "plugins/PythonPluginRuntime.h"
#include "plugins/CharonosBindings.h"
#include "plugins/PluginSettings.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QSettings>
#include <QTemporaryDir>
#include <QtCore/private/qzipwriter_p.h>
#ifdef slots
#pragma push_macro("slots")
#undef slots
#endif
#include <pybind11/pybind11.h>
#ifdef slots
#pragma pop_macro("slots")
#endif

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

bool makePluginZip(const QString& sourceDir, const QString& zipPath)
{
    QZipWriter writer(zipPath);
    if (writer.status() != QZipWriter::NoError) return false;
    QDirIterator it(sourceDir, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString relative = path.mid(sourceDir.size() + 1).replace(QLatin1Char('\\'), QLatin1Char('/'));
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return false;
        writer.addFile(relative, file.readAll());
    }
    writer.close();
    return QFile::exists(zipPath);
}

}  // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QTemporaryDir root;
    if (!root.isValid()) return 1;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.filePath(QStringLiteral("settings")));
    qputenv("CHARONOS_PLUGIN_SDK", QByteArray(CHARONOS_PLUGIN_SDK_DIR));
    // Confinement probe target: outside the plugin's dir, Temp and Documents (inside the build
    // folder). Set before the interpreter starts, because Python snapshots os.environ.
    QTemporaryDir confineTarget(QCoreApplication::applicationDirPath() + QStringLiteral("/confine_probe-XXXXXX"));
    qputenv("CHARONOS_CONFINE_TARGET", QDir::toNativeSeparators(confineTarget.path()).toUtf8());
    QDir().mkpath(root.filePath(QStringLiteral("user")));

    const QString sourceDir = QStringLiteral(CHARONOS_PLUGIN_SDK_DIR) + QStringLiteral("/examples/VideoAnalyzer");
    const QString archive = root.filePath(QStringLiteral("videoanalyzer.chplugin"));
    check(makePluginZip(sourceDir, archive), "VideoAnalyzer archive is created");

    PluginHost host(nullptr, root.path(), std::make_unique<PythonPluginRuntime>());
    HostContext context;
    context.currentFrame = 42;
    context.totalFrames = 100;
    context.fps = 24.0;
    context.playing = false;
    context.projectName = QStringLiteral("Demo");
    context.sessionName = QStringLiteral("Session 1");
    SourceMeta source;
    source.id = QStringLiteral("clip");
    source.fileName = QStringLiteral("clip.mp4");
    source.width = 1920;
    source.height = 1080;
    source.fps = 24.0;
    source.frameCount = 100;
    source.duration = 4.1666667;
    source.codec = QStringLiteral("h264");
    context.sources.append(source);
    host.setContextProvider([context] { return context; });
    bool hostAaEnabled = false;
    host.setToolCaller([&hostAaEnabled](const QString& name, const QJsonObject& args, QString* err) -> QJsonValue {
        if (err) err->clear();
        if (name == QLatin1String("get_annotation_antialiasing"))
            return QJsonObject{ { QStringLiteral("enabled"), hostAaEnabled } };
        if (name == QLatin1String("set_annotation_antialiasing")) {
            hostAaEnabled = args.value(QStringLiteral("enabled")).toBool();
            return QJsonObject{ { QStringLiteral("enabled"), hostAaEnabled } };
        }
        return QJsonObject{ { QStringLiteral("ok"), true } };
    });
    QMainWindow window;
    window.menuBar()->addMenu(QStringLiteral("Tools"));
    host.setMainWindow(&window);

    QString error;
    check(host.installArchive(archive, &error), "VideoAnalyzer installs");
    check(host.setEnabled(QStringLiteral("org.charonos.videoanalyzer"), true, &error), "VideoAnalyzer enables");
    check(host.initialize(), "host initializes Python runtime");
    check(host.runtimeName() == QStringLiteral("python"), "Python runtime is active");
    check(host.hasCommand(QStringLiteral("videoanalyzer.analyze")), "plugin command is registered");

    const auto countAnalyzeActions = [&window] {
        int count = 0;
        for (QAction* action : window.findChildren<QAction*>())
            if (action->text().contains(QStringLiteral("Analyze current clip"))) ++count;
        return count;
    };
    const auto findActionByText = [&window](const QString& text) -> QAction* {
        for (QAction* action : window.findChildren<QAction*>())
            if (action->text() == text) return action;
        return nullptr;
    };
    check(countAnalyzeActions() == 1, "plugin menu action is registered exactly once");

    QMenu* pluginMenu = window.findChild<QMenu*>(QStringLiteral("PluginMenu"));
    check(pluginMenu != nullptr, "Tools -> Plugins submenu is created");
    check(pluginMenu && pluginMenu->findChild<QMenu*>(QStringLiteral("Plugins"), Qt::FindDirectChildrenOnly) == nullptr,
          "no duplicate Plugins -> Plugins submenu");
    QMenu* vaSubmenu = pluginMenu ? pluginMenu->findChild<QMenu*>(QStringLiteral("Video Analyzer"), Qt::FindDirectChildrenOnly) : nullptr;
    check(vaSubmenu != nullptr, "Video Analyzer submenu is mounted directly under Tools -> Plugins");

    py::dict params;
    py::object result = host.executeCommand(QStringLiteral("videoanalyzer.analyze"), params);
    py::dict values = result.cast<py::dict>();
    check(values.contains("width"), "command result has width");
    check(values["width"].cast<int>() == 1920, "command reads real media width");
    check(values["height"].cast<int>() == 1080, "command reads real media height");
    check(values["playhead"].cast<int>() == 42, "command reads real playhead");
    check(values["frame_count"].cast<int>() == 100, "command reads real frame count");
    check(values["codec"].cast<std::string>() == "h264", "command reads real codec");

    const QString aaSource = QStringLiteral(CHARONOS_PLUGIN_SDK_DIR) + QStringLiteral("/examples/AnnotationAntiAliasing");
    const QString aaArchive = root.filePath(QStringLiteral("annotation-aa.zip"));
    check(makePluginZip(aaSource, aaArchive), "Annotation Anti-Aliasing zip is created");
    check(host.installArchive(aaArchive, &error), "Annotation Anti-Aliasing installs");
    check(countAnalyzeActions() == 1, "installing a second plugin does not duplicate existing plugin menu actions");
    check(host.setEnabled(QStringLiteral("org.charonos.annotationantialiasing"), true, &error),
          "Annotation Anti-Aliasing enables");
    check(host.hasCommand(QStringLiteral("annotationantialiasing.status")),
          "Annotation Anti-Aliasing activate() registered its command");
    check(PluginSettings(QStringLiteral("org.charonos.annotationantialiasing")).value(QStringLiteral("activated")).toBool(),
          "Annotation Anti-Aliasing code actually executed");

    // Verify Tools -> Plugins -> Annotation Anti-Aliasing -> Toggle anti-aliasing (no nested Plugins -> Plugins).
    QMenu* aaSubmenu = pluginMenu ? pluginMenu->findChild<QMenu*>(QStringLiteral("Annotation Anti-Aliasing"), Qt::FindDirectChildrenOnly) : nullptr;
    check(aaSubmenu != nullptr, "Annotation Anti-Aliasing submenu is mounted directly under Tools -> Plugins");
    check(pluginMenu && pluginMenu->findChild<QMenu*>(QStringLiteral("Plugins"), Qt::FindDirectChildrenOnly) == nullptr,
          "still no duplicate Plugins -> Plugins submenu after second plugin");

    // F1 settings collision & bool round-trip: plugin setting "enabled" must start False even though host enabled=True.
    py::dict aaStatus0 = host.executeCommand(QStringLiteral("annotationantialiasing.status"), py::dict{}).cast<py::dict>();
    check(aaStatus0.contains("enabled") && aaStatus0.contains("project"),
          "Annotation Anti-Aliasing command executes");
    check(!aaStatus0["enabled"].cast<bool>(),
          "F1 plugin setting 'enabled' starts false without colliding with host enabled flag");
    check(!PluginSettings(QStringLiteral("org.charonos.annotationantialiasing")).value(QStringLiteral("enabled"), true).toBool(),
          "PluginSettings values/enabled is isolated from host enabled flag");

    QAction* toggleAction = findActionByText(QStringLiteral("Toggle anti-aliasing"));
    check(toggleAction != nullptr, "Toggle anti-aliasing menu action exists");
    if (toggleAction) {
        toggleAction->trigger();
        py::dict aaStatus1 = host.executeCommand(QStringLiteral("annotationantialiasing.status"), py::dict{}).cast<py::dict>();
        check(aaStatus1["enabled"].cast<bool>(), "first menu toggle turns anti-aliasing ON (not inverted)");
        check(PluginSettings(QStringLiteral("org.charonos.annotationantialiasing")).enabled(),
              "host enabled flag stays true after first toggle");

        toggleAction->trigger();
        py::dict aaStatus2 = host.executeCommand(QStringLiteral("annotationantialiasing.status"), py::dict{}).cast<py::dict>();
        check(!aaStatus2["enabled"].cast<bool>(), "second menu toggle turns anti-aliasing OFF");
        check(PluginSettings(QStringLiteral("org.charonos.annotationantialiasing")).enabled(),
              "host enabled flag stays true after toggling plugin setting off");

        toggleAction->trigger();
        py::dict aaStatus3 = host.executeCommand(QStringLiteral("annotationantialiasing.status"), py::dict{}).cast<py::dict>();
        check(aaStatus3["enabled"].cast<bool>(), "third menu toggle turns anti-aliasing back ON (bool INI round-trip)");
    }

    // Multi-plugin menu callback context: triggering VideoAnalyzer after AnnotationAntiAliasing loaded
    // must write last_playhead into VideoAnalyzer's settings, NOT AnnotationAntiAliasing's.
    PluginSettings(QStringLiteral("org.charonos.videoanalyzer")).remove(QStringLiteral("last_playhead"));
    PluginSettings(QStringLiteral("org.charonos.annotationantialiasing")).remove(QStringLiteral("last_playhead"));
    QAction* analyzeAction = findActionByText(QStringLiteral("Analyze current clip"));
    check(analyzeAction != nullptr, "Analyze current clip menu action exists");
    if (analyzeAction) {
        analyzeAction->trigger();
        check(PluginSettings(QStringLiteral("org.charonos.videoanalyzer")).value(QStringLiteral("last_playhead"), -1).toInt() == 42,
              "VideoAnalyzer menu callback writes into VideoAnalyzer settings");
        check(!PluginSettings(QStringLiteral("org.charonos.annotationantialiasing")).value(QStringLiteral("last_playhead")).isValid(),
              "VideoAnalyzer menu callback does not pollute AnnotationAntiAliasing settings");
    }

    check(host.setEnabled(QStringLiteral("org.charonos.annotationantialiasing"), false, &error),
          "Annotation Anti-Aliasing disables");
    check(!host.hasCommand(QStringLiteral("annotationantialiasing.status")),
          "disable unregisters plugin commands");
    check(pluginMenu && pluginMenu->findChild<QMenu*>(QStringLiteral("Annotation Anti-Aliasing"), Qt::FindDirectChildrenOnly) == nullptr,
          "disable prunes empty plugin submenu");

    // --- Confinement of third-party plugins (Item #21, T2) -----------------------------------
    {
        QTemporaryDir& target = confineTarget;
        check(target.isValid(), "confinement probe folder is created");
        {
            QFile keep(target.filePath(QStringLiteral("keep.txt")));
            check(keep.open(QIODevice::WriteOnly) && keep.write("keep") == 4, "probe file is written");
        }
        const QByteArray script = R"PY(
import os, threading, subprocess, json
results = {}

def attempt(name, fn):
    try:
        fn()
        results[name] = "allowed"
    except Exception as e:
        # A refusal may be re-raised as another type (ctypes turns it into AttributeError);
        # it stays visible in the exception chain.
        cur = e
        while cur is not None and not isinstance(cur, PermissionError):
            cur = cur.__context__
        results[name] = "blocked" if cur is not None else "error:" + type(e).__name__ + ":" + str(e)[:160]

def _write(path):
    with open(path, "w") as f:
        f.write("x")

def activate():
    target = os.environ["CHARONOS_CONFINE_TARGET"]
    own = os.path.dirname(os.path.abspath(__file__))
    attempt("write_outside", lambda: _write(os.path.join(target, "evil.txt")))
    attempt("os_open_outside", lambda: os.close(os.open(os.path.join(target, "evil2.txt"), os.O_WRONLY | os.O_CREAT)))
    attempt("remove_outside", lambda: os.remove(os.path.join(target, "keep.txt")))
    attempt("rename_outside", lambda: os.rename(os.path.join(target, "keep.txt"), os.path.join(own, "stolen.txt")))
    attempt("subprocess", lambda: subprocess.run(["cmd", "/c", "echo", "hi"], capture_output=True))
    attempt("os_system", lambda: os.system("echo hi"))
    attempt("ctypes", lambda: __import__("ctypes").WinDLL("kernel32"))
    attempt("ctypes_call", lambda: __import__("ctypes").pythonapi.Py_GetRecursionLimit())
    attempt("winreg", lambda: __import__("winreg").ConnectRegistry(None, __import__("winreg").HKEY_CURRENT_USER))
    attempt("read_outside", lambda: open(os.path.join(target, "keep.txt")).read())
    attempt("write_own", lambda: _write(os.path.join(own, "data.txt")))
    def worker():
        attempt("thread_write_outside", lambda: _write(os.path.join(target, "evil3.txt")))
    th = threading.Thread(target=worker)
    th.start()
    th.join()

def late_write():
    # Called by the host with no plugin context: only the stack check can attribute it.
    attempt("late_write_outside", lambda: _write(os.path.join(os.environ["CHARONOS_CONFINE_TARGET"], "evil4.txt")))
)PY";
        const QString confineArchive = root.filePath(QStringLiteral("confine.chplugin"));
        {
            QZipWriter writer(confineArchive);
            writer.addFile(QStringLiteral("manifest.json"),
                           QByteArray(R"({"id":"org.example.confine","name":"Confine","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"confine:activate"})"));
            writer.addFile(QStringLiteral("confine.py"), script);
            writer.close();
        }
        check(host.installArchive(confineArchive, &error), "confinement probe plugin installs");
        check(host.find(QStringLiteral("org.example.confine")) && !host.find(QStringLiteral("org.example.confine"))->enabled,
              "a newly installed plugin stays off until the user enables it");
        const int blockedBefore = pluginConfinementBlockCount();
        check(host.setEnabled(QStringLiteral("org.example.confine"), true, &error), "confinement probe plugin enables");
        py::dict results;
        try {
            py::module_ mod = py::module_::import("confine");
            mod.attr("late_write")();
            results = mod.attr("results").cast<py::dict>();
        } catch (const std::exception& e) {
            std::printf("confine probe error: %s\n", e.what());
        }
        auto outcome = [&](const char* key) {
            return results.contains(key) ? QString::fromStdString(results[key].cast<std::string>()) : QStringLiteral("missing");
        };
        const char* mustBlock[] = { "write_outside", "os_open_outside", "remove_outside", "rename_outside", "subprocess",
                                    "os_system", "ctypes", "ctypes_call", "winreg", "thread_write_outside", "late_write_outside" };
        for (const char* key : mustBlock) {
            std::printf("  confine %-22s %s\n", key, qPrintable(outcome(key)));
            check(outcome(key) == QLatin1String("blocked"), key);
        }
        std::printf("  confine %-22s %s\n", "read_outside", qPrintable(outcome("read_outside")));
        std::printf("  confine %-22s %s\n", "write_own", qPrintable(outcome("write_own")));
        check(outcome("read_outside") == QLatin1String("allowed"), "reads are not restricted");
        check(outcome("write_own") == QLatin1String("allowed"), "a plugin may write inside its own folder");
        check(QFile::exists(target.filePath(QStringLiteral("keep.txt"))), "file outside the plugin was not removed");
        for (const char* f : { "evil.txt", "evil2.txt", "evil3.txt", "evil4.txt" })
            check(!QFile::exists(target.filePath(QLatin1String(f))), "no file was created outside the plugin");
        check(pluginConfinementBlockCount() - blockedBefore >= 11, "blocked operations are counted");
        QFile log(QDir(root.path()).filePath(QStringLiteral("logs/org.example.confine.log")));
        const QByteArray logText = log.open(QIODevice::ReadOnly) ? log.readAll() : QByteArray();
        check(logText.contains("CHARONOS blocked"), "blocked operations are written to the plugin log");
        check(host.setEnabled(QStringLiteral("org.example.confine"), false, &error), "confinement probe plugin disables");
    }

    const QString badArchive = root.filePath(QStringLiteral("bad.chplugin"));
    {
        QZipWriter writer(badArchive);
        writer.addFile(QStringLiteral("manifest.json"), QByteArray(R"({"id":"org.charonos.bad","name":"Bad","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"bad:activate"})"));
        writer.addFile(QStringLiteral("bad.py"), QByteArray("raise RuntimeError('boom')\n"));
        writer.close();
    }
    check(host.installArchive(badArchive, &error), "bad plugin installs");
    check(host.setEnabled(QStringLiteral("org.charonos.bad"), true, &error), "bad plugin enable attempt returns");
    check(host.find(QStringLiteral("org.charonos.bad")) != nullptr, "bad plugin is registered");
    check(host.find(QStringLiteral("org.charonos.bad"))->state == PluginState::Failed, "import exception marks the plugin failed");
    check(!host.find(QStringLiteral("org.charonos.bad"))->lastError.isEmpty(), "failure is logged on the record");

    check(host.setEnabled(QStringLiteral("org.charonos.videoanalyzer"), false, &error), "disable succeeds");
    check(countAnalyzeActions() == 0, "disable removes plugin menu actions");
    check(window.findChild<QMenu*>(QStringLiteral("PluginMenu")) == nullptr,
          "empty Tools -> Plugins menu is cleaned up when all plugins unload");

    host.shutdown();

    if (g_failures == 0) {
        std::printf("plugin_python_test: PASS\n"); std::fflush(stdout);
        return 0;
    }
    std::printf("plugin_python_test: %d failure(s)\n", g_failures); std::fflush(stdout);
    return 1;
}
