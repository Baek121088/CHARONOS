#include "plugins/PluginPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

namespace charonos::plugins {

bool PluginPaths::portable()
{
    if (!qEnvironmentVariable("CHARONOS_SETTINGS_DIR").isEmpty()) return true;
    return QFileInfo::exists(QCoreApplication::applicationDirPath() + QStringLiteral("/portable.ini"));
}

QString PluginPaths::userRoot()
{
    if (portable()) return QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/plugins"));
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) return QDir::homePath() + QStringLiteral("/.charonos/plugins");
    return QDir::cleanPath(base + QStringLiteral("/plugins"));
}

QString PluginPaths::bundledRoot()
{
    return QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/plugins"));
}

QString PluginPaths::rootForKind(const QString& kind)
{
    return QDir::cleanPath(userRoot() + QStringLiteral("/") + kind);
}

QString PluginPaths::installDir(const QString& root, const QString& id)
{
    return QDir::cleanPath(root + QStringLiteral("/") + id);
}

QString PluginPaths::logDir()
{
    return QDir::cleanPath(userRoot() + QStringLiteral("/logs"));
}

QString PluginPaths::logFile(const QString& id)
{
    return QDir::cleanPath(logDir() + QStringLiteral("/") + id + QStringLiteral(".log"));
}

int PluginPaths::kindPriority(const QString& kind)
{
    if (kind == QLatin1String("user")) return 4;
    if (kind == QLatin1String("community")) return 3;
    if (kind == QLatin1String("official")) return 2;
    if (kind == QLatin1String("builtin")) return 1;
    return 0;
}

}  // namespace charonos::plugins