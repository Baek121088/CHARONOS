#pragma once

#include <QString>
#include <QStringList>

// Shared plugin types. No Qt widget, FFmpeg or MainWindow dependency.
namespace charonos::plugins {

enum class PluginState {
    Discovered,
    Installed,
    Enabled,
    Loaded,
    Disabled,
    Failed,
    Uninstalled,
};

QString pluginStateName(PluginState state);

struct PluginRecord {
    QString id;
    QString name;
    QString version;
    int apiVersion = 0;
    QString hostMinVersion;
    QString entryPoint;
    QString moduleName;
    QString attributeName;
    QStringList permissions;
    QString description;
    QString author;
    QString installDir;
    QString rootKind;  // user / community / official / builtin
    bool enabled = false;
    bool loaded = false;
    PluginState state = PluginState::Discovered;
    QString lastError;
};

}  // namespace charonos::plugins