#include "ReleaseInfo.h"

#include "Edition.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QUrl>

#include <algorithm>

namespace ReleaseInfo {
namespace {

QList<int> versionParts(QString v, QString* suffix)
{
    v = v.trimmed();
    if (v.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) v.remove(0, 1);
    const int dash = v.indexOf(QLatin1Char('-'));
    if (suffix) *suffix = dash >= 0 ? v.mid(dash + 1) : QString();
    if (dash >= 0) v.truncate(dash);
    QList<int> parts;
    for (const QString& p : v.split(QLatin1Char('.'))) parts << p.toInt();
    while (parts.size() < 3) parts << 0;
    return parts;
}

} // namespace

QString currentVersion() { return QStringLiteral(CHARONOS_SEMVER); }

int compareVersions(const QString& a, const QString& b)
{
    QString sa, sb;
    const QList<int> pa = versionParts(a, &sa), pb = versionParts(b, &sb);
    for (int i = 0; i < std::max(pa.size(), pb.size()); ++i) {
        const int x = pa.value(i), y = pb.value(i);
        if (x != y) return x < y ? -1 : 1;
    }
    // 1.2.0-beta < 1.2.0
    if (sa.isEmpty() != sb.isEmpty()) return sa.isEmpty() ? 1 : -1;
    return QString::compare(sa, sb, Qt::CaseInsensitive) < 0 ? -1 : (sa == sb ? 0 : 1);
}

bool isNewer(const QString& latest, const QString& current)
{
    return compareVersions(latest, current) > 0;
}

int pickAsset(const QStringList& names, bool lite, bool android)
{
    for (int i = 0; i < names.size(); ++i) {
        const QString n = names[i].toLower();
        const bool isLite = n.contains(QLatin1String("lite"));
        if (android) {
            if (n.endsWith(QLatin1String(".apk"))) return i;
            continue;
        }
        if (isLite == lite && n.endsWith(QLatin1String(".exe")) && n.contains(QLatin1String("setup"))) return i;
    }
    if (android) return -1;
    for (int i = 0; i < names.size(); ++i) {  // no installer: the portable ZIP of this edition
        const QString n = names[i].toLower();
        if (n.contains(QLatin1String("lite")) == lite && n.contains(QLatin1String("win64")) && n.endsWith(QLatin1String(".zip"))) return i;
    }
    return -1;
}

Release parseRelease(const QByteArray& json, bool lite, bool android, QString* error)
{
    Release r;
    QJsonParseError pe{};
    const QJsonObject o = QJsonDocument::fromJson(json, &pe).object();
    if (pe.error != QJsonParseError::NoError || !o.contains(QLatin1String("tag_name"))) {
        if (error) *error = o.value(QLatin1String("message")).toString(QStringLiteral("Unexpected reply from GitHub"));
        return r;
    }
    // A stable update check must never offer a draft or pre-release build.
    if (o.value(QLatin1String("draft")).toBool() || o.value(QLatin1String("prerelease")).toBool()) {
        if (error) *error = QStringLiteral("The latest release is a draft or pre-release");
        return r;
    }
    r.tag = o.value(QLatin1String("tag_name")).toString();
    r.version = r.tag.startsWith(QLatin1Char('v'), Qt::CaseInsensitive) ? r.tag.mid(1) : r.tag;
    r.name = o.value(QLatin1String("name")).toString(r.tag);
    r.notes = o.value(QLatin1String("body")).toString();
    // Do not open a release-controlled URL from API data.
    r.page = Edition::releasesPage();
    const QJsonArray assets = o.value(QLatin1String("assets")).toArray();
    QStringList names;
    for (const QJsonValue& a : assets) names << a.toObject().value(QLatin1String("name")).toString();
    // A release-controlled URL is only trusted when it is an https github.com URL that points at
    // this repository, this tag and the exact asset name.
    auto validatedUrl = [&](const QString& assetName) -> QString {
        const QString expectedPath = QStringLiteral("/%1/releases/download/%2/%3")
                                         .arg(Edition::repository(), r.tag, QString::fromLatin1(QUrl::toPercentEncoding(assetName)));
        for (const QJsonValue& a : assets) {
            const QJsonObject ao = a.toObject();
            if (ao.value(QStringLiteral("name")).toString() != assetName) continue;
            const QUrl u(ao.value(QStringLiteral("browser_download_url")).toString());
            if (u.scheme() == QLatin1String("https") && u.host() == QLatin1String("github.com") &&
                u.path(QUrl::FullyEncoded) == expectedPath)
                return u.toString(QUrl::FullyEncoded);
        }
        return {};
    };
    if (const int i = pickAsset(names, lite, android); i >= 0) {
        const QJsonObject a = assets[i].toObject();
        r.assetName = names[i];
        r.assetUrl = validatedUrl(r.assetName);
        r.assetSize = qint64(a.value(QLatin1String("size")).toDouble());
    }
    // Checksums let the download be verified before the installer is launched.
    for (const QString& candidate : { QStringLiteral("SHA256SUMS.txt"), QStringLiteral("SHA256SUMS") }) {
        if (!names.contains(candidate, Qt::CaseInsensitive)) continue;
        r.sumsName = candidate;
        r.sumsUrl = validatedUrl(candidate);
        break;
    }
    return r;
}

} // namespace ReleaseInfo