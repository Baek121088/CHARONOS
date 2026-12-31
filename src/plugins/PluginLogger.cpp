#include "plugins/PluginLogger.h"

#include "plugins/PluginPaths.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

using namespace charonos::plugins;

namespace {

QString sanitize(const QString& text)
{
    QString out = text;
    out.replace(QLatin1Char('\r'), QLatin1Char(' '));
    out.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (out.size() > 1000) out.truncate(1000);
    return out;
}

}  // namespace

PluginLogger::PluginLogger(QString id, QString root)
    : m_path(root.isEmpty() ? PluginPaths::logFile(id)
                            : QDir::cleanPath(root + QStringLiteral("/logs/") + id + QStringLiteral(".log")))
{
}

void PluginLogger::write(const QString& level, const QString& message)
{
    QMutexLocker lock(&m_mutex);
    const QDir dir = QFileInfo(m_path).absoluteDir();
    if (!dir.exists() && !QDir().mkpath(dir.absolutePath())) return;

    QFile file(m_path);
    if (file.size() > (1 << 20)) {
        file.close();
        const QString rotated = m_path + QStringLiteral(".1");
        QFile::remove(rotated);
        QDir().rename(m_path, rotated);
    }
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) return;
    const QString line = QDateTime::currentDateTime().toString(Qt::ISODate) + QStringLiteral(" ") + level +
                         QStringLiteral(" ") + sanitize(message) + QStringLiteral("\n");
    file.write(line.toUtf8());
}