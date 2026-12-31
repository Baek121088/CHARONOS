#pragma once

#include <QString>

namespace charonos::plugins {

class PluginHost;

// Defined in CharonosBindings.cpp. The embedded module is named _charonos;
// the shipped Python package charonos re-exports its namespaces.
void setPythonHost(PluginHost* host);
void setPythonPluginId(const QString& id);

// Defence in depth for third-party (non-official) Python plugins. Installs a CPython audit hook
// (PEP 578) once per process. While code from a user / community plugin is running -- the host
// is executing that plugin, or any frame on the Python stack comes from its folder -- the hook
// refuses: starting processes (subprocess, os.system/exec/spawn/startfile, _winapi.CreateProcess),
// native code (ctypes), registry writes (winreg), and creating / changing / deleting files outside
// the plugin's own folder, the temp folder and Documents. Reads, imports and networking are not
// restricted. This is NOT a sandbox (audit hooks can't stop every escape); the primary control
// remains the explicit install consent, and plugins are installed disabled until the user turns
// them on. Returns false when the hook could not be installed.
bool installPluginConfinement();
// Number of operations refused since start-up (QA / tests).
int pluginConfinementBlockCount();

}  // namespace charonos::plugins