#include "plugins/PluginManifest.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace charonos::plugins {
namespace {

bool parseEntryPoint(const QString& text, QString* moduleName, QString* attributeName)
{
    const int colon = text.indexOf(QLatin1Char(':'));
    if (colon <= 0 || colon >= text.size() - 1) return false;
    const QString module = text.left(colon);
    const QString attribute = text.mid(colon + 1);
    if (module.isEmpty() || attribute.isEmpty()) return false;
    const QStringList moduleParts = module.split(QLatin1Char('.'));
    for (const QString& part : moduleParts) {
        if (part.isEmpty()) return false;
        if (!part.at(0).isLetter() && part.at(0) != QLatin1Char('_')) return false;
        for (const QChar& ch : part)
            if (!ch.isLetterOrNumber() && ch != QLatin1Char('_')) return false;
    }
    if (!attribute.at(0).isLetter() && attribute.at(0) != QLatin1Char('_')) return false;
    for (const QChar& ch : attribute)
        if (!ch.isLetterOrNumber() && ch != QLatin1Char('_')) return false;
    *moduleName = module;
    *attributeName = attribute;
    return true;
}

}  // namespace

bool PluginManifest::parseSemver(const QString& text, int parts[3])
{
    const QStringList pieces = text.split(QLatin1Char('.'));
    if (pieces.size() != 3) return false;
    for (int i = 0; i < 3; ++i) {
        if (pieces[i].isEmpty() || pieces[i].size() > 9) return false;
        if (pieces[i].size() > 1 && pieces[i].at(0) == QLatin1Char('0')) return false;
        bool ok = false;
        const int value = pieces[i].toInt(&ok);
        if (!ok || value < 0) return false;
        parts[i] = value;
    }
    return true;
}

int PluginManifest::compareSemver(const QString& a, const QString& b)
{
    int left[3]{}, right[3]{};
    if (!parseSemver(a, left)) return -1;
    if (!parseSemver(b, right)) return 1;
    for (int i = 0; i < 3; ++i) {
        if (left[i] < right[i]) return -1;
        if (left[i] > right[i]) return 1;
    }
    return 0;
}

PluginManifest PluginManifest::fromFile(const QString& path, QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot open manifest.json");
        return {};
    }
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!document.isObject()) {
        if (error) *error = QStringLiteral("manifest.json is not a JSON object: ") + parseError.errorString();
        return {};
    }
    return fromJson(document.object(), error);
}

PluginManifest PluginManifest::fromJson(const QJsonObject& object, QString* error)
{
    PluginManifest manifest;
    manifest.id = object.value(QStringLiteral("id")).toString().trimmed();
    manifest.name = object.value(QStringLiteral("name")).toString().trimmed();
    manifest.version = object.value(QStringLiteral("version")).toString().trimmed();
    manifest.apiVersion = object.value(QStringLiteral("api_version")).toInt(0);
    manifest.hostMinVersion = object.value(QStringLiteral("host_min_version")).toString().trimmed();
    manifest.entryPoint = object.value(QStringLiteral("entry_point")).toString().trimmed();
    const QJsonArray permissions = object.value(QStringLiteral("permissions")).toArray();
    for (const QJsonValue& value : permissions)
        if (value.isString()) manifest.permissions.append(value.toString());
    // Optional store metadata; never required, bounded so a manifest can't flood the UI.
    manifest.description = object.value(QStringLiteral("description")).toString().simplified().left(500);
    manifest.author = object.value(QStringLiteral("author")).toString().simplified().left(128);

    if (!valid(manifest, error)) return {};
    if (!parseEntryPoint(manifest.entryPoint, &manifest.moduleName, &manifest.attributeName)) {
        if (error) *error = QStringLiteral("entry_point must be module:attribute");
        return {};
    }
    return manifest;
}

bool PluginManifest::valid(const PluginManifest& manifest, QString* error)
{
    auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    static const QRegularExpression idPattern(QStringLiteral("^[a-z0-9][a-z0-9.-]{1,63}$"));
    if (manifest.id.isEmpty() || !idPattern.match(manifest.id).hasMatch())
        return fail(QStringLiteral("id must match [a-z0-9][a-z0-9.-]{1,63}"));
    if (manifest.name.isEmpty() || manifest.name.size() > 128)
        return fail(QStringLiteral("name must be 1..128 characters"));
    int versionParts[3]{};
    if (!parseSemver(manifest.version, versionParts))
        return fail(QStringLiteral("version must be MAJOR.MINOR.PATCH"));
    if (manifest.apiVersion != kApiVersion)
        return fail(QStringLiteral("api_version must be 1"));
    int hostParts[3]{};
    if (!parseSemver(manifest.hostMinVersion, hostParts))
        return fail(QStringLiteral("host_min_version must be MAJOR.MINOR.PATCH"));
    int currentParts[3]{};
    if (!parseSemver(QString::fromLatin1(kHostVersion), currentParts)) return fail(QStringLiteral("internal host version"));
    if (compareSemver(manifest.hostMinVersion, QString::fromLatin1(kHostVersion)) > 0)
        return fail(QStringLiteral("host_min_version is newer than this CHARONOS"));
    if (manifest.entryPoint.isEmpty()) return fail(QStringLiteral("entry_point is required"));
    return true;
}

}  // namespace charonos::plugins