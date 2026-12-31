#include "FileAssociation.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStringList>

#include <windows.h>
#include <shlobj.h>

namespace {

const QStringList& supportedVideoExtensions()
{
    static const QStringList exts = {
        QStringLiteral(".mp4"),  QStringLiteral(".mov"),  QStringLiteral(".mkv"),
        QStringLiteral(".avi"),  QStringLiteral(".webm"), QStringLiteral(".m4v"),
        QStringLiteral(".wmv"),  QStringLiteral(".flv"),  QStringLiteral(".mpg"),
        QStringLiteral(".mpeg"), QStringLiteral(".ts"),   QStringLiteral(".m2ts"),
        QStringLiteral(".mts"),  QStringLiteral(".ogv"),  QStringLiteral(".3gp"),
        QStringLiteral(".mxf"),
    };
    return exts;
}

}  // namespace

bool registerFrvmAssociation(bool makeDefault)
{
    // test builds must not modify user file associations
    if (qEnvironmentVariableIsSet("CHRONOS_NO_ASSOC") || qEnvironmentVariableIsSet("FRAMEREVIEW_NO_ASSOC")) return false;
    const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    const QString exeFileName = QFileInfo(exe).fileName();
    const QString command = QStringLiteral("\"%1\" \"%2\"").arg(exe, QStringLiteral("%1"));
    const QString iconRef = QStringLiteral("\"%1\",0").arg(exe);
    const QString appDisplay = makeDefault ? QStringLiteral("CHARONOS") : QStringLiteral("CHARONOS Lite");
    const QString projectProgId = makeDefault ? QStringLiteral("CHRONOS.Project") : QStringLiteral("CHRONOS.Lite.Project");
    const QString videoProgId = makeDefault ? QStringLiteral("CHARONOS.Video") : QStringLiteral("CHARONOS.Lite.Video");
    const QString regAppName = makeDefault ? QStringLiteral("CHARONOS") : QStringLiteral("CHARONOS Lite");
    const QString capSubkey = makeDefault ? QStringLiteral("Software\\CHARONOS\\Capabilities")
                                          : QStringLiteral("Software\\CHARONOS Lite\\Capabilities");

    QSettings classes(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes"), QSettings::NativeFormat);
    bool changed = false;

    // 1. .frvm project association
    if (!makeDefault) {
        if (classes.value(projectProgId + QStringLiteral("/shell/open/command/.")).toString() != command) {
            classes.setValue(QStringLiteral(".frvm/OpenWithProgids/") + projectProgId, QString());
            classes.setValue(projectProgId + QStringLiteral("/."), QStringLiteral("CHARONOS Project (Lite)"));
            classes.setValue(projectProgId + QStringLiteral("/DefaultIcon/."), iconRef);
            classes.setValue(projectProgId + QStringLiteral("/shell/open/command/."), command);
            if (classes.value(QStringLiteral(".frvm/.")).toString().isEmpty())
                classes.setValue(QStringLiteral(".frvm/."), projectProgId);
            changed = true;
        }
    } else {
        const bool frvmCurrent =
            classes.value(QStringLiteral(".frvm/.")).toString() == projectProgId &&
            classes.value(projectProgId + QStringLiteral("/shell/open/command/.")).toString() == command;
        if (!frvmCurrent) {
            classes.setValue(QStringLiteral(".frvm/."), projectProgId);
            classes.setValue(QStringLiteral(".frvm/OpenWithProgids/") + projectProgId, QString());
            classes.setValue(projectProgId + QStringLiteral("/."), QStringLiteral("CHARONOS Project"));
            classes.setValue(projectProgId + QStringLiteral("/DefaultIcon/."), iconRef);
            classes.setValue(projectProgId + QStringLiteral("/shell/open/command/."), command);
            // The class registered before the rename (FrameReview.Project) goes away.
            classes.remove(QStringLiteral("FrameReview.Project"));
            classes.remove(QStringLiteral(".frvm/OpenWithProgids/FrameReview.Project"));

            // An "Always use this app" choice made in Explorer would win over the class above.
            QSettings fileExts(
                QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.frvm"),
                QSettings::NativeFormat);
            fileExts.remove(QStringLiteral("UserChoice"));
            changed = true;
        }
    }

    // 2. Windows "Open with" registration for video formats (HKCU, no admin required,
    //    additive only: never overrides the user's default video player).
    const QString appKey = QStringLiteral("Applications/") + exeFileName;
    const QString videoCmdKey = videoProgId + QStringLiteral("/shell/open/command/.");
    const QString appCmdKey = appKey + QStringLiteral("/shell/open/command/.");
    const bool videoCurrent =
        classes.value(videoCmdKey).toString() == command &&
        classes.value(appCmdKey).toString() == command &&
        classes.contains(QStringLiteral(".mp4/OpenWithProgids/") + videoProgId) &&
        classes.contains(QStringLiteral(".mov/OpenWithProgids/") + videoProgId) &&
        classes.contains(QStringLiteral(".mkv/OpenWithProgids/") + videoProgId) &&
        classes.contains(appKey + QStringLiteral("/SupportedTypes/.mp4"));

    if (!videoCurrent) {
        // Video ProgId
        classes.setValue(videoProgId + QStringLiteral("/."), appDisplay + QStringLiteral(" Video"));
        classes.setValue(videoProgId + QStringLiteral("/FriendlyTypeName"), appDisplay + QStringLiteral(" Video"));
        classes.setValue(videoProgId + QStringLiteral("/DefaultIcon/."), iconRef);
        classes.setValue(videoProgId + QStringLiteral("/shell/open/FriendlyAppName"), appDisplay);
        classes.setValue(videoCmdKey, command);

        // Applications\<exe> entry + SupportedTypes (classic & modern Explorer "Open with")
        classes.setValue(appKey + QStringLiteral("/FriendlyAppName"), appDisplay);
        classes.setValue(appKey + QStringLiteral("/DefaultIcon/."), iconRef);
        classes.setValue(appKey + QStringLiteral("/shell/open/FriendlyAppName"), appDisplay);
        classes.setValue(appCmdKey, command);
        classes.setValue(appKey + QStringLiteral("/SupportedTypes/.frvm"), QString());

        for (const QString& ext : supportedVideoExtensions()) {
            classes.setValue(ext + QStringLiteral("/OpenWithProgids/") + videoProgId, QString());
            classes.setValue(appKey + QStringLiteral("/SupportedTypes/") + ext, QString());
        }

        // Capabilities + RegisteredApplications (Windows 10/11 Default Apps & Open With dialog)
        QSettings caps(QStringLiteral("HKEY_CURRENT_USER\\") + capSubkey, QSettings::NativeFormat);
        caps.setValue(QStringLiteral("ApplicationName"), appDisplay);
        caps.setValue(QStringLiteral("ApplicationDescription"),
                      QStringLiteral("Frame-accurate video reference review and annotation tool for animators."));
        caps.setValue(QStringLiteral("FileAssociations/.frvm"), projectProgId);
        for (const QString& ext : supportedVideoExtensions())
            caps.setValue(QStringLiteral("FileAssociations/") + ext, videoProgId);
        caps.sync();

        QSettings regApps(QStringLiteral("HKEY_CURRENT_USER\\Software\\RegisteredApplications"), QSettings::NativeFormat);
        regApps.setValue(regAppName, capSubkey);
        regApps.sync();

        changed = true;
    }

    if (changed) {
        classes.sync();
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
    return changed;
}
