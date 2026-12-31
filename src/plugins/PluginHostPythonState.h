#pragma once

#include <pybind11/pybind11.h>

#include <QHash>
#include <QMutex>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <memory>

class QAction;
class QDockWidget;
class QMenu;

namespace charonos::plugins {

struct PluginHostPythonState {
    struct UiCallback {
        QString pluginId;
        pybind11::object callback;
    };
    struct EventCallback {
        QString pluginId;
        pybind11::object callback;
    };
    struct MenuContribution {
        QPointer<QAction> action;
        QPointer<QMenu> menu;
    };

    QHash<QString, pybind11::object> commands;
    QHash<QString, QString> commandOwners;
    QHash<QString, QStringList> pluginCommands;
    QHash<QString, QVector<EventCallback>> eventCallbacks;
    QHash<QString, UiCallback> uiCallbacks;
    QHash<QString, QVector<quint64>> pluginUiIds;
    QHash<QString, QVector<MenuContribution>> actions;
    QHash<QString, QVector<QPointer<QDockWidget>>> docks;
    struct TaskState {
        QString pluginId;
        pybind11::object function;
        std::shared_ptr<std::atomic<bool>> cancel;
    };
    QHash<quint64, TaskState> tasks;
    quint64 nextTaskId = 1;
    QMutex taskMutex;
};

}  // namespace charonos::plugins