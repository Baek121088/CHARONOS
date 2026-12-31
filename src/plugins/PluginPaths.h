#pragma once

#include <QString>

// User-writable plugin locations. The install directory is never used.
namespace charonos::plugins {

class PluginPaths {
public:
    static bool portable();
    static QString userRoot();
    static QString bundledRoot();
    static QString rootForKind(const QString& kind);
    static QString installDir(const QString& root, const QString& id);
    static QString logDir();
    static QString logFile(const QString& id);
    static int kindPriority(const QString& kind);
};

}  // namespace charonos::plugins