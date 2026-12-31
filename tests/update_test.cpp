// Update / version-comparison regression test (console).
//
// Exercises the real shipped logic in ReleaseInfo (the same code UpdateChecker uses):
//   - numeric per-component comparison (never alphabetical)
//   - "v"/"V" tag prefix
//   - pre-release ordering (1.2.0-beta < 1.2.0)
//   - the update decision for every required scenario (no false "up to date", no downgrade)
//   - draft / pre-release rejection
//   - malformed / API-error handling (an error is never "up to date")
//   - asset picking for the installer / APK
//
// Exit code 0 = all checks passed.

#include "app/ReleaseInfo.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <cstdio>

static int g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

#define CHECK_EQ(a, b)                                                         \
    do {                                                                       \
        const auto _a = (a);                                                   \
        const auto _b = (b);                                                   \
        if (!(_a == _b)) {                                                     \
            std::printf("FAIL %s:%d  %s == %s\n", __FILE__, __LINE__, #a, #b); \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

// The decision the UI makes: offer an update only when the published stable release is
// strictly newer than the installed version.
static bool updateAvailable(const QString& installed, const QString& latest)
{
    return ReleaseInfo::isNewer(latest, installed);
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // --- compareVersions: numeric, v-prefix, pre-release --------------------
    CHECK_EQ(ReleaseInfo::compareVersions("1.2.5", "1.2.5"), 0);
    CHECK_EQ(ReleaseInfo::compareVersions("v1.2.6", "1.2.5"), 1);
    CHECK_EQ(ReleaseInfo::compareVersions("1.2.5", "v1.2.6"), -1);
    CHECK_EQ(ReleaseInfo::compareVersions("V1.2.6", "1.2.5"), 1);   // capital V
    CHECK_EQ(ReleaseInfo::compareVersions("1.10.0", "1.9.9"), 1);   // numeric, not "1.10" < "1.9"
    CHECK_EQ(ReleaseInfo::compareVersions("1.2", "1.2.0"), 0);      // short form
    CHECK_EQ(ReleaseInfo::compareVersions("1.2.0-beta", "1.2.0"), -1);
    CHECK_EQ(ReleaseInfo::compareVersions("2.0.0", "1.2.5"), 1);

    // --- required scenarios ------------------------------------------------
    CHECK(!updateAvailable("1.2.5", "1.2.5"));  // up to date
    CHECK(updateAvailable("1.2.5", "1.2.6"));   // update available
    CHECK(updateAvailable("1.2.5", "1.3.0"));   // update available
    CHECK(updateAvailable("1.2.5", "2.0.0"));   // update available
    CHECK(!updateAvailable("1.2.6", "1.2.5"));  // no downgrade
    CHECK(updateAvailable("1.2.5", "v1.2.6"));  // v-prefixed tag

    // --- parseRelease: valid stable release --------------------------------
    {
        QJsonObject a;
        a["name"] = "CHARONOS-Setup-x64.exe";
        a["browser_download_url"] =
            "https://github.com/Baek121088/CHARONOS/releases/download/v1.2.6/CHARONOS-Setup-x64.exe";
        a["size"] = 123456;
        QJsonObject rel;
        rel["tag_name"] = "v1.2.6";
        rel["name"] = "CHARONOS 1.2.6";
        rel["body"] = "notes";
        rel["html_url"] = "https://github.com/Baek121088/CHARONOS/releases/tag/v1.2.6";
        rel["assets"] = QJsonArray{ a };
        QString err;
        const auto r = ReleaseInfo::parseRelease(QJsonDocument(rel).toJson(), false, false, &err);
        CHECK(err.isEmpty());
        CHECK_EQ(r.version, QString("1.2.6"));
        CHECK_EQ(r.assetName, QString("CHARONOS-Setup-x64.exe"));
        CHECK(!r.assetUrl.isEmpty());
        CHECK(updateAvailable("1.2.5", r.version));  // end-to-end decision from real parse
    }

    // --- draft release is rejected (never offered) -------------------------
    {
        QJsonObject rel;
        rel["tag_name"] = "v1.2.6";
        rel["draft"] = true;
        rel["assets"] = QJsonArray{};
        QString err;
        const auto r = ReleaseInfo::parseRelease(QJsonDocument(rel).toJson(), false, false, &err);
        CHECK(!err.isEmpty());
        CHECK(r.version.isEmpty());
    }

    // --- pre-release is rejected from the stable check ---------------------
    {
        QJsonObject rel;
        rel["tag_name"] = "v1.2.6";
        rel["prerelease"] = true;
        rel["assets"] = QJsonArray{};
        QString err;
        const auto r = ReleaseInfo::parseRelease(QJsonDocument(rel).toJson(), false, false, &err);
        CHECK(!err.isEmpty());
        CHECK(r.version.isEmpty());
    }

    // --- API error / malformed body: error, never "up to date" -------------
    {
        QString err;
        const auto r = ReleaseInfo::parseRelease(
            QJsonDocument(QJsonObject{ { "message", "API rate limit exceeded" } }).toJson(), false, false, &err);
        CHECK(!err.isEmpty());
        CHECK(r.version.isEmpty());
    }
    {
        QString err;
        const auto r = ReleaseInfo::parseRelease(QByteArray("not json"), false, false, &err);
        CHECK(!err.isEmpty());
        CHECK(r.version.isEmpty());
    }

    // --- asset picking -----------------------------------------------------
    {
        const QStringList names{ "CHARONOS-src.zip", "CHARONOS-Lite-Setup-x64.exe",
                                 "CHARONOS-Setup-x64.exe", "CHARONOS-Lite-android.apk",
                                 "CHARONOS-win64-portable.zip" };
        CHECK_EQ(ReleaseInfo::pickAsset(names, false, false), 2);
        CHECK_EQ(ReleaseInfo::pickAsset(names, true, false), 1);
        CHECK_EQ(ReleaseInfo::pickAsset(names, false, true), 3);
    }

    if (g_fail == 0) {
        std::printf("update_test: all checks passed\n");
        return 0;
    }
    std::printf("update_test: %d failure(s)\n", g_fail);
    return 1;
}