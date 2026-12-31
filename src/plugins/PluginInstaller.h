#pragma once

#include <QString>

namespace charonos::plugins {

// Installs .chplugin archives (ZIP) with bounded, traversal-safe extraction.
// The installer never touches user data outside the plugin's own directory.
class PluginManifest;

// Declared outside the class: a nested struct with default member initializers cannot be used
// as a default argument inside its enclosing class under clang (Android NDK, clang-tidy).
struct PluginInstallerLimits {
    qint64 maxFileBytes = 64LL << 20;
    qint64 maxTotalBytes = 256LL << 20;
    int maxEntries = 10000;
};

class PluginInstaller {
public:
    using Limits = PluginInstallerLimits;

    explicit PluginInstaller(Limits limits = Limits{});

    // Installs into <userDir>/<id>. On failure the previous install is kept.
    // Returns the installed id through installedId when non-null.
    bool install(const QString& archivePath, const QString& userDir, QString* error,
                 bool replace = false, QString* installedId = nullptr);

    static bool safeRelativePath(const QString& name, QString* cleaned = nullptr);
    static bool readManifest(const QString& archivePath, PluginManifest* manifest, QString* error);

private:
    Limits m_limits;
};

}  // namespace charonos::plugins