#pragma once

#include <QString>
#include <QVariant>

// Isolated per-plugin settings. The group is always plugins/<id>; a plugin
// cannot read or write another plugin's group through this class.
class PluginSettings {
public:
    explicit PluginSettings(QString id);

    bool enabled() const;
    void setEnabled(bool on);

    QString version() const;
    void setVersion(const QString& version);

    QVariant value(const QString& key, const QVariant& fallback = QVariant()) const;
    void setValue(const QString& key, const QVariant& value);
    void remove(const QString& key);
    void clear();
    QString group() const { return m_group; }

private:
    QString m_id;
    QString m_group;
};