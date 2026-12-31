#ifdef CHARONOS_HAVE_PYTHON
#include "plugins/PluginHostPythonState.h"
#endif
#include "plugins/PluginHost.h"

#include "plugins/NullPluginRuntime.h"
#include "plugins/PluginPaths.h"
#include "plugins/PluginInstaller.h"
#include "plugins/PluginManifest.h"

#ifdef CHARONOS_HAVE_PYTHON
#include "plugins/CharonosBindings.h"
#include "plugins/PythonPluginRuntime.h"
#endif

#include <QJsonArray>
#include <QTimer>
#include <algorithm>
#include <cstdio>
#ifdef CHARONOS_HAVE_PYTHON
#include "plugins/PluginSettings.h"
#include <QAction>
#include <QDockWidget>
#include <QLabel>
#include <QMainWindow>
#include <QMenuBar>
#include <QMenu>
#include <QPushButton>
#include <QStatusBar>
#include <QThreadPool>
#include <QVBoxLayout>
#include <pybind11/pybind11.h>
#endif

namespace charonos::plugins {
namespace {

std::unique_ptr<PluginRuntime> makeRuntime()
{
#ifdef CHARONOS_HAVE_PYTHON
    return std::make_unique<PythonPluginRuntime>();
#else
    return std::make_unique<NullPluginRuntime>();
#endif
}

class ScopedPluginContext {
public:
    ScopedPluginContext(QString& hostSlot, const QString& pluginId)
        : m_slot(hostSlot)
        , m_prev(hostSlot)
    {
        m_slot = pluginId;
#ifdef CHARONOS_HAVE_PYTHON
        setPythonPluginId(pluginId);
#endif
    }
    ~ScopedPluginContext()
    {
        m_slot = m_prev;
#ifdef CHARONOS_HAVE_PYTHON
        setPythonPluginId(m_prev);
#endif
    }

private:
    QString& m_slot;
    QString m_prev;
};

#ifdef CHARONOS_HAVE_PYTHON
QStringList normalizeMenuSubpath(const QString& path, const QString& label)
{
    QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (QString& part : parts) part = part.trimmed();
    parts.removeAll(QString());
    // m_pluginMenu is already mounted at Tools -> Plugins; strip redundant leading prefixes.
    while (!parts.isEmpty()) {
        const QString lower = parts.first().toLower();
        if (lower == QStringLiteral("tools") || lower == QString::fromUtf8("도구") ||
            lower == QStringLiteral("plugins") || lower == QString::fromUtf8("플러그인")) {
            parts.removeFirst();
        } else {
            break;
        }
    }
    // If the final segment repeats the action label itself, avoid creating a redundant single-item submenu.
    if (!parts.isEmpty() && parts.last().compare(label.trimmed(), Qt::CaseInsensitive) == 0)
        parts.removeLast();
    return parts;
}

void pruneEmptySubmenus(QMenu* menu, QMenu* rootPluginMenu)
{
    while (menu && menu != rootPluginMenu && menu->isEmpty()) {
        QMenu* parentMenu = qobject_cast<QMenu*>(menu->parentWidget());
        delete menu;
        menu = parentMenu;
    }
}
#endif

}  // namespace

PluginHost::PluginHost(QObject* parent, QString root, std::unique_ptr<PluginRuntime> runtime)
    : QObject(parent)
    , m_runtime(runtime ? std::move(runtime) : makeRuntime())
    , m_manager(std::move(root))
#ifdef CHARONOS_HAVE_PYTHON
    , m_python(std::make_unique<PluginHostPythonState>())
#endif
{
}

PluginHost::~PluginHost()
{
    shutdown();
}

void PluginHost::setMainWindow(QMainWindow* window)
{
    m_window = window;
}

void PluginHost::scheduleInitialize()
{
    QTimer::singleShot(0, this, [this] { initialize(); });
}

bool PluginHost::discover()
{
    QString error;
    if (!m_manager.discover(&error)) {
        logger(QStringLiteral("host")).error(QStringLiteral("discover: ") + error);
        return false;
    }
    for (const QString& warning : m_manager.warnings()) logger(QStringLiteral("host")).warn(warning);
    emit pluginsChanged();
    return true;
}

bool PluginHost::initialize()
{
    if (m_shutdown) return false;
    if (m_initialized) return true;
    m_initialized = true;
    QString error;
    if (!m_manager.discover(&error)) {
        logger(QStringLiteral("host")).error(QStringLiteral("discover: ") + error);
    }
    for (const QString& warning : m_manager.warnings())
        logger(QStringLiteral("host")).warn(warning);
    for (const PluginRecord& record : m_manager.records()) {
        if (!record.enabled || record.loaded) continue;
        QString loadError;
        if (!loadPlugin(record.id, &loadError)) {
            // A failed plugin is contained; startup continues.
            logger(record.id).error(loadError);
            emit pluginFailed(record.id, loadError);
        }
    }
    emit pluginsChanged();
#ifdef CHARONOS_HAVE_PYTHON
    if (Py_IsInitialized() && !m_python->eventCallbacks.value(QStringLiteral("startup")).isEmpty())
        emitEvent(QStringLiteral("startup"), pybind11::dict{});
#endif
    return true;
}

void PluginHost::shutdown()
{
    if (m_shutdown) return;
    m_shutdown = true;
    if (!m_initialized && m_manager.records().isEmpty()) {
        if (m_runtime) m_runtime->shutdown();
#ifdef CHARONOS_HAVE_PYTHON
        clearPythonState();
#endif
        return;
    }
#ifdef CHARONOS_HAVE_PYTHON
    if (Py_IsInitialized() && !m_python->eventCallbacks.value(QStringLiteral("shutdown")).isEmpty())
        emitEvent(QStringLiteral("shutdown"), pybind11::dict{});
#endif
    for (const PluginRecord& record : m_manager.records())
        if (record.loaded) unloadPlugin(record.id);
#ifdef CHARONOS_HAVE_PYTHON
    clearPythonState();
#endif
    if (m_runtime) m_runtime->shutdown();
    m_initialized = false;
#ifdef CHARONOS_HAVE_PYTHON
    for (QPointer<QDockWidget>& dock : m_docks)
        if (dock) delete dock;
    m_docks.clear();
    if (m_pluginMenu) {
        delete m_pluginMenu;
        m_pluginMenu.clear();
    }
#endif
    qDeleteAll(m_loggers);
    m_loggers.clear();
}

bool PluginHost::loadPlugin(const QString& id, QString* error)
{
    PluginRecord* record = m_manager.find(id);
    if (!record || !record->enabled) {
        if (error) *error = QStringLiteral("Plugin is not enabled: ") + id;
        return false;
    }
    if (record->loaded) return true;
    QString runtimeError;
    {
        ScopedPluginContext scope(m_currentPluginId, id);
        if (!m_runtime->initialize(*record, this, &runtimeError) ||
            !m_runtime->load(*record, this, &runtimeError)) {
            removePluginContributions(id);
            m_manager.markFailed(id, runtimeError);
            if (error) *error = runtimeError;
            return false;
        }
    }
    m_manager.markLoaded(id);
    logger(id).info(QStringLiteral("loaded ") + record->version);
    emit pluginLoaded(id);
    emit pluginsChanged();
    return true;
}

void PluginHost::unloadPlugin(const QString& id)
{
    PluginRecord* record = m_manager.find(id);
    if (!record) return;
    const bool wasLoaded = record->loaded;
    removePluginContributions(id);
    if (wasLoaded) {
        ScopedPluginContext scope(m_currentPluginId, id);
        m_runtime->unload(*record);
    }
    if (m_currentPluginId == id) m_currentPluginId.clear();
    m_manager.markUnloaded(id);
    logger(id).info(QStringLiteral("unloaded"));
    emit pluginsChanged();
}

bool PluginHost::installArchive(const QString& archivePath, QString* error, bool replace)
{
    if (!m_manager.install(archivePath, error, replace)) return false;
    logger(QStringLiteral("host")).info(QStringLiteral("installed archive"));
    if (m_initialized) {
        for (const PluginRecord& record : m_manager.records()) {
            if (!record.enabled || record.loaded) continue;
            QString loadError;
            if (!loadPlugin(record.id, &loadError)) {
                logger(record.id).error(loadError);
                emit pluginFailed(record.id, loadError);
            }
        }
    }
    emit pluginsChanged();
    return true;
}

bool PluginHost::updateArchive(const QString& archivePath, QString* error)
{
    PluginManifest manifest;
    if (!PluginInstaller::readManifest(archivePath, &manifest, error)) return false;
    PluginRecord* record = m_manager.find(manifest.id);
    if (!record) {
        if (error) *error = QStringLiteral("Plugin is not installed: ") + manifest.id;
        return false;
    }
    const QString id = record->id;
    const bool wasEnabled = record->enabled;
    const bool wasLoaded = record->loaded;
    if (wasLoaded) unloadPlugin(id);
    if (!m_manager.install(archivePath, error, true)) {
        if (wasEnabled) {
            QString loadError;
            if (!loadPlugin(id, &loadError)) logger(id).error(loadError);
        }
        return false;
    }
    if (wasEnabled) {
        QString loadError;
        if (!loadPlugin(id, &loadError)) {
            logger(id).error(loadError);
            emit pluginFailed(id, loadError);
        }
    }
    emit pluginsChanged();
    return true;
}

bool PluginHost::setEnabled(const QString& id, bool on, QString* error)
{
    if (!m_manager.setEnabled(id, on, error)) return false;
    if (!on) {
        unloadPlugin(id);
    } else {
        if (!m_initialized) {
            m_initialized = true;
            QString discoverError;
            m_manager.discover(&discoverError);
        }
        QString loadError;
        if (!loadPlugin(id, &loadError)) {
            logger(id).error(loadError);
            emit pluginFailed(id, loadError);
        }
    }
    emit pluginsChanged();
    return true;
}

bool PluginHost::uninstall(const QString& id, QString* error)
{
    unloadPlugin(id);
    if (!m_manager.uninstall(id, error)) return false;
    delete m_loggers.take(id);
    logger(QStringLiteral("host")).info(QStringLiteral("uninstalled ") + id);
    emit pluginsChanged();
    return true;
}

HostContext PluginHost::context() const
{
    return m_context ? m_context() : HostContext{};
}

#ifdef CHARONOS_HAVE_PYTHON
void PluginHost::registerCommand(const QString& name, const QString& description, pybind11::object callback)
{
    Q_UNUSED(description);
    m_python->commands.insert(name, std::move(callback));
    m_python->commandOwners.insert(name, m_currentPluginId);
    if (!m_python->pluginCommands[m_currentPluginId].contains(name))
        m_python->pluginCommands[m_currentPluginId].append(name);
}

bool PluginHost::hasCommand(const QString& name) const
{
    return m_python->commands.contains(name);
}

pybind11::object PluginHost::executeCommand(const QString& name, const pybind11::dict& params)
{
    pybind11::dict result;
    auto it = m_python->commands.find(name);
    if (it == m_python->commands.end()) {
        result["error"] = QStringLiteral("Unknown command: ") + name;
        return result;
    }
    const QString owner = m_python->commandOwners.value(name, m_currentPluginId);
    pybind11::gil_scoped_acquire acquire;
    ScopedPluginContext scope(m_currentPluginId, owner);
    try {
        pybind11::object value = it.value()(params);
        return value;
    } catch (const pybind11::error_already_set& error) {
        result["error"] = QString::fromUtf8(error.what());
    } catch (const std::exception& error) {
        result["error"] = QString::fromUtf8(error.what());
    }
    return result;
}

void PluginHost::connectEvent(const QString& name, pybind11::object callback)
{
    m_python->eventCallbacks[name].append(PluginHostPythonState::EventCallback{ m_currentPluginId, std::move(callback) });
}

void PluginHost::emitEvent(const QString& name, const pybind11::dict& payload)
{
    if (!Py_IsInitialized()) return;
    const auto callbacks = m_python->eventCallbacks.value(name);
    if (callbacks.isEmpty()) return;
    pybind11::gil_scoped_acquire acquire;
    for (const auto& entry : callbacks) {
        ScopedPluginContext scope(m_currentPluginId, entry.pluginId);
        try {
            entry.callback(payload);
        } catch (const pybind11::error_already_set& error) {
            logger(entry.pluginId.isEmpty() ? QStringLiteral("host") : entry.pluginId)
                .error(QString::fromUtf8(error.what()));
        }
    }
}

quint64 PluginHost::runTask(const QString& name, pybind11::object function)
{
    const quint64 id = m_python->nextTaskId++;
    const QString owner = m_currentPluginId;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    {
        QMutexLocker lock(&m_python->taskMutex);
        m_python->tasks.insert(id, PluginHostPythonState::TaskState{ owner, std::move(function), cancel });
    }
    QThreadPool::globalInstance()->start([this, id, name, cancel] {
        pybind11::gil_scoped_acquire acquire;
        if (cancel->load()) {
            // Cancelled before it started: drop the entry (and the plugin's callable) here, under
            // the GIL, or it stays in the map for the rest of the session.
            QMutexLocker lock(&m_python->taskMutex);
            m_python->tasks.remove(id);
            return;
        }
        try {
            pybind11::object function;
            QString taskOwner;
            {
                QMutexLocker lock(&m_python->taskMutex);
                auto it = m_python->tasks.find(id);
                if (it == m_python->tasks.end()) return;
                function = it.value().function;
                taskOwner = it.value().pluginId;
            }
            ScopedPluginContext scope(m_currentPluginId, taskOwner);
            function();
        } catch (const pybind11::error_already_set& error) {
            Q_UNUSED(name);
            Q_UNUSED(error);
        } catch (const std::exception& error) {
            Q_UNUSED(name);
            Q_UNUSED(error);
        }
        QMutexLocker lock(&m_python->taskMutex);
        m_python->tasks.remove(id);
    });
    return id;
}

void PluginHost::cancelTask(quint64 id)
{
    QMutexLocker lock(&m_python->taskMutex);
    auto it = m_python->tasks.find(id);
    if (it != m_python->tasks.end()) it.value().cancel->store(true);
}

void PluginHost::reportTaskProgress(quint64 id, double value, const QString& message)
{
    Q_UNUSED(id);
    logger(m_currentPluginId.isEmpty() ? QStringLiteral("host") : m_currentPluginId)
        .info(QStringLiteral("task progress %1%: %2").arg(value).arg(message));
}

quint64 PluginHost::addMenuItem(const QString& path, const QString& label, pybind11::object callback)
{
    if (!m_pluginMenu && m_window) {
        QMenu* base = nullptr;
        for (QAction* action : m_window->menuBar()->actions()) {
            const QString text = action->text().remove(QLatin1Char('&')).toLower();
            if (!action->menu()) continue;
            if (text.contains(QStringLiteral("tools")) || text.contains(QString::fromUtf8("도구"))) {
                base = action->menu();
                break;
            }
        }
        if (!base) {
            for (QAction* action : m_window->menuBar()->actions()) {
                const QString text = action->text().remove(QLatin1Char('&')).toLower();
                if (action->menu() && (text.contains(QStringLiteral("edit")) || text.contains(QString::fromUtf8("편집")))) {
                    base = action->menu();
                    break;
                }
            }
        }
        if (base) {
            m_pluginMenu = base->findChild<QMenu*>(QStringLiteral("PluginMenu"), Qt::FindDirectChildrenOnly);
            if (!m_pluginMenu) {
                m_pluginMenu = base->addMenu(QStringLiteral("Plugins"));
                m_pluginMenu->setObjectName(QStringLiteral("PluginMenu"));
            }
        }
    }
    if (!m_pluginMenu) return 0;
    QMenu* menu = m_pluginMenu.data();
    const QStringList parts = normalizeMenuSubpath(path, label);
    for (const QString& part : parts) {
        QMenu* submenu = menu->findChild<QMenu*>(part, Qt::FindDirectChildrenOnly);
        if (!submenu) {
            submenu = menu->addMenu(part);
            submenu->setObjectName(part);
        }
        menu = submenu;
    }
    QAction* action = menu->addAction(label);
    const quint64 id = m_python->nextTaskId++;
    const QString owner = m_currentPluginId;
    m_python->uiCallbacks.insert(QString::number(id), PluginHostPythonState::UiCallback{ owner, std::move(callback) });
    m_python->actions[owner].append(PluginHostPythonState::MenuContribution{ action, menu });
    m_python->pluginUiIds[owner].append(id);
    QObject::connect(action, &QAction::triggered, this, [this, id] {
        auto it = m_python->uiCallbacks.find(QString::number(id));
        if (it == m_python->uiCallbacks.end()) return;
        const QString cbOwner = it.value().pluginId;
        pybind11::object cb = it.value().callback;
        pybind11::gil_scoped_acquire acquire;
        ScopedPluginContext scope(m_currentPluginId, cbOwner);
        try {
            cb();
        } catch (const pybind11::error_already_set& error) {
            logger(cbOwner.isEmpty() ? QStringLiteral("host") : cbOwner).error(QString::fromUtf8(error.what()));
        }
    });
    return id;
}

quint64 PluginHost::addToolbarAction(const QString& label, pybind11::object callback)
{
    return addMenuItem(QStringLiteral("Plugins"), label, std::move(callback));
}

quintptr PluginHost::addDock(const QString& title)
{
    if (!m_window) return 0;
    auto* dock = new QDockWidget(title, m_window);
    auto* widget = new QWidget(dock);
    auto* layout = new QVBoxLayout(widget);
    layout->setContentsMargins(0, 0, 0, 0);
    dock->setWidget(widget);
    m_window->addDockWidget(Qt::RightDockWidgetArea, dock);
    m_docks.append(dock);
    m_python->docks[m_currentPluginId].append(dock);
    return reinterpret_cast<quintptr>(widget);
}

quintptr PluginHost::addLabel(quintptr parent, const QString& text)
{
    auto* widget = reinterpret_cast<QWidget*>(parent);
    if (!widget) return 0;
    auto* label = new QLabel(text, widget);
    if (auto* layout = qobject_cast<QVBoxLayout*>(widget->layout())) layout->addWidget(label);
    return reinterpret_cast<quintptr>(label);
}

quintptr PluginHost::addButton(quintptr parent, const QString& text, pybind11::object callback)
{
    auto* widget = reinterpret_cast<QWidget*>(parent);
    if (!widget) return 0;
    auto* button = new QPushButton(text, widget);
    if (auto* layout = qobject_cast<QVBoxLayout*>(widget->layout())) layout->addWidget(button);
    const quint64 id = m_python->nextTaskId++;
    const QString owner = m_currentPluginId;
    m_python->uiCallbacks.insert(QString::number(id), PluginHostPythonState::UiCallback{ owner, std::move(callback) });
    m_python->pluginUiIds[owner].append(id);
    QObject::connect(button, &QPushButton::clicked, this, [this, id] {
        auto it = m_python->uiCallbacks.find(QString::number(id));
        if (it == m_python->uiCallbacks.end()) return;
        const QString cbOwner = it.value().pluginId;
        pybind11::object cb = it.value().callback;
        pybind11::gil_scoped_acquire acquire;
        ScopedPluginContext scope(m_currentPluginId, cbOwner);
        try {
            cb();
        } catch (const pybind11::error_already_set& error) {
            logger(cbOwner.isEmpty() ? QStringLiteral("host") : cbOwner).error(QString::fromUtf8(error.what()));
        }
    });
    return reinterpret_cast<quintptr>(button);
}

void PluginHost::log(const QString& message)
{
    logger(m_currentPluginId.isEmpty() ? QStringLiteral("host") : m_currentPluginId).info(message);
}

void PluginHost::logBlocked(const QString& pluginId, const QString& message)
{
    logger(pluginId).warn(message);
    logger(QStringLiteral("host")).warn(message);
}

void PluginHost::showMessage(const QString& message)
{
    emit messageRequested(message);
    if (m_window) {
        if (auto* bar = m_window->findChild<QStatusBar*>(QString(), Qt::FindDirectChildrenOnly)) {
            bar->showMessage(message, 5000);
        } else if (receivers(SIGNAL(messageRequested(QString))) == 0) {
            m_window->statusBar()->showMessage(message, 5000);
        }
    }
}

QVariant PluginHost::settingGet(const QString& key, const QVariant& fallback) const
{
    return PluginSettings(m_currentPluginId).value(key, fallback);
}

void PluginHost::settingSet(const QString& key, const QVariant& value)
{
    PluginSettings(m_currentPluginId).setValue(key, value);
}

void PluginHost::settingRemove(const QString& key)
{
    PluginSettings(m_currentPluginId).remove(key);
}

void PluginHost::removePluginContributions(const QString& id)
{
    {
        // Queued background tasks of a plugin that is being turned off must not start afterwards.
        QMutexLocker lock(&m_python->taskMutex);
        for (auto it = m_python->tasks.begin(); it != m_python->tasks.end(); ++it)
            if (it.value().pluginId == id) it.value().cancel->store(true);
    }
    const auto contributions = m_python->actions.take(id);
    for (const auto& item : contributions) {
        QPointer<QMenu> menu = item.menu;
        if (item.action) delete item.action;
        pruneEmptySubmenus(menu.data(), m_pluginMenu.data());
    }
    if (m_pluginMenu && m_pluginMenu->isEmpty()) {
        delete m_pluginMenu;
        m_pluginMenu.clear();
    }
    for (QPointer<QDockWidget>& dock : m_python->docks.take(id)) {
        m_docks.removeAll(dock);
        if (dock) delete dock;
    }
    for (quint64 uiId : m_python->pluginUiIds.take(id)) m_python->uiCallbacks.remove(QString::number(uiId));
    for (const QString& cmd : m_python->pluginCommands.take(id)) {
        if (m_python->commandOwners.value(cmd) == id) {
            m_python->commands.remove(cmd);
            m_python->commandOwners.remove(cmd);
        }
    }
    for (auto it = m_python->eventCallbacks.begin(); it != m_python->eventCallbacks.end();) {
        auto& vec = it.value();
        vec.erase(std::remove_if(vec.begin(), vec.end(),
                                 [&id](const PluginHostPythonState::EventCallback& entry) { return entry.pluginId == id; }),
                  vec.end());
        if (vec.isEmpty()) it = m_python->eventCallbacks.erase(it);
        else ++it;
    }
}

void PluginHost::clearPythonState()
{
    const QStringList actionIds = m_python->actions.keys();
    for (const QString& id : actionIds) removePluginContributions(id);
    const QStringList dockIds = m_python->docks.keys();
    for (const QString& id : dockIds) removePluginContributions(id);
    if (Py_IsInitialized()) {
        pybind11::gil_scoped_acquire acquire;
        m_python->commands.clear();
        m_python->commandOwners.clear();
        m_python->pluginCommands.clear();
        m_python->eventCallbacks.clear();
        m_python->uiCallbacks.clear();
        m_python->pluginUiIds.clear();
        QMutexLocker lock(&m_python->taskMutex);
        m_python->tasks.clear();
    } else {
        m_python->commandOwners.clear();
        m_python->pluginCommands.clear();
        m_python->pluginUiIds.clear();
    }
    m_currentPluginId.clear();
}
#else
void PluginHost::removePluginContributions(const QString&) {}
#endif

QJsonValue PluginHost::callTool(const QString& name, const QJsonObject& args, QString* error)
{
    if (!m_toolCaller) {
        if (error) *error = QStringLiteral("Host tool bridge is not available");
        return {};
    }
    return m_toolCaller(name, args, error);
}

bool PluginHost::callToolOk(const QString& name, const QJsonObject& args, QString* error)
{
    // Host tools report failure through the error string (their return value is a null
    // QJsonValue then, not an undefined one), so success is "no error". Refusals -- e.g. a
    // path outside the project / Documents -- are noted in the calling plugin's log.
    QString local;
    const QJsonValue result = callTool(name, args, &local);
    if (error) *error = local;
    const bool ok = local.isEmpty() && !result.isUndefined();
    if (!ok)
        logger(m_currentPluginId.isEmpty() ? QStringLiteral("host") : m_currentPluginId)
            .warn(name + QStringLiteral(" refused: ") + (local.isEmpty() ? QStringLiteral("no result") : local));
    return ok;
}

bool PluginHost::openSource(const QString& path, QString* error)
{
    QJsonArray paths;
    paths.append(path);
    return callToolOk(QStringLiteral("open_media"), QJsonObject{ { QStringLiteral("paths"), paths } }, error);
}

bool PluginHost::seek(qint64 frame, QString* error)
{
    return callToolOk(QStringLiteral("go_to_frame"), QJsonObject{ { QStringLiteral("frame"), double(frame) } }, error);
}

bool PluginHost::play(QString* error)
{
    return callToolOk(QStringLiteral("playback"), QJsonObject{ { QStringLiteral("action"), QStringLiteral("play") } }, error);
}

bool PluginHost::pause(QString* error)
{
    return callToolOk(QStringLiteral("playback"), QJsonObject{ { QStringLiteral("action"), QStringLiteral("pause") } }, error);
}

bool PluginHost::stop(QString* error)
{
    return callToolOk(QStringLiteral("playback"), QJsonObject{ { QStringLiteral("action"), QStringLiteral("pause") } }, error);
}

bool PluginHost::openProject(const QString& path, QString* error)
{
    return callToolOk(QStringLiteral("open_project"),
                     QJsonObject{ { QStringLiteral("path"), path }, { QStringLiteral("discard_changes"), true } }, error);
}

bool PluginHost::saveProject(const QString& path, QString* error)
{
    return callToolOk(QStringLiteral("save_project"),
                     QJsonObject{ { QStringLiteral("path"), path }, { QStringLiteral("overwrite"), true } }, error);
}

QJsonValue PluginHost::listAnnotations(QString* error)
{
    return callTool(QStringLiteral("list_annotations"), QJsonObject{}, error);
}

QJsonValue PluginHost::addAnnotation(const QJsonObject& args, QString* error)
{
    return callTool(QStringLiteral("add_annotation"), args, error);
}

bool PluginHost::exportFrame(const QString& path, QString* error)
{
    return callToolOk(QStringLiteral("export_frame"), QJsonObject{ { QStringLiteral("path"), path } }, error);
}

bool PluginHost::exportVideo(const QString& path, QString* error)
{
    return callToolOk(QStringLiteral("export_animation"), QJsonObject{ { QStringLiteral("path"), path } }, error);
}

PluginLogger& PluginHost::logger(const QString& id)
{
    PluginLogger*& slot = m_loggers[id];
    if (!slot) slot = new PluginLogger(id, m_manager.root());
    return *slot;
}

}  // namespace charonos::plugins
