#ifdef CHARONOS_HAVE_PYTHON
#include <pybind11/embed.h>
#endif
#include "plugins/PythonPluginRuntime.h"
#include "plugins/CharonosBindings.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <cstdio>

namespace charonos::plugins {

#ifdef CHARONOS_HAVE_PYTHON

struct PythonPluginRuntime::Impl {
    ~Impl()
    {
        for (auto it = modules.begin(); it != modules.end(); ++it)
            it.value().release();
        modules.clear();
        delete interpreter;
    }
    pybind11::scoped_interpreter* interpreter = nullptr;
    QHash<QString, pybind11::object> modules;
    QString sdkPath;
};

bool PythonPluginRuntime::initialize(const PluginRecord&, PluginHost* host, QString* error)
{
    if (m_impl) return true;
    try {
        m_impl = new Impl;
        // Installed builds ship their own Python runtime in <exe dir>/python (stdlib zip + extension
        // modules; scripts/package.ps1). Use it in isolated mode so the user does not need Python
        // installed and a system Python (PYTHONHOME/PYTHONPATH, user site) cannot leak in. Developer
        // builds without that folder keep using the Python they were built against.
        const QDir bundledDir(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("python")));
        const QString stdlibZip = bundledDir.filePath(
            QStringLiteral("python%1%2.zip").arg(PY_MAJOR_VERSION).arg(PY_MINOR_VERSION));
        if (QFileInfo::exists(stdlibZip)) {
            PyConfig config;
            PyConfig_InitIsolatedConfig(&config);
            config.write_bytecode = 0;  // Program Files is read-only; the zip is precompiled.
            const std::wstring home = QDir::toNativeSeparators(bundledDir.absolutePath()).toStdWString();
            const std::wstring zip = QDir::toNativeSeparators(stdlibZip).toStdWString();
            PyStatus status = PyConfig_SetString(&config, &config.home, home.c_str());
            if (!PyStatus_Exception(status)) {
                config.module_search_paths_set = 1;
                status = PyWideStringList_Append(&config.module_search_paths, zip.c_str());
            }
            if (!PyStatus_Exception(status))
                status = PyWideStringList_Append(&config.module_search_paths, home.c_str());
            if (PyStatus_Exception(status)) {
                PyConfig_Clear(&config);
                throw std::runtime_error("Could not configure the bundled Python runtime");
            }
            // scoped_interpreter takes ownership of config (clears it).
            m_impl->interpreter = new pybind11::scoped_interpreter(&config, 0, nullptr, false);
        } else {
            m_impl->interpreter = new pybind11::scoped_interpreter;
        }
        const QString envSdk = qEnvironmentVariable("CHARONOS_PLUGIN_SDK");
        m_impl->sdkPath = envSdk.isEmpty()
                              ? QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("sdk"))
                              : envSdk;
        pybind11::module_ sys = pybind11::module_::import("sys");
        pybind11::list pathList = sys.attr("path").cast<pybind11::list>();
        const std::string sdkStd = m_impl->sdkPath.toStdString();
        if (!pathList.contains(pybind11::str(sdkStd)))
            pathList.append(sdkStd);
        setPythonHost(host);
        // Before any plugin code runs: confine third-party plugins (see CharonosBindings.h).
        if (!installPluginConfinement()) {
            if (error) *error = QStringLiteral("Could not install the plugin confinement hook");
            delete m_impl;
            m_impl = nullptr;
            return false;
        }
        pybind11::module_::import("_charonos");
        pybind11::module_::import("charonos");
        return true;
    } catch (const pybind11::error_already_set& errorObj) {
        if (error) *error = QString::fromUtf8(errorObj.what());
        return false;
    } catch (const std::exception& errorObj) {
        if (error) *error = QString::fromUtf8(errorObj.what());
        // The interpreter never started (e.g. a damaged bundled runtime): drop the half-built
        // state so the next attempt retries instead of reporting a dead runtime as initialized.
        if (m_impl && !m_impl->interpreter) {
            delete m_impl;
            m_impl = nullptr;
        }
        return false;
    }
}

bool PythonPluginRuntime::load(const PluginRecord& record, PluginHost* host, QString* error)
{
    if (!m_impl || !m_impl->interpreter) {
        if (error) *error = QStringLiteral("Python runtime is not initialized");
        return false;
    }
    try {
        setPythonHost(host);
        setPythonPluginId(record.id);
        pybind11::module_ sys = pybind11::module_::import("sys");
        pybind11::list pathList = sys.attr("path").cast<pybind11::list>();
        const std::string dirStd = record.installDir.toStdString();
        if (!pathList.contains(pybind11::str(dirStd)))
            pathList.append(dirStd);
        pybind11::object mod = pybind11::module_::import(record.moduleName.toUtf8().constData());
        m_impl->modules.insert(record.id, mod);
        pybind11::object entry = mod.attr(record.attributeName.toUtf8().constData());
        entry();
        return true;
    } catch (const pybind11::error_already_set& errorObj) {
        m_impl->modules.remove(record.id);
        if (error) *error = QString::fromUtf8(errorObj.what());
        return false;
    } catch (const std::exception& errorObj) {
        m_impl->modules.remove(record.id);
        if (error) *error = QString::fromUtf8(errorObj.what());
        return false;
    }
}

bool PythonPluginRuntime::call(const QString& method, const QJsonObject& params, QJsonObject* result, QString* error)
{
    Q_UNUSED(method);
    Q_UNUSED(params);
    Q_UNUSED(result);
    if (error) *error = QStringLiteral("Plugin method calls are Phase 2");
    return false;
}

void PythonPluginRuntime::unload(const PluginRecord& record)
{
    if (m_impl && m_impl->interpreter) {
        pybind11::gil_scoped_acquire acquire;
        setPythonPluginId(record.id);
        auto it = m_impl->modules.find(record.id);
        if (it != m_impl->modules.end()) {
            pybind11::object mod = std::move(it.value());
            m_impl->modules.erase(it);
            try {
                if (mod && pybind11::hasattr(mod, "shutdown"))
                    mod.attr("shutdown")();
            } catch (const pybind11::error_already_set&) {
            }
            try {
                pybind11::module_ sys = pybind11::module_::import("sys");
                pybind11::dict sysModules = sys.attr("modules").cast<pybind11::dict>();
                sysModules.attr("pop")(record.moduleName.toStdString(), pybind11::none());
            } catch (const pybind11::error_already_set&) {
            }
        }
    }
    setPythonPluginId(QString());
}

void PythonPluginRuntime::shutdown()
{
    setPythonHost(nullptr);
    setPythonPluginId(QString());
    // Intentionally leak the interpreter at process shutdown: finalizing Python
    // after Qt has torn down is a known pybind11/Python 3.14 crash path.
    m_impl = nullptr;
}
#else

bool PythonPluginRuntime::initialize(const PluginRecord&, PluginHost*, QString* error)
{
    if (error) *error = QStringLiteral("Python runtime is not built");
    return false;
}

bool PythonPluginRuntime::load(const PluginRecord&, PluginHost*, QString* error)
{
    if (error) *error = QStringLiteral("Python runtime is not built");
    return false;
}

bool PythonPluginRuntime::call(const QString&, const QJsonObject&, QJsonObject*, QString* error)
{
    if (error) *error = QStringLiteral("Python runtime is not built");
    return false;
}

void PythonPluginRuntime::unload(const PluginRecord&) {}
void PythonPluginRuntime::shutdown() {}

#endif

}  // namespace charonos::plugins
