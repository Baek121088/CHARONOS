#include "UpdateChecker.h"

#include "app/SecurityHelpers.h"
#include "Edition.h"
#include "Lang.h"
#include "platform/Platform.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QThread>
#include <QVBoxLayout>

namespace {

QString apiUrl() { return QStringLiteral("https://api.github.com/repos/%1/releases/latest").arg(Edition::repository()); }

QString formatSize(qint64 bytes) { return QStringLiteral("%1 MB").arg(bytes / double(1 << 20), 0, 'f', 1); }

} // namespace

UpdateChecker::UpdateChecker(QWidget* window)
    : QObject(window)
    , m_window(window)
{
}

QString UpdateChecker::currentVersion() { return ReleaseInfo::currentVersion(); }

int UpdateChecker::compareVersions(const QString& a, const QString& b)
{
    return ReleaseInfo::compareVersions(a, b);
}

int UpdateChecker::pickAsset(const QStringList& names, bool lite, bool android)
{
    return ReleaseInfo::pickAsset(names, lite, android);
}

UpdateChecker::Release UpdateChecker::parseRelease(const QByteArray& json, bool lite, bool android, QString* error)
{
    return ReleaseInfo::parseRelease(json, lite, android, error);
}

void UpdateChecker::check(bool manual)
{
    if (m_busy) return;
    m_busy = true;
    if (Platform::isAndroid()) {
        // No TLS in Qt Network here: the request goes through the Android HTTP stack.
        QPointer<UpdateChecker> self(this);
        QThread* t = QThread::create([self, manual] {
            QString error;
            const QByteArray body = Platform::httpGet(apiUrl(), 15000, &error);
            if (!self) return;
            QMetaObject::invokeMethod(self, [self, body, error, manual] {
                if (self) self->handle(body, error, manual);
            }, Qt::QueuedConnection);
        });
        connect(t, &QThread::finished, t, &QObject::deleteLater);
        t->start();
        return;
    }
    if (!m_net) m_net = new QNetworkAccessManager(this);
    QNetworkRequest req{ QUrl(apiUrl()) };
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("User-Agent", QByteArray("CHARONOS/") + currentVersion().toUtf8());
    req.setTransferTimeout(15000);
    QNetworkReply* reply = m_net->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, manual] {
        reply->deleteLater();
        const QByteArray body = reply->readAll();
        const QString error = reply->error() == QNetworkReply::NoError || !body.isEmpty() ? QString() : reply->errorString();
        handle(body, error, manual);
    });
}

void UpdateChecker::handle(const QByteArray& json, const QString& networkError, bool manual)
{
    m_busy = false;
    QString error = networkError;
    Release r;
    if (error.isEmpty()) r = parseRelease(json, Edition::lite, Platform::isAndroid(), &error);
    QSettings s;
    if (!error.isEmpty()) {
        qInfo().noquote() << "Update check failed:" << error;
        if (manual)
            QMessageBox::warning(m_window, L("Check for Updates", "업데이트 확인"),
                                 L("Couldn't reach GitHub.\n%1", "GitHub에 연결할 수 없습니다.\n%1").arg(error));
        return;
    }
    s.setValue(QStringLiteral("update/lastCheck"), QDateTime::currentDateTimeUtc());
    // Offer an update only when the published stable release is strictly newer than this
    // build. Equal (already latest) and older (a downgrade) both report up to date.
    if (!ReleaseInfo::isNewer(r.version, currentVersion())) {
        if (manual)
            QMessageBox::information(m_window, L("Check for Updates", "업데이트 확인"),
                                     L("%1 %2 is the latest version.", "%1 %2은(는) 최신 버전입니다.").arg(Edition::productName(), currentVersion()));
        return;
    }
    // "Later" on the startup prompt silences that version until a newer one appears.
    if (!manual && s.value(QStringLiteral("update/skippedVersion")).toString() == r.tag) return;
    prompt(r, manual);
}

void UpdateChecker::prompt(const Release& r, bool manual)
{
    QDialog dlg(m_window);
    dlg.setObjectName(QStringLiteral("UpdateDialog"));
    dlg.setWindowTitle(L("Update Available", "업데이트 알림"));
    dlg.setMinimumWidth(520);
    auto* v = new QVBoxLayout(&dlg);
    v->setContentsMargins(22, 20, 22, 18);
    v->setSpacing(12);
    auto* title = new QLabel(L("<b style='font-size:15px'>%1 %2 is available</b>", "<b style='font-size:15px'>%1 %2 버전이 나왔습니다</b>")
                                 .arg(Edition::productName(), r.version.toHtmlEscaped()));
    title->setTextFormat(Qt::RichText);
    auto* sub = new QLabel(L("You have %1.", "현재 버전: %1").arg(currentVersion()) +
                           (r.assetName.isEmpty() ? QString() : QStringLiteral("  ·  %1 (%2)").arg(r.assetName.toHtmlEscaped(), formatSize(r.assetSize))));
    sub->setObjectName(QStringLiteral("Muted"));
    auto* notes = new QTextBrowser;
    notes->setOpenExternalLinks(false);
    notes->setOpenLinks(false);
    notes->setMarkdown(r.notes.isEmpty() ? r.name : r.notes);
    notes->setMinimumHeight(220);
    v->addWidget(title);
    v->addWidget(sub);
    v->addWidget(notes, 1);

    auto* later = new QPushButton(manual ? L("Close", "닫기") : L("Later (skip this version)", "나중에 (이 버전 건너뛰기)"));
    auto* page = new QPushButton(L("Release Page", "릴리스 페이지"));
    auto* now = new QPushButton(Platform::isAndroid() ? L("Download Update", "업데이트 다운로드") : L("Download and Install", "다운로드 후 설치"));
    now->setDefault(true);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(page);
    buttons->addStretch(1);
    buttons->addWidget(later);
    buttons->addWidget(now);
    v->addLayout(buttons);
    connect(later, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(page, &QPushButton::clicked, &dlg, [&] { Platform::openExternal(r.page); });
    connect(now, &QPushButton::clicked, &dlg, &QDialog::accept);

    if (dlg.exec() == QDialog::Accepted) {
        QSettings().remove(QStringLiteral("update/skippedVersion"));
        install(r);
    } else if (!manual) {
        QSettings().setValue(QStringLiteral("update/skippedVersion"), r.tag);
    }
}

void UpdateChecker::install(const Release& r)
{
    // One-click update: download the release asset over HTTPS (validated to be a
    // github.com URL for this repository and tag) and launch the installer. The
    // release page is the fallback when no downloadable asset is available.
    if (r.assetUrl.isEmpty()) {
        Platform::openExternal(r.page);
        return;
    }
    downloadAndRun(r);
}

void UpdateChecker::downloadAndRun(const Release& r)
{
    const QUrl url(r.assetUrl);
    // Only the release API / GitHub asset hosts are ever contacted, and only over HTTPS.
    if (!SecurityHelpers::isAllowedUpdateHost(url) || url.host() != QLatin1String("github.com")) {
        Platform::openExternal(r.page);
        return;
    }
    // One-click install is only for a real installer executable (or an Android APK). A portable
    // ZIP must be handled from the release page, never launched as an executable.
    const bool apk = r.assetName.endsWith(QLatin1String(".apk"), Qt::CaseInsensitive);
    const bool exe = r.assetName.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive);
    if (!apk && !exe) { Platform::openExternal(r.page); return; }
    // A checksum is mandatory before anything is executed. No checksum means no one-click install.
    if (r.sumsUrl.isEmpty() || !SecurityHelpers::isAllowedUpdateHost(QUrl(r.sumsUrl))) {
        QMessageBox::warning(m_window, L("Update", "업데이트"),
                             L("This release has no verifiable checksum. Opening the release page instead.",
                               "이 릴리스에는 확인할 수 있는 체크섬이 없습니다. 릴리스 페이지를 엽니다."));
        Platform::openExternal(r.page);
        return;
    }
    if (!m_net) m_net = new QNetworkAccessManager(this);

    // Private, unpredictable directory. A shared, fixed temp path can be pre-created or swapped
    // between verification and execution by another local user (TOCTOU). The file handle stays
    // open for the whole transaction and the hash is computed on that same handle.
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        QMessageBox::warning(m_window, L("Update", "업데이트"),
                             L("Could not prepare a private download folder.", "개인 다운로드 폴더를 만들 수 없습니다."));
        return;
    }
    tmp.setAutoRemove(false);
    const QString dest = tmp.filePath(apk ? QStringLiteral("update.apk") : QStringLiteral("update.exe"));
    QFile file(dest);
    if (!file.open(QIODevice::ReadWrite | QIODevice::Truncate)) {
        QDir(tmp.path()).removeRecursively();
        QMessageBox::warning(m_window, L("Update", "업데이트"),
                             L("Could not prepare the download: %1", "다운로드를 준비할 수 없습니다: %1").arg(file.errorString()));
        return;
    }
    auto fail = [&](const QString& message) {
        file.close();
        QDir(tmp.path()).removeRecursively();
        QMessageBox::warning(m_window, L("Update", "업데이트"), message);
        Platform::openExternal(r.page);
    };

    QProgressDialog progress(L("Downloading update…", "업데이트 다운로드 중…"), L("Cancel", "취소"), 0, 100, m_window);
    progress.setWindowTitle(L("CHARONOS Update", "CHARONOS 업데이트"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setAutoClose(false);
    progress.setAutoReset(false);

    QNetworkRequest req{url};
    // UserVerified: nothing is sent to a redirect target before it is checked (see getGuarded).
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setRawHeader("Accept", "application/octet-stream");
    req.setRawHeader("User-Agent", QByteArray("CHARONOS/") + currentVersion().toUtf8());
    req.setTransferTimeout(600000);
    QNetworkReply* reply = m_net->get(req);

    QEventLoop loop;
    bool cancelled = false;
    bool badRedirect = false;
    bool writeFailed = false;
    qint64 downloaded = 0;
    constexpr qint64 kMaxDownload = qint64(1024) << 20;
    QUrl finalUrl;
    connect(reply, &QNetworkReply::redirected, &loop, [&](const QUrl& to) {
        if (!SecurityHelpers::isAllowedUpdateHost(to)) { badRedirect = true; reply->abort(); loop.quit(); }
        else emit reply->redirectAllowed();
    });
    connect(reply, &QNetworkReply::downloadProgress, &progress, [&progress](qint64 got, qint64 total) {
        if (total > 0) progress.setValue(int(got * 100 / total));
    });
    connect(&progress, &QProgressDialog::canceled, &loop, [&] {
        cancelled = true;
        reply->abort();
        loop.quit();
    });
    // Stream in bounded chunks instead of buffering the whole installer in memory.
    connect(reply, &QNetworkReply::readyRead, &loop, [&] {
        while (reply->bytesAvailable() > 0) {
            const QByteArray chunk = reply->read(qint64(1) << 20);
            if (chunk.isEmpty()) break;
            downloaded += chunk.size();
            if (downloaded > kMaxDownload || file.write(chunk) != chunk.size()) {
                writeFailed = true;
                reply->abort();
                loop.quit();
                return;
            }
        }
    });
    connect(reply, &QNetworkReply::finished, &loop, [&] {
        finalUrl = reply->url();
        loop.quit();
    });
    loop.exec();
    const QNetworkReply::NetworkError replyError = reply->error();
    const QString replyErrorText = reply->errorString();
    reply->deleteLater();

    if (cancelled) { fail(L("Download cancelled.", "다운로드가 취소되었습니다.")); return; }
    if (badRedirect || !SecurityHelpers::isAllowedUpdateHost(finalUrl)) {
        fail(L("The download was redirected to an unexpected host. The update was cancelled.",
               "다운로드가 예상치 못한 호스트로 리다이렉트되어 업데이트를 취소했습니다."));
        return;
    }
    if (writeFailed || replyError != QNetworkReply::NoError) {
        fail(L("Download failed. Please try again or open the release page.\n%1",
               "다운로드에 실패했습니다. 다시 시도하거나 릴리스 페이지를 열어주세요.\n%1").arg(replyErrorText));
        return;
    }
    if (r.assetSize > 0 && downloaded != r.assetSize) {
        fail(L("The downloaded file is incomplete. Please try again.", "다운로드한 파일이 불완전합니다. 다시 시도하세요."));
        return;
    }

    // Fetch the checksums from the validated release URL and apply the same redirect policy.
    QByteArray sums;
    bool sumsFailed = false;
    {
        QNetworkRequest sreq{QUrl(r.sumsUrl)};
        sreq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
        sreq.setRawHeader("Accept", "application/octet-stream");
        sreq.setRawHeader("User-Agent", QByteArray("CHARONOS/") + currentVersion().toUtf8());
        sreq.setTransferTimeout(60000);
        QNetworkReply* sr = m_net->get(sreq);
        QEventLoop sloop;
        QUrl sFinal;
        bool sRedirectBad = false;
        bool sError = false;
        connect(sr, &QNetworkReply::redirected, &sloop, [&](const QUrl& to) {
            if (!SecurityHelpers::isAllowedUpdateHost(to)) { sRedirectBad = true; sr->abort(); sloop.quit(); }
            else emit sr->redirectAllowed();
        });
        connect(sr, &QNetworkReply::finished, &sloop, [&] {
            sFinal = sr->url();
            sError = sr->error() != QNetworkReply::NoError;
            if (!sError) sums = sr->readAll();
            sloop.quit();
        });
        sloop.exec();
        sr->deleteLater();
        sumsFailed = sRedirectBad || sError || !SecurityHelpers::isAllowedUpdateHost(sFinal) || sums.isEmpty() || sums.size() > (64 << 10);
    }
    if (sumsFailed) {
        fail(L("The checksum file could not be retrieved safely. The update was cancelled.",
               "체크섬 파일을 안전하게 가져올 수 없어 업데이트를 취소했습니다."));
        return;
    }
    QString expected;
    if (!SecurityHelpers::parseSha256Sums(sums, r.assetName, &expected) || expected.isEmpty()) {
        fail(L("The download could not be verified against the published checksums. The update was cancelled.",
               "다운로드한 파일을 게시된 체크섬과 검증할 수 없습니다. 업데이트를 취소했습니다."));
        return;
    }

    // Hash the SAME open handle that received the bytes; never re-open the path for verification.
    // The handle is kept open until after the launch so it cannot be swapped in between.
    file.flush();
    if (!SecurityHelpers::deviceMatchesSha256(file, expected)) {
        fail(L("The download failed checksum verification. The update was cancelled.",
               "다운로드한 파일의 체크섬 검증에 실패해 업데이트를 취소했습니다."));
        return;
    }

    // Remember the private folder so the next launch can remove the consumed installer.
    QSettings().setValue(QStringLiteral("update/pendingTempDir"), tmp.path());
    // Re-verify immediately before execution, still on the original handle, then close
    // the write handle before CreateProcess/startDetached so Windows does not fail with
    // ERROR_SHARING_VIOLATION.
    const bool verified = SecurityHelpers::deviceMatchesSha256(file, expected);
    file.close();
    if (verified && QProcess::startDetached(dest)) {
        // The installer replaces the program files; close CHARONOS so it can.
        QMessageBox::information(m_window, L("Update", "업데이트"),
                                 L("The installer will open. CHARONOS will close so the update can be installed.",
                                   "설치 프로그램이 열립니다. 업데이트 설치가 가능하도록 CHARONOS를 종료합니다."));
        QCoreApplication::exit(0);
    } else {
        QSettings().remove(QStringLiteral("update/pendingTempDir"));
        QDir(tmp.path()).removeRecursively();
        QMessageBox::warning(m_window, L("Update", "업데이트"),
                             verified
                                 ? L("Could not launch the installer. Opening the release page instead.",
                                     "설치 프로그램을 실행할 수 없습니다. 릴리스 페이지를 엽니다.")
                                 : L("The installer changed after verification. The update was cancelled.",
                                     "검증 후 설치 프로그램이 변경되었습니다. 업데이트를 취소했습니다."));
        Platform::openExternal(r.page);
    }
}
