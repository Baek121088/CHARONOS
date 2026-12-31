#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

// Pure, QtCore-only release/update logic so it can be unit-tested without the GUI,
// network or the rest of the application. UpdateChecker owns the network + UI and
// delegates all version/asset decisions here.
namespace ReleaseInfo {

struct Release {
    QString tag;        // "v1.2.0" as published
    QString version;    // "1.2.0" (tag without the leading "v")
    QString name;
    QString notes;      // Markdown
    QString page;       // release page (from the configured repository, never API data)
    QString assetName;  // the download for this edition and platform (may be empty)
    QString assetUrl;
    qint64 assetSize = 0;
    QString sumsName;   // "SHA256SUMS.txt" when the release ships one
    QString sumsUrl;    // validated download URL for the checksums file (may be empty)
};

// -1 / 0 / 1 like strcmp. A leading "v"/"V" is ignored, and a pre-release suffix
// ("-beta") sorts before the matching stable version. Comparison is numeric per
// component (1.10.0 > 1.9.9), never alphabetical.
int compareVersions(const QString& a, const QString& b);

// True only when the latest published version is strictly newer than the installed
// one. Equal or older (a downgrade) is never an update.
bool isNewer(const QString& latest, const QString& current);

// Picks this edition's download from a release's asset names (installer, or the APK
// on Android). Returns -1 when none matches.
int pickAsset(const QStringList& names, bool lite, bool android);

// Parses a GitHub release JSON object. On success returns a filled Release and leaves
// *error empty. On failure returns an empty Release and sets *error. Draft and
// pre-release releases are rejected so a stable check never offers them.
Release parseRelease(const QByteArray& json, bool lite, bool android, QString* error);

// The version this build reports (CHARONOS_SEMVER).
QString currentVersion();

} // namespace ReleaseInfo