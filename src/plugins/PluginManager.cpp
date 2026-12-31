#include "plugins/PluginManager.h"

#include "plugins/PluginManifest.h"
#include "plugins/PluginPaths.h"
#include "plugins/PluginSettings.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>

namespace charonos::plugins {

PluginManager::PluginManager(QString root)
    : m_root(root.isEmpty() ? PluginPaths::userRoot() : QDir::cleanPath(root))
    , m_customRoot(!root.isEmpty())
{
}

QString PluginManager::userDir() const
{
    return kindRoot(QStringLiteral("user"));
}

QString PluginManager::kindRoot(const QString& kind) const
{
    return QDir::cleanPath(m_root + QStringLiteral("/") + kind);
}

bool PluginManager::readRecord(const QString& directory, const QString& kind, PluginRecord* record, QString* error)
{
    QString manifestError;
    const PluginManifest manifest =
        PluginManifest::fromFile(QDir(directory).filePath(QStringLiteral("manifest.json")), &manifestError);
    if (manifest.id.isEmpty()) {
        if (error) *error = manifestError;
        return false;
    }
    record->id = manifest.id;
    record->name = manifest.name;
    record->version = manifest.version;
    record->apiVersion = manifest.apiVersion;
    record->hostMinVersion = manifest.hostMinVersion;
    record->entryPoint = manifest.entryPoint;
    record->moduleName = manifest.moduleName;
    record->attributeName = manifest.attributeName;
    record->permissions = manifest.permissions;
    record->description = manifest.description;
    record->author = manifest.author;
    record->installDir = QDir::cleanPath(directory);
    record->rootKind = kind;
    record->enabled = PluginSettings(manifest.id).enabled();
    record->state = record->enabled ? PluginState::Enabled : PluginState::Installed;
    return true;
}

QString PluginManager::packagesDir() const
{
    return QDir::cleanPath(m_root + QStringLiteral("/packages"));
}

QVector<PluginManager::LocalPackage> PluginManager::localPackages() const
{
    QVector<LocalPackage> out;
    const QDir dir(packagesDir());
    if (!dir.exists()) return out;
    const QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.zip"), QStringLiteral("*.chplugin")}, QDir::Files, QDir::Name);
    for (const QFileInfo& file : files) {
        PluginManifest manifest;
        QString error;
        if (!PluginInstaller::readManifest(file.absoluteFilePath(), &manifest, &error)) continue;
        out.append({file.absoluteFilePath(), manifest.id, manifest.name, manifest.version, manifest.description, manifest.author});
    }
    return out;
}
bool PluginManager::discover(QString* error)
{
    QHash<QString, PluginRecord> previous;
    for (const PluginRecord& rec : m_records)
        previous.insert(rec.id, rec);

    m_records.clear();
    m_warnings.clear();
    m_duplicateIds.clear();

    auto scanDir = [&](const QString& dirPath, const QString& kind) {
        const QDir dir(dirPath);
        if (!dir.exists()) return;
        const QFileInfoList children = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo& child : children) {
            if (child.fileName().startsWith(QLatin1Char('.'))) continue;
            PluginRecord record;
            QString readError;
            if (!readRecord(child.absoluteFilePath(), kind, &record, &readError)) {
                m_warnings.append(kind + QStringLiteral("/") + child.fileName() + QStringLiteral(": ") + readError);
                continue;
            }
            PluginRecord* existing = find(record.id);
            if (!existing) {
                m_records.append(record);
                continue;
            }
            const int oldPriority = PluginPaths::kindPriority(existing->rootKind);
            const int newPriority = PluginPaths::kindPriority(kind);
            bool replace = newPriority > oldPriority;
            if (newPriority == oldPriority)
                replace = PluginManifest::compareSemver(record.version, existing->version) > 0;
            if (!m_duplicateIds.contains(record.id)) m_duplicateIds.append(record.id);
            if (replace) *existing = record;
        }
    };

    const QString bundled = PluginPaths::bundledRoot();
    if (!m_customRoot && !bundled.isEmpty() && QDir::cleanPath(bundled).compare(m_root, Qt::CaseInsensitive) != 0) {
        scanDir(QDir::cleanPath(bundled + QStringLiteral("/builtin")), QStringLiteral("builtin"));
        scanDir(QDir::cleanPath(bundled + QStringLiteral("/official")), QStringLiteral("official"));
    }

    const QStringList kinds{ QStringLiteral("builtin"), QStringLiteral("official"),
                             QStringLiteral("community"), QStringLiteral("user") };
    for (const QString& kind : kinds)
        scanDir(kindRoot(kind), kind);
    // Preserve live runtime state for already-loaded plugins so re-discovery (e.g. installing
    // another plugin) does not forget that an existing plugin is already active.
    for (PluginRecord& record : m_records) {
        auto it = previous.constFind(record.id);
        if (it == previous.constEnd()) continue;
        if (it->loaded && record.enabled) {
            record.loaded = true;
            record.state = PluginState::Loaded;
            record.lastError.clear();
        } else if (it->state == PluginState::Failed && !it->lastError.isEmpty()) {
            record.state = PluginState::Failed;
            record.lastError = it->lastError;
        }
    }
    return true;
}

bool PluginManager::install(const QString& archivePath, QString* error, bool replace)
{
    QString installedId;
    if (!m_installer.install(archivePath, userDir(), error, replace, &installedId)) return false;
    QString discoverError;
    if (!discover(&discoverError)) {
        if (error) *error = discoverError;
        return false;
    }
    return find(installedId) != nullptr;
}

bool PluginManager::setEnabled(const QString& id, bool on, QString* error)
{
    PluginRecord* record = find(id);
    if (!record) {
        if (error) *error = QStringLiteral("Plugin not found: ") + id;
        return false;
    }
    PluginSettings settings(id);
    settings.setEnabled(on);
    if (!on && record->state == PluginState::Loaded) record->state = PluginState::Disabled;
    else record->state = on ? PluginState::Enabled : PluginState::Disabled;
    record->enabled = on;
    return true;
}

bool PluginManager::uninstall(const QString& id, QString* error)
{
    PluginRecord* record = find(id);
    if (!record) {
        if (error) *error = QStringLiteral("Plugin not found: ") + id;
        return false;
    }
    if (record->rootKind == QLatin1String("official") || record->rootKind == QLatin1String("builtin")) {
        if (error) *error = QStringLiteral("Official plugins cannot be uninstalled; disable them instead.");
        return false;
    }
    const QString directory = record->installDir;
    if (!QDir(directory).removeRecursively()) {
        if (error) *error = QStringLiteral("Cannot remove plugin directory");
        return false;
    }
    for (int i = 0; i < m_records.size(); ++i) {
        if (m_records[i].id == id) {
            m_records[i].state = PluginState::Uninstalled;
            m_records.remove(i);
            break;
        }
    }
    return true;
}

PluginRecord* PluginManager::find(const QString& id)
{
    for (PluginRecord& record : m_records)
        if (record.id == id) return &record;
    return nullptr;
}

const PluginRecord* PluginManager::find(const QString& id) const
{
    for (const PluginRecord& record : m_records)
        if (record.id == id) return &record;
    return nullptr;
}

void PluginManager::markLoaded(const QString& id)
{
    if (PluginRecord* record = find(id)) {
        record->state = PluginState::Loaded;
        record->loaded = true;
        record->lastError.clear();
    }
}

void PluginManager::markFailed(const QString& id, const QString& message)
{
    if (PluginRecord* record = find(id)) {
        record->state = PluginState::Failed;
        record->loaded = false;
        record->lastError = message;
    }
}

void PluginManager::markUnloaded(const QString& id)
{
    if (PluginRecord* record = find(id)) {
        record->loaded = false;
        record->state = record->enabled ? PluginState::Enabled : PluginState::Disabled;
    }
}

}  // namespace charonos::plugins