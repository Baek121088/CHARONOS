#include "plugins/NullPluginRuntime.h"

namespace charonos::plugins {

bool NullPluginRuntime::initialize(const PluginRecord&, PluginHost*, QString* error)
{
    if (error) error->clear();
    return true;
}

bool NullPluginRuntime::load(const PluginRecord&, PluginHost*, QString* error)
{
    if (error) error->clear();
    return true;
}

bool NullPluginRuntime::call(const QString&, const QJsonObject&, QJsonObject*, QString* error)
{
    if (error) *error = QStringLiteral("No plugin runtime is built (CHARONOS_PYTHON=OFF or dependencies missing)");
    return false;
}

void NullPluginRuntime::unload(const PluginRecord&) {}

void NullPluginRuntime::shutdown() {}

}  // namespace charonos::plugins