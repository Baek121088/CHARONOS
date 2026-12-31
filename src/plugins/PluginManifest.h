#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace charonos::plugins {

// Parsed and validated plugin.json manifest. No filesystem or runtime access.
class PluginManifest {
public:
    static constexpr int kApiVersion = 1;
    static constexpr const char* kHostVersion = "1.2.7";

    static PluginManifest fromFile(const QString& path, QString* error);
    static PluginManifest fromJson(const QJsonObject& object, QString* error);
    static bool valid(const PluginManifest& manifest, QString* error);
    static int compareSemver(const QString& a, const QString& b);

    QString id;
    QString name;
    QString version;
    int apiVersion = 0;
    QString hostMinVersion;
    QString entryPoint;
    QString moduleName;
    QString attributeName;
    QStringList permissions;
    QString description;  // optional, shown in the Plugin Manager (<= 500 chars)
    QString author;       // optional (<= 128 chars)

private:
    static bool parseSemver(const QString& text, int parts[3]);
};

}  // namespace charonos::plugins