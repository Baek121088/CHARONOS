#pragma once

#include "plugins/PluginTypes.h"

#include <QJsonObject>
#include <QString>

namespace charonos::plugins {

class PluginHost;

// Replaceable runtime boundary. A future isolated worker process can implement
// this without changing PluginManager or the host UI.
class PluginRuntime {
public:
    virtual ~PluginRuntime() = default;

    virtual QString name() const = 0;
    virtual bool initialize(const PluginRecord& record, PluginHost* host, QString* error) = 0;
    virtual bool load(const PluginRecord& record, PluginHost* host, QString* error) = 0;
    virtual bool call(const QString& method, const QJsonObject& params, QJsonObject* result, QString* error) = 0;
    virtual void unload(const PluginRecord& record) = 0;
    virtual void shutdown() = 0;
};

}  // namespace charonos::plugins