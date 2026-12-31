#include "plugins/PluginSettings.h"

#include <QMetaType>
#include <QSettings>

namespace {

QString sanitizeKey(const QString& key)
{
    QString clean = key.trimmed();
    clean.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (clean.startsWith(QLatin1Char('/'))) clean.remove(0, 1);
    // Reject path traversal segments so a plugin cannot escape its values subgroup.
    const QStringList parts = clean.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList safe;
    safe.reserve(parts.size());
    for (const QString& part : parts) {
        if (part == QStringLiteral(".") || part == QStringLiteral("..")) continue;
        safe.append(part);
    }
    return safe.join(QLatin1Char('/'));
}

QVariant coerceToFallbackType(const QVariant& raw, const QVariant& fallback)
{
    if (!raw.isValid() || raw.isNull() || !fallback.isValid() || fallback.isNull())
        return raw;
    if (raw.typeId() == fallback.typeId())
        return raw;
    // QSettings (INI / Windows Registry) reads stored booleans and numbers back as QString.
    // Without coercing against the fallback's type, Python sees "false" (truthy!) instead of False.
    if (raw.typeId() == QMetaType::QString) {
        switch (fallback.typeId()) {
        case QMetaType::Bool: {
            const QString s = raw.toString().trimmed().toLower();
            if (s == QStringLiteral("true") || s == QStringLiteral("1") || s == QStringLiteral("yes"))
                return QVariant(true);
            if (s == QStringLiteral("false") || s == QStringLiteral("0") || s == QStringLiteral("no") || s.isEmpty())
                return QVariant(false);
            return QVariant(raw.toBool());
        }
        case QMetaType::Int: {
            bool ok = false;
            const int v = raw.toInt(&ok);
            return ok ? QVariant(v) : raw;
        }
        case QMetaType::LongLong: {
            bool ok = false;
            const qint64 v = raw.toLongLong(&ok);
            return ok ? QVariant(v) : raw;
        }
        case QMetaType::Double: {
            bool ok = false;
            const double v = raw.toDouble(&ok);
            return ok ? QVariant(v) : raw;
        }
        default:
            break;
        }
    }
    return raw;
}

}  // namespace

PluginSettings::PluginSettings(QString id)
    : m_id(std::move(id))
    , m_group(QStringLiteral("plugins/") + m_id)
{
}

bool PluginSettings::enabled() const
{
    QSettings settings;
    return settings.value(m_group + QStringLiteral("/enabled"), false).toBool();
}

void PluginSettings::setEnabled(bool on)
{
    QSettings settings;
    settings.setValue(m_group + QStringLiteral("/enabled"), on);
    settings.sync();
}

QString PluginSettings::version() const
{
    QSettings settings;
    return settings.value(m_group + QStringLiteral("/version")).toString();
}

void PluginSettings::setVersion(const QString& version)
{
    QSettings settings;
    settings.setValue(m_group + QStringLiteral("/version"), version);
    settings.sync();
}

QVariant PluginSettings::value(const QString& key, const QVariant& fallback) const
{
    const QString safeKey = sanitizeKey(key);
    if (safeKey.isEmpty()) return fallback;
    QSettings settings;
    // Isolate plugin-owned keys under /values/ so keys like "enabled" or "version"
    // never collide with host-owned lifecycle metadata (plugins/<id>/enabled).
    const QString fullKey = m_group + QStringLiteral("/values/") + safeKey;
    if (!settings.contains(fullKey)) return fallback;
    return coerceToFallbackType(settings.value(fullKey, fallback), fallback);
}

void PluginSettings::setValue(const QString& key, const QVariant& value)
{
    const QString safeKey = sanitizeKey(key);
    if (safeKey.isEmpty()) return;
    QSettings settings;
    settings.setValue(m_group + QStringLiteral("/values/") + safeKey, value);
    settings.sync();
}

void PluginSettings::remove(const QString& key)
{
    const QString safeKey = sanitizeKey(key);
    if (safeKey.isEmpty()) return;
    QSettings settings;
    settings.remove(m_group + QStringLiteral("/values/") + safeKey);
    settings.sync();
}

void PluginSettings::clear()
{
    QSettings settings;
    settings.remove(m_group);
    settings.sync();
}