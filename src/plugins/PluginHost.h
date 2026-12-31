#pragma once

#include "plugins/HostContext.h"
#include "plugins/PluginLogger.h"
#include "plugins/PluginManager.h"
#include "plugins/PluginRuntime.h"

#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariant>
#include <QVector>

#include <functional>
#include <memory>

namespace pybind11 {
class object;
class dict;
}  // namespace pybind11

class QMainWindow;
class QMenu;
class QDockWidget;
class QAction;

namespace charonos::plugins {
struct PluginHostPythonState;

class PluginHost : public QObject {
    Q_OBJECT
public:
    using ContextProvider = std::function<HostContext()>;
    using ToolCaller = std::function<QJsonValue(const QString&, const QJsonObject&, QString*)>;

    explicit PluginHost(QObject* parent = nullptr, QString root = QString(),
                        std::unique_ptr<PluginRuntime> runtime = nullptr);
    ~PluginHost() override;

    void setContextProvider(ContextProvider provider) { m_context = std::move(provider); }
    void setToolCaller(ToolCaller caller) { m_toolCaller = std::move(caller); }
    void setMainWindow(QMainWindow* window);
    void scheduleInitialize();
    bool initialize();
    bool discover();
    void shutdown();
    bool isInitialized() const { return m_initialized; }

    bool installArchive(const QString& archivePath, QString* error = nullptr, bool replace = false);
    bool updateArchive(const QString& archivePath, QString* error = nullptr);
    bool setEnabled(const QString& id, bool on, QString* error = nullptr);
    bool uninstall(const QString& id, QString* error = nullptr);

    HostContext context() const;
    PluginManager* manager() { return &m_manager; }
    QVector<PluginRecord> records() const { return m_manager.records(); }
    PluginRecord* find(const QString& id) { return m_manager.find(id); }
    QString runtimeName() const { return m_runtime ? m_runtime->name() : QString(); }
    QString currentPluginId() const { return m_currentPluginId; }

    QJsonValue callTool(const QString& name, const QJsonObject& args, QString* error = nullptr);
    bool callToolOk(const QString& name, const QJsonObject& args, QString* error = nullptr);
    bool openSource(const QString& path, QString* error = nullptr);
    bool seek(qint64 frame, QString* error = nullptr);
    bool play(QString* error = nullptr);
    bool pause(QString* error = nullptr);
    bool stop(QString* error = nullptr);
    bool openProject(const QString& path, QString* error = nullptr);
    bool saveProject(const QString& path, QString* error = nullptr);
    QJsonValue listAnnotations(QString* error = nullptr);
    QJsonValue addAnnotation(const QJsonObject& args, QString* error = nullptr);
    bool exportFrame(const QString& path, QString* error = nullptr);
    bool exportVideo(const QString& path, QString* error = nullptr);

#ifdef CHARONOS_HAVE_PYTHON
    void registerCommand(const QString& name, const QString& description, pybind11::object callback);
    bool hasCommand(const QString& name) const;
    pybind11::object executeCommand(const QString& name, const pybind11::dict& params);
    void connectEvent(const QString& name, pybind11::object callback);
    void emitEvent(const QString& name, const pybind11::dict& payload);

    quint64 runTask(const QString& name, pybind11::object function);
    void cancelTask(quint64 id);
    void reportTaskProgress(quint64 id, double value, const QString& message);

    quint64 addMenuItem(const QString& path, const QString& label, pybind11::object callback);
    quint64 addToolbarAction(const QString& label, pybind11::object callback);
    quintptr addDock(const QString& title);
    quintptr addLabel(quintptr parent, const QString& text);
    quintptr addButton(quintptr parent, const QString& text, pybind11::object callback);
    void showMessage(const QString& message);
    void log(const QString& message);
    // Records an operation refused by the plugin confinement hook (plugin log + host log).
    void logBlocked(const QString& pluginId, const QString& message);

    QVariant settingGet(const QString& key, const QVariant& fallback) const;
    void settingSet(const QString& key, const QVariant& value);
    void settingRemove(const QString& key);
#endif

signals:
    void pluginsChanged();
    void pluginLoaded(const QString& id);
    void pluginFailed(const QString& id, const QString& error);
    void messageRequested(const QString& message);

private:
    bool loadPlugin(const QString& id, QString* error);
    void unloadPlugin(const QString& id);
    PluginLogger& logger(const QString& id);
    void removePluginContributions(const QString& id);
#ifdef CHARONOS_HAVE_PYTHON
    void clearPythonState();
#endif

    std::unique_ptr<PluginRuntime> m_runtime;
    PluginManager m_manager;
    QHash<QString, PluginLogger*> m_loggers;
    ContextProvider m_context;
    ToolCaller m_toolCaller;
    QString m_currentPluginId;
    QMainWindow* m_window = nullptr;
    QPointer<QMenu> m_pluginMenu;
    QVector<QPointer<QDockWidget>> m_docks;
    bool m_initialized = false;
    bool m_shutdown = false;

#ifdef CHARONOS_HAVE_PYTHON
    std::unique_ptr<PluginHostPythonState> m_python;
#endif
};

}  // namespace charonos::plugins