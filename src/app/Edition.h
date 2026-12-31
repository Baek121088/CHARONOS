#pragma once

#include <QString>

// Which build this is. The Lite edition (CHARONOS_LITE) leaves out the multi-track timeline
// editor, the motion graph and the AI / MCP integration; the project file format is the same.
namespace Edition {

#ifdef CHARONOS_LITE
constexpr bool lite = true;
#else
constexpr bool lite = false;
#endif

inline QString productName() { return lite ? QStringLiteral("CHARONOS Lite") : QStringLiteral("CHARONOS"); }
// QSettings application name: Lite keeps its own layout and preferences.
inline QString settingsName() { return lite ? QStringLiteral("CHARONOS-Lite") : QStringLiteral("CHARONOS"); }

// Releases (and the update check) live in this repository. CMake injects CHARONOS_REPOSITORY
// (default: Baek121088/CHARONOS); override it with -DCHARONOS_REPOSITORY=owner/name for a fork.
#ifndef CHARONOS_REPOSITORY
#define CHARONOS_REPOSITORY "Baek121088/CHARONOS"
#endif
inline QString repository() { return QStringLiteral(CHARONOS_REPOSITORY); }
inline QString releasesPage() { return QStringLiteral("https://github.com/%1/releases").arg(repository()); }
inline QString downloadPage() { return QStringLiteral("https://baek121088.github.io/CHARONOS/#download"); }

} // namespace Edition

