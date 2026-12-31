#include "plugins/CharonosBindings.h"

#ifdef CHARONOS_HAVE_PYTHON

#include "plugins/HostContext.h"
#include "plugins/PluginHost.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QStandardPaths>
#include <QJsonValue>
#include <QMetaType>
#include <QVariant>
#ifdef slots
#define CHARONOS_SLOTS_PUSHED 1
#pragma push_macro("slots")
#undef slots
#endif
#include <pybind11/embed.h>
#ifdef CHARONOS_SLOTS_PUSHED
#pragma pop_macro("slots")
#undef CHARONOS_SLOTS_PUSHED
#endif
#include <pybind11/stl.h>

#include <atomic>
#include <cstring>

namespace py = pybind11;

namespace charonos::plugins {
namespace {

PluginHost* g_host = nullptr;
QString g_pluginId;

QJsonObject objectFromPythonDict(const py::dict& dict);

QJsonValue jsonFromPython(const py::object& value)
{
    if (value.is_none()) return QJsonValue();
    if (py::isinstance<py::bool_>(value)) return QJsonValue(value.cast<bool>());
    if (py::isinstance<py::int_>(value)) return QJsonValue(double(value.cast<qint64>()));
    if (py::isinstance<py::float_>(value)) return QJsonValue(value.cast<double>());
    if (py::isinstance<py::str>(value)) return QJsonValue(QString::fromStdString(value.cast<std::string>()));
    if (py::isinstance<py::dict>(value)) return QJsonValue(objectFromPythonDict(value.cast<py::dict>()));
    if (py::isinstance<py::list>(value)) {
        QJsonArray array;
        for (const py::handle& item : value.cast<py::list>()) array.append(jsonFromPython(py::reinterpret_borrow<py::object>(item)));
        return array;
    }
    return QJsonValue();
}

QJsonObject objectFromPythonDict(const py::dict& dict)
{
    QJsonObject object;
    for (const auto& item : dict) object.insert(QString::fromStdString(py::cast<std::string>(item.first)), jsonFromPython(py::reinterpret_borrow<py::object>(item.second)));
    return object;
}

py::object pythonFromJson(const QJsonValue& value)
{
    if (value.isNull() || value.isUndefined()) return py::none();
    if (value.isBool()) return py::bool_(value.toBool());
    if (value.isDouble()) return py::float_(value.toDouble());
    if (value.isString()) return py::str(value.toString().toStdString());
    if (value.isArray()) {
        py::list list;
        for (const QJsonValue& item : value.toArray()) list.append(pythonFromJson(item));
        return list;
    }
    py::dict dict;
    const QJsonObject object = value.toObject();
    for (auto it = object.begin(); it != object.end(); ++it) dict[py::str(it.key().toStdString())] = pythonFromJson(it.value());
    return dict;
}
HostContext contextOrEmpty()
{
    return g_host ? g_host->context() : HostContext{};
}

SourceMeta sourceOrEmpty(const QString& id)
{
    for (const SourceMeta& source : contextOrEmpty().sources)
        if (source.id == id) return source;
    return {};
}

py::object variantToPython(const QVariant& value)
{
    switch (value.typeId()) {
    case QMetaType::Bool: return py::bool_(value.toBool());
    case QMetaType::Int: return py::int_(value.toInt());
    case QMetaType::LongLong: return py::int_(value.toLongLong());
    case QMetaType::Double: return py::float_(value.toDouble());
    case QMetaType::QString: return py::str(value.toString().toStdString());
    default: return py::none();
    }
}

QVariant pythonToVariant(const py::object& value)
{
    if (value.is_none()) return {};
    if (py::isinstance<py::bool_>(value)) return QVariant(value.cast<bool>());
    if (py::isinstance<py::int_>(value)) return QVariant(value.cast<qint64>());
    if (py::isinstance<py::float_>(value)) return QVariant(value.cast<double>());
    if (py::isinstance<py::str>(value)) return QVariant(QString::fromStdString(value.cast<std::string>()));
    return {};
}

QString pluginName()
{
    if (!g_host) return {};
    const PluginRecord* record = g_host->manager()->find(g_pluginId);
    return record ? record->name : QString();
}

QString pluginVersion()
{
    if (!g_host) return {};
    const PluginRecord* record = g_host->manager()->find(g_pluginId);
    return record ? record->version : QString();
}

QString pluginDir()
{
    if (!g_host) return {};
    const PluginRecord* record = g_host->manager()->find(g_pluginId);
    return record ? record->installDir : QString();
}

}  // namespace

void setPythonHost(PluginHost* host)
{
    g_host = host;
}

void setPythonPluginId(const QString& id)
{
    g_pluginId = id;
}

// ---------------------------------------------------------------------------------------------
// Plugin confinement (audit hook). See CharonosBindings.h.

namespace {

std::atomic<int> g_blocked{ 0 };
bool g_hookInstalled = false;

enum class AuditKind { None, Deny, OpenWrite, PathArg0, PathArg1, PathArg01, CreateFile };

AuditKind classifyEvent(const char* e)
{
    // Cheap prefix tests first: the hook sees every audited event in the process.
    if (std::strncmp(e, "ctypes.", 7) == 0) return AuditKind::Deny;
    if (std::strncmp(e, "winreg.", 7) == 0) {
        static const char* writes[] = { "winreg.SetValue", "winreg.CreateKey", "winreg.DeleteKey", "winreg.DeleteValue",
                                        "winreg.SaveKey", "winreg.LoadKey", "winreg.ConnectRegistry",
                                        "winreg.DisableReflectionKey", "winreg.EnableReflectionKey" };
        for (const char* w : writes)
            if (std::strcmp(e, w) == 0) return AuditKind::Deny;
        return AuditKind::None;
    }
    if (std::strcmp(e, "open") == 0) return AuditKind::OpenWrite;
    if (std::strncmp(e, "os.", 3) == 0) {
        static const char* deny[] = { "os.system", "os.exec", "os.spawn", "os.posix_spawn", "os.startfile", "os.fork",
                                      "os.forkpty", "os.kill", "os.killpg", "os.add_dll_directory" };
        for (const char* d : deny)
            if (std::strcmp(e, d) == 0) return AuditKind::Deny;
        static const char* path0[] = { "os.remove", "os.rmdir", "os.mkdir", "os.chmod", "os.chown", "os.truncate",
                                       "os.utime", "os.chflags", "os.lchflags", "os.mkfifo", "os.mknod", "os.removexattr",
                                       "os.setxattr" };
        for (const char* p : path0)
            if (std::strcmp(e, p) == 0) return AuditKind::PathArg0;
        if (std::strcmp(e, "os.rename") == 0) return AuditKind::PathArg01;
        if (std::strcmp(e, "os.link") == 0 || std::strcmp(e, "os.symlink") == 0) return AuditKind::PathArg1;
        return AuditKind::None;
    }
    if (std::strcmp(e, "subprocess.Popen") == 0 || std::strcmp(e, "_winapi.CreateProcess") == 0 ||
        std::strcmp(e, "_winapi.OpenProcess") == 0 || std::strcmp(e, "_winapi.TerminateProcess") == 0 ||
        std::strcmp(e, "pty.spawn") == 0)
        return AuditKind::Deny;
    if (std::strcmp(e, "_winapi.CreateFile") == 0) return AuditKind::CreateFile;
    if (std::strcmp(e, "shutil.rmtree") == 0 || std::strcmp(e, "shutil.chown") == 0) return AuditKind::PathArg0;
    if (std::strcmp(e, "shutil.move") == 0) return AuditKind::PathArg01;
    if (std::strcmp(e, "shutil.copyfile") == 0 || std::strcmp(e, "shutil.copytree") == 0 ||
        std::strcmp(e, "shutil.copymode") == 0 || std::strcmp(e, "shutil.copystat") == 0 ||
        std::strcmp(e, "shutil.make_archive") == 0 || std::strcmp(e, "shutil.unpack_archive") == 0)
        return AuditKind::PathArg1;
    return AuditKind::None;
}

bool isThirdParty(const PluginRecord& record)
{
    return record.rootKind != QLatin1String("official") && record.rootKind != QLatin1String("builtin");
}

QString normalized(const QString& path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

bool within(const QString& candidate, const QString& root)
{
    if (candidate.isEmpty() || root.isEmpty()) return false;
    const QString prefix = root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/');
    return candidate.compare(root, Qt::CaseInsensitive) == 0 || candidate.startsWith(prefix, Qt::CaseInsensitive);
}

// Resolves symlinks of the existing part so "allowed/../../x" or a link can't step outside.
QString resolvedTarget(const QString& raw)
{
    const QFileInfo info(QDir::current().absoluteFilePath(raw));
    if (info.exists()) return normalized(info.canonicalFilePath());
    QFileInfo parent(info.absolutePath());
    QStringList tail{ info.fileName() };
    while (!parent.exists() && parent.absoluteFilePath() != parent.absolutePath()) {
        tail.prepend(parent.fileName());
        parent = QFileInfo(parent.absolutePath());
    }
    const QString base = parent.exists() ? parent.canonicalFilePath() : parent.absoluteFilePath();
    return normalized(base + QLatin1Char('/') + tail.join(QLatin1Char('/')));
}

// The third-party plugin responsible for the running Python code, if any: the plugin the host is
// executing, or the innermost stack frame that lives in a third-party plugin's folder.
const PluginRecord* responsiblePlugin()
{
    if (!g_host) return nullptr;
    const PluginRecord* current = g_host->manager()->find(g_host->currentPluginId());
    if (current && isThirdParty(*current)) return current;
    QVector<const PluginRecord*> thirdParty;
    for (const PluginRecord& r : g_host->manager()->records())
        if (isThirdParty(r) && !r.installDir.isEmpty()) thirdParty.append(g_host->manager()->find(r.id));
    if (thirdParty.isEmpty()) return nullptr;
    PyFrameObject* frame = PyEval_GetFrame();  // borrowed
    Py_XINCREF(frame);
    for (int depth = 0; frame && depth < 128; ++depth) {
        PyCodeObject* code = PyFrame_GetCode(frame);  // new ref
        QString file;
        if (code) {
            PyObject* name = PyObject_GetAttrString(reinterpret_cast<PyObject*>(code), "co_filename");
            if (name && PyUnicode_Check(name)) file = normalized(QString::fromUtf8(PyUnicode_AsUTF8(name)));
            Py_XDECREF(name);
            Py_DECREF(code);
        }
        PyErr_Clear();
        for (const PluginRecord* r : thirdParty)
            if (r && within(file, normalized(r->installDir))) {
                Py_DECREF(frame);
                return r;
            }
        PyFrameObject* back = PyFrame_GetBack(frame);  // new ref
        Py_DECREF(frame);
        frame = back;
    }
    Py_XDECREF(frame);
    return nullptr;
}

QString pathFromArg(PyObject* obj)
{
    if (!obj || obj == Py_None || PyLong_Check(obj)) return {};  // file descriptors: already-open files
    PyObject* fs = nullptr;
    if (!PyUnicode_FSDecoder(obj, &fs)) {
        PyErr_Clear();
        return {};
    }
    QString out = QString::fromUtf8(PyUnicode_AsUTF8(fs));
    Py_DECREF(fs);
    PyErr_Clear();
    return out;
}

bool isWriteOpen(PyObject* args)
{
    // ("open", (path, mode, flags)): builtins.open passes mode; os.open passes mode None + flags.
    PyObject* mode = PyTuple_Size(args) > 1 ? PyTuple_GetItem(args, 1) : nullptr;
    PyObject* flags = PyTuple_Size(args) > 2 ? PyTuple_GetItem(args, 2) : nullptr;
    if (mode && PyUnicode_Check(mode)) {
        const char* m = PyUnicode_AsUTF8(mode);
        if (m && std::strpbrk(m, "wax+")) return true;
    }
    if (flags && PyLong_Check(flags)) {
        const long f = PyLong_AsLong(flags);
        PyErr_Clear();
        // O_WRONLY | O_RDWR | O_APPEND | O_CREAT | O_TRUNC (same values on Windows and POSIX for the first two)
#ifdef _WIN32
        if (f & (0x0001 | 0x0002 | 0x0008 | 0x0100 | 0x0200)) return true;
#else
        if (f & (0x0001 | 0x0002 | 0x0400 | 0x0040 | 0x0200)) return true;
#endif
    }
    return false;
}

bool writeAllowed(const QString& rawPath, const PluginRecord& plugin)
{
    if (rawPath.isEmpty()) return true;
    const QString target = resolvedTarget(rawPath);
    QStringList roots{ normalized(QFileInfo(plugin.installDir).canonicalFilePath()),
                       normalized(QStandardPaths::writableLocation(QStandardPaths::TempLocation)),
                       normalized(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)) };
    for (QString& root : roots) {
        const QString canon = QFileInfo(root).canonicalFilePath();
        if (!canon.isEmpty()) root = normalized(canon);
        if (within(target, root)) return true;
    }
    return false;
}

int confinementHook(const char* event, PyObject* args, void*)
{
    const AuditKind kind = classifyEvent(event);
    if (kind == AuditKind::None || !g_host) return 0;
    if (kind == AuditKind::OpenWrite && !isWriteOpen(args)) return 0;  // reads (and every import) stay cheap
    const PluginRecord* plugin = responsiblePlugin();
    if (!plugin) return 0;

    QString blockedPath;
    bool deny = false;
    auto arg = [&](Py_ssize_t i) { return i < PyTuple_Size(args) ? PyTuple_GetItem(args, i) : nullptr; };
    switch (kind) {
    case AuditKind::Deny: deny = true; break;
    case AuditKind::OpenWrite: {
        const QString p = pathFromArg(arg(0));
        if (!writeAllowed(p, *plugin)) deny = true, blockedPath = p;
        break;
    }
    case AuditKind::CreateFile: {
        PyObject* access = arg(1);
        const unsigned long a = access && PyLong_Check(access) ? PyLong_AsUnsignedLong(access) : 0;
        PyErr_Clear();
        const QString p = pathFromArg(arg(0));
        if ((a & (0x40000000UL | 0x10000000UL | 0x00010000UL)) && !writeAllowed(p, *plugin))  // GENERIC_WRITE/ALL, DELETE
            deny = true, blockedPath = p;
        break;
    }
    case AuditKind::PathArg0:
    case AuditKind::PathArg1:
    case AuditKind::PathArg01: {
        QList<Py_ssize_t> idx;
        if (kind != AuditKind::PathArg1) idx << 0;
        if (kind != AuditKind::PathArg0) idx << 1;
        for (Py_ssize_t i : idx) {
            const QString p = pathFromArg(arg(i));
            if (!writeAllowed(p, *plugin)) {
                deny = true;
                blockedPath = p;
                break;
            }
        }
        break;
    }
    case AuditKind::None: break;
    }
    if (!deny) return 0;

    ++g_blocked;
    const QString what = QString::fromLatin1(event) + (blockedPath.isEmpty() ? QString() : QStringLiteral(" ") + blockedPath);
    const QString message = QStringLiteral("CHARONOS blocked %1 for third-party plugin %2").arg(what, plugin->id);
    // Note it in the plugin's own log (and the host log) without re-entering Python. Byte-code
    // cache writes outside the plugin (e.g. the SDK's __pycache__) are refused silently: Python
    // simply skips caching, and logging them would only be noise.
    if (!blockedPath.contains(QLatin1String("__pycache__"))) g_host->logBlocked(plugin->id, message);
    PyErr_SetString(PyExc_PermissionError, message.toUtf8().constData());
    return -1;
}

}  // namespace

bool installPluginConfinement()
{
    if (g_hookInstalled) return true;
    if (PySys_AddAuditHook(confinementHook, nullptr) != 0) {
        PyErr_Clear();
        return false;
    }
    g_hookInstalled = true;
    return true;
}

int pluginConfinementBlockCount()
{
    return g_blocked.load();
}

}  // namespace charonos::plugins

PYBIND11_EMBEDDED_MODULE(_charonos, m)
{
    using namespace charonos::plugins;

    py::class_<SourceMeta>(m, "SourceMeta")
        .def(py::init<>())
        .def_property_readonly("id", [](const SourceMeta& s) { return s.id.toStdString(); })
        .def_property_readonly("file_name", [](const SourceMeta& s) { return s.fileName.toStdString(); })
        .def_property_readonly("width", [](const SourceMeta& s) { return s.width; })
        .def_property_readonly("height", [](const SourceMeta& s) { return s.height; })
        .def_property_readonly("fps", [](const SourceMeta& s) { return s.fps; })
        .def_property_readonly("frame_count", [](const SourceMeta& s) { return s.frameCount; })
        .def_property_readonly("duration", [](const SourceMeta& s) { return s.duration; })
        .def_property_readonly("codec", [](const SourceMeta& s) { return s.codec.toStdString(); })
        .def_property_readonly("pixel_format", [](const SourceMeta& s) { return s.pixelFormat.toStdString(); })
        .def_property_readonly("decoder", [](const SourceMeta& s) { return s.decoderName.toStdString(); })
        .def_property_readonly("variable_frame_rate", [](const SourceMeta& s) { return s.variableFrameRate; })
        .def_property_readonly("has_audio", [](const SourceMeta& s) { return s.hasAudio; })
        .def_property_readonly("start_time", [](const SourceMeta& s) { return s.startTime; });

    py::class_<HostContext>(m, "HostContext")
        .def(py::init<>())
        .def_property_readonly("current_frame", [](const HostContext& c) { return c.currentFrame; })
        .def_property_readonly("total_frames", [](const HostContext& c) { return c.totalFrames; })
        .def_property_readonly("fps", [](const HostContext& c) { return c.fps; })
        .def_property_readonly("playing", [](const HostContext& c) { return c.playing; })
        .def_property_readonly("project_name", [](const HostContext& c) { return c.projectName.toStdString(); })
        .def_property_readonly("session_name", [](const HostContext& c) { return c.sessionName.toStdString(); })
        .def_property_readonly("sources", [](const HostContext& c) {
            py::list list;
            for (const SourceMeta& source : c.sources) list.append(source);
            return list;
        });

    auto app = m.def_submodule("app");
    app.def("version", [] {
#ifdef FRAMEREVIEW_VERSION
        return FRAMEREVIEW_VERSION;
#else
        return "1.2.7";
#endif
    });
    app.def("api_version", [] { return 1; });
    app.def("host_version", [] { return "1.2.7"; });
    app.def("plugin_id", [] { return g_pluginId.toStdString(); });
    app.def("plugin_name", [] { return pluginName().toStdString(); });
    app.def("plugin_version", [] { return pluginVersion().toStdString(); });
    app.def("plugin_dir", [] { return pluginDir().toStdString(); });
    app.def("log", [](const std::string& message) {
        if (g_host) g_host->log(QString::fromStdString(message));
    });

    auto media = m.def_submodule("media");
    media.def("current_clip", [] { return contextOrEmpty().sources.value(0); });
    media.def("source", [](const std::string& id) {
        const SourceMeta source = sourceOrEmpty(QString::fromStdString(id));
        if (source.id.isEmpty()) throw py::key_error("Unknown source id");
        return source;
    });
    media.def("sources", [] {
        py::list list;
        for (const SourceMeta& source : contextOrEmpty().sources) list.append(source);
        return list;
    });
    media.def("playhead", [] { return contextOrEmpty().currentFrame; });
    media.def("duration", [] { return contextOrEmpty().sources.value(0).duration; });
    media.def("fps", [] { return contextOrEmpty().fps; });
    media.def("open_source", [](const std::string& path) {
        QString error; return g_host && g_host->openSource(QString::fromStdString(path), &error);
    });
    media.def("source_count", [] { return contextOrEmpty().sources.size(); });
    media.def("resolution", [] {
        const SourceMeta source = contextOrEmpty().sources.value(0);
        return py::make_tuple(source.width, source.height);
    });

    auto timeline = m.def_submodule("timeline");
    timeline.def("current_frame", [] { return contextOrEmpty().currentFrame; });
    timeline.def("total_frames", [] { return contextOrEmpty().totalFrames; });
    timeline.def("fps", [] { return contextOrEmpty().fps; });
    timeline.def("playing", [] { return contextOrEmpty().playing; });
    timeline.def("seek", [](qint64 frame) { return g_host && g_host->seek(frame); });
    timeline.def("play", [] { return g_host && g_host->play(); });
    timeline.def("pause", [] { return g_host && g_host->pause(); });
    timeline.def("stop", [] { return g_host && g_host->stop(); });

    auto project = m.def_submodule("project");
    project.def("name", [] { return contextOrEmpty().projectName.toStdString(); });
    project.def("session", [] { return contextOrEmpty().sessionName.toStdString(); });
    project.def("source_count", [] { return contextOrEmpty().sources.size(); });
    project.def("open", [](const std::string& path) { return g_host && g_host->openProject(QString::fromStdString(path)); });
    project.def("save", [](const std::string& path) { return g_host && g_host->saveProject(QString::fromStdString(path)); });

    auto annotation = m.def_submodule("annotation");
    annotation.def("list", [] { return g_host ? pythonFromJson(g_host->listAnnotations()) : py::none(); });
    annotation.def("add", [](py::kwargs kwargs) {
        if (!g_host) return py::object(py::none());
        QJsonObject args;
        for (const auto& item : kwargs) args.insert(QString::fromStdString(py::cast<std::string>(item.first)), jsonFromPython(py::reinterpret_borrow<py::object>(item.second)));
        return py::object(pythonFromJson(g_host->addAnnotation(args)));
    });
    annotation.def("antialiasing", [] {
        if (!g_host) return false;
        return g_host->callTool(QStringLiteral("get_annotation_antialiasing"), QJsonObject{})
            .toObject()
            .value(QStringLiteral("enabled"))
            .toBool();
    });
    annotation.def("set_antialiasing", [](bool enabled) {
        if (!g_host) return false;
        return g_host->callTool(QStringLiteral("set_annotation_antialiasing"),
                                QJsonObject{ { QStringLiteral("enabled"), enabled } })
            .toObject()
            .value(QStringLiteral("enabled"))
            .toBool();
    });

    auto exportApi = m.def_submodule("export");
    exportApi.def("export_frame", [](const std::string& path) {
        return g_host && g_host->exportFrame(QString::fromStdString(path));
    });
    exportApi.def("export_video", [](const std::string& path) {
        return g_host && g_host->exportVideo(QString::fromStdString(path));
    });

    auto commands = m.def_submodule("commands");
    commands.def("register", [](const std::string& name, const std::string& description, py::object callback) {
        if (g_host) g_host->registerCommand(QString::fromStdString(name), QString::fromStdString(description), std::move(callback));
    });
    commands.def("execute", [](const std::string& name, py::dict params) {
        py::object result;
        if (!g_host) result = py::dict{};
        else result = g_host->executeCommand(QString::fromStdString(name), params);
        return result;
    });
    commands.def("has", [](const std::string& name) {
        return g_host && g_host->hasCommand(QString::fromStdString(name));
    });

    auto events = m.def_submodule("events");
    events.def("connect", [](const std::string& name, py::object callback) {
        if (g_host) g_host->connectEvent(QString::fromStdString(name), std::move(callback));
    });

    auto tasks = m.def_submodule("tasks");
    tasks.def("run", [](const std::string& name, py::object function) {
        return g_host ? g_host->runTask(QString::fromStdString(name), std::move(function)) : 0;
    });
    tasks.def("cancel", [](quint64 id) {
        if (g_host) g_host->cancelTask(id);
    });
    tasks.def("progress", [](quint64 id, double value, const std::string& message) {
        if (g_host) g_host->reportTaskProgress(id, value, QString::fromStdString(message));
    });

    auto settings = m.def_submodule("settings");
    settings.def("get", [](const std::string& key, py::object fallback) {
        if (!g_host) return fallback;
        return variantToPython(g_host->settingGet(QString::fromStdString(key), pythonToVariant(fallback)));
    }, py::arg("key"), py::arg("fallback") = py::none());
    settings.def("set", [](const std::string& key, py::object value) {
        if (g_host) g_host->settingSet(QString::fromStdString(key), pythonToVariant(value));
    });
    settings.def("remove", [](const std::string& key) {
        if (g_host) g_host->settingRemove(QString::fromStdString(key));
    });

    auto ui = m.def_submodule("ui");
    ui.def("add_menu_item", [](const std::string& path, const std::string& label, py::object callback) {
        return g_host ? g_host->addMenuItem(QString::fromStdString(path), QString::fromStdString(label), std::move(callback)) : 0;
    });
    ui.def("add_panel", [](const std::string& title) {
        return g_host ? g_host->addDock(QString::fromStdString(title)) : 0;
    });
    ui.def("add_toolbar", [](const std::string& label, py::object callback) {
        return g_host ? g_host->addToolbarAction(QString::fromStdString(label), std::move(callback)) : 0;
    });
    ui.def("add_toolbar_action", [](const std::string& label, py::object callback) {
        return g_host ? g_host->addToolbarAction(QString::fromStdString(label), std::move(callback)) : 0;
    });
    ui.def("add_dock", [](const std::string& title) {
        return g_host ? g_host->addDock(QString::fromStdString(title)) : 0;
    });
    ui.def("add_label", [](quintptr parent, const std::string& text) {
        return g_host ? g_host->addLabel(parent, QString::fromStdString(text)) : 0;
    });
    ui.def("add_button", [](quintptr parent, const std::string& text, py::object callback) {
        return g_host ? g_host->addButton(parent, QString::fromStdString(text), std::move(callback)) : 0;
    });
    ui.def("show_message", [](const std::string& message) {
        if (g_host) g_host->showMessage(QString::fromStdString(message));
    });
}

#else

namespace charonos::plugins {
void setPythonHost(PluginHost*) {}
void setPythonPluginId(const QString&) {}
bool installPluginConfinement() { return false; }
int pluginConfinementBlockCount() { return 0; }
}  // namespace charonos::plugins

#endif