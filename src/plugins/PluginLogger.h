#pragma once

#include <QMutex>
#include <QString>

// Per-plugin log file under the user plugin dir. Never writes to the console.
class PluginLogger {
public:
    explicit PluginLogger(QString id, QString root = QString());

    void info(const QString& message) { write(QStringLiteral("INFO"), message); }
    void warn(const QString& message) { write(QStringLiteral("WARN"), message); }
    void error(const QString& message) { write(QStringLiteral("ERROR"), message); }

    QString path() const { return m_path; }

private:
    void write(const QString& level, const QString& message);

    QString m_path;
    QMutex m_mutex;
};