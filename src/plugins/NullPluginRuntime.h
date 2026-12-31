#pragma once

#include "plugins/PluginRuntime.h"

namespace charonos::plugins {

// Lifecycle-only runtime used when Python is not built. It validates the
// manifest lifecycle but never executes plugin code.
class NullPluginRuntime final : public PluginRuntime {
public:
    QString name() const override { return QStringLiteral("null"); }
    bool initialize(const PluginRecord&, PluginHost*, QString* error) override;
    bool load(const PluginRecord&, PluginHost*, QString* error) override;
    bool call(const QString&, const QJsonObject&, QJsonObject*, QString* error) override;
    void unload(const PluginRecord&) override;
    void shutdown() override;
};

}  // namespace charonos::plugins