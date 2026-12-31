#include "plugins/PluginTypes.h"

namespace charonos::plugins {

QString pluginStateName(PluginState state)
{
    switch (state) {
    case PluginState::Discovered: return QStringLiteral("discovered");
    case PluginState::Installed: return QStringLiteral("installed");
    case PluginState::Enabled: return QStringLiteral("enabled");
    case PluginState::Loaded: return QStringLiteral("loaded");
    case PluginState::Disabled: return QStringLiteral("disabled");
    case PluginState::Failed: return QStringLiteral("failed");
    case PluginState::Uninstalled: return QStringLiteral("uninstalled");
    }
    return QStringLiteral("unknown");
}

}  // namespace charonos::plugins