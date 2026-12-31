#pragma once

#include "plugins/PluginInstaller.h"
#include "plugins/PluginTypes.h"

#include <QString>
#include <QStringList>
#include <QVector>

namespace charonos::plugins {

// Discovers installed manifests, tracks enable/disable and owns install/uninstall.
// It never loads Python or touches widgets.
class PluginManager {
public:
    explicit PluginManager(QString root = QString());

    QString root() const { return m_root; }
    QString userDir() const;
    QString packagesDir() const;
    struct LocalPackage { QString path; QString id; QString name; QString version; QString description; QString author; };
    QVector<LocalPackage> localPackages() const;

    bool discover(QString* error = nullptr);
    bool install(const QString& archivePath, QString* error = nullptr, bool replace = false);
    bool setEnabled(const QString& id, bool on, QString* error = nullptr);
    bool uninstall(const QString& id, QString* error = nullptr);

    PluginRecord* find(const QString& id);
    const PluginRecord* find(const QString& id) const;
    QVector<PluginRecord> records() const { return m_records; }

    void markLoaded(const QString& id);
    void markFailed(const QString& id, const QString& message);
    void markUnloaded(const QString& id);

    QStringList warnings() const { return m_warnings; }
    QStringList duplicateIds() const { return m_duplicateIds; }

private:
    bool readRecord(const QString& directory, const QString& kind, PluginRecord* record, QString* error);
    QString kindRoot(const QString& kind) const;

    QString m_root;
    bool m_customRoot = false;
    QVector<PluginRecord> m_records;
    PluginInstaller m_installer;
    QStringList m_warnings;
    QStringList m_duplicateIds;
};

}  // namespace charonos::plugins