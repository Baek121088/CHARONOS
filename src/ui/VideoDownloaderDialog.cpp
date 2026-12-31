#include "VideoDownloaderDialog.h"

#include "app/SecurityHelpers.h"
#include "Icons.h"
#include "Lang.h"
#include "platform/Platform.h"

#include <QDir>
#include <QComboBox>
#include <QCoreApplication>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QSettings>
#include <QUrl>
#include <QUuid>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <numeric>

namespace {
constexpr qint64 kMaxThumbnailBytes = SecurityHelpers::kMaxUntrustedImageBytes;

QWidget* sectionTitle(const QString& text, const QString& icon = QString())
{
    auto* label = new QLabel(text);
    label->setObjectName("SectionTitle");
    if (icon.isEmpty()) return label;
    auto* row = new QWidget;
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(8);
    auto* ico = new QLabel;
    ico->setPixmap(Icons::icon(icon).pixmap(16, 16));
    h->addWidget(ico);
    h->addWidget(label);
    h->addStretch(1);
    return row;
}

QWidget* section(const QString& title, QWidget* body, const QString& icon = QString())
{
    auto* box = new QWidget;
    box->setObjectName("Section");
    box->setAttribute(Qt::WA_StyledBackground);
    auto* layout = new QVBoxLayout(box);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(8);
    layout->addWidget(sectionTitle(title, icon));
    layout->addWidget(body);
    return box;
}

QLabel* formLabel(const QString& text)
{
    auto* label = new QLabel(text);
    label->setObjectName("FormKey");
    label->setFixedWidth(120);
    return label;
}

void sizeButton(QPushButton* button, int width = 92, int height = 32)
{
    button->setFixedSize(width, height);
}
}

VideoDownloaderDialog::VideoDownloaderDialog(QWidget* parent)
    : QDialog(parent), m_network(new QNetworkAccessManager(this))
{
    setObjectName("VideoDownloaderDialog");
    setWindowTitle(L("Video Downloader", "비디오 다운로더"));

    auto* intro = new QLabel(L("Paste a video link. The downloaded video will be added to Sources automatically.",
                                "영상 링크를 붙여넣으세요. 다운로드가 끝나면 영상이 Sources에 자동으로 추가됩니다."));
    intro->setWordWrap(true);
    intro->setObjectName("Muted");
    if (Platform::isAndroid())
        intro->setText(L("Android uses Termux. One-time setup: install Python and yt-dlp in Termux, enable allow-external-apps, and grant CHARONOS the Run Commands permission.",
                         "Android는 Termux를 사용합니다. 최초 1회 Termux에서 `termux-setup-storage`, `pkg install python python-pip ffmpeg`, `pip install -U \"yt-dlp[default]\"`를 실행하세요. `~/.termux/termux.properties`에 `allow-external-apps=true`를 추가하고 Termux를 다시 연 뒤, Android 설정에서 CHARONOS의 Run Commands 권한을 허용하세요."));

    m_url = new QLineEdit;
    m_url->setObjectName("DownloaderUrl");
    m_url->setPlaceholderText(L("YouTube, bilibili, or another yt-dlp link", "YouTube, bilibili 또는 yt-dlp 지원 링크"));
    m_url->setFixedHeight(34);
    m_url->addAction(Icons::icon("link"), QLineEdit::LeadingPosition);

    auto* urlBody = new QWidget;
    auto* urlLayout = new QFormLayout(urlBody);
    urlLayout->setContentsMargins(0, 0, 0, 0);
    urlLayout->setHorizontalSpacing(10);
    urlLayout->setVerticalSpacing(8);
    urlLayout->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    auto* urlRow = new QWidget;
    auto* urlRowLayout = new QHBoxLayout(urlRow);
    urlRowLayout->setContentsMargins(0, 0, 0, 0);
    urlRowLayout->setSpacing(6);
    urlRowLayout->addWidget(m_url, 1);
    auto* refresh = new QToolButton;
    refresh->setObjectName("RefreshInfo");
    refresh->setIcon(Icons::icon("refresh"));
    refresh->setIconSize(QSize(16, 16));
    refresh->setToolTip(L("Refresh video information", "영상 정보 새로고침"));
    refresh->setFixedSize(34, 34);
    urlRowLayout->addWidget(refresh);
    urlLayout->addRow(formLabel(L("Video link", "영상 링크")), urlRow);
    connect(refresh, &QPushButton::clicked, this, [this] {
        if (m_url->text().trimmed().isEmpty()) return;
        m_infoDebounce.stop();
        lookupVideoInfo();
    });
    auto* urlSection = section(L("Video", "비디오"), urlBody);

    m_thumbnail = new QLabel(L("No preview", "미리보기 없음"));
    m_thumbnail->setObjectName("ExportPreview");
    m_thumbnail->setAlignment(Qt::AlignCenter);
    m_thumbnail->setMinimumSize(260, 146);
    m_thumbnail->setMaximumHeight(190);
    m_thumbnail->setPixmap(Icons::icon("thumbnail").pixmap(32, 32));
    m_infoTitle = new QLabel(L("Paste a link to inspect the video", "링크를 붙여넣으면 영상 정보를 표시합니다"));
    m_infoTitle->setWordWrap(true);
    m_infoTitle->setObjectName("SectionTitle");
    m_infoDetails = new QLabel;
    m_infoDetails->setWordWrap(true);
    m_infoDetails->setObjectName("Muted");
    auto* infoText = new QWidget;
    auto* infoTextLayout = new QVBoxLayout(infoText);
    infoTextLayout->setContentsMargins(0, 0, 0, 0);
    infoTextLayout->setSpacing(6);
    infoTextLayout->addWidget(m_infoTitle);
    infoTextLayout->addWidget(m_infoDetails);
    infoTextLayout->addStretch(1);
    auto* infoBody = new QWidget;
    auto* infoLayout = new QVBoxLayout(infoBody);
    infoLayout->setContentsMargins(0, 0, 0, 0);
    infoLayout->setSpacing(12);
    infoLayout->addWidget(m_thumbnail, 0, Qt::AlignHCenter);
    infoLayout->addWidget(infoText, 1);
    auto* infoSection = section(L("Video info", "영상 정보"), infoBody, QStringLiteral("video-info"));

    m_format = new QComboBox;
    m_format->addItem(L("Video with audio (best quality)", "비디오 + 오디오 (최고 화질)"), "video-audio");
    m_format->addItem(L("Video only", "비디오만"), "video-only");
    m_format->addItem(L("Audio only", "오디오만"), "audio-only");
    m_resolution = new QComboBox;
    m_resolution->addItem(L("Best available", "최고 해상도"), 0);
    m_resolution->setFixedHeight(34);
    m_native = new QPushButton(L("Native", "원본"));
    sizeButton(m_native);
    auto* resolutionRow = new QWidget;
    auto* resolutionLayout = new QHBoxLayout(resolutionRow);
    resolutionLayout->setContentsMargins(0, 0, 0, 0);
    resolutionLayout->setSpacing(6);
    resolutionLayout->addWidget(m_resolution, 1);
    resolutionLayout->addWidget(m_native);
    m_cookies = new QLineEdit;
    m_cookies->setPlaceholderText(L("Cookies.txt (optional; helps with login restricted videos)", "Cookies.txt (선택 사항, 로그인 제한 영상용)"));
    auto* cookiesBrowse = new QPushButton(L("Browse...", "찾아보기..."));
    cookiesBrowse->setIcon(Icons::icon("folder"));
    sizeButton(cookiesBrowse);
    connect(cookiesBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, L("Choose cookies file", "쿠키 파일 선택"), {}, "Cookies (*.txt);;All files (*)");
        if (!path.isEmpty()) m_cookies->setText(QDir::toNativeSeparators(path));
    });
    auto* cookiesRow = new QWidget;
    auto* cookiesLayout = new QHBoxLayout(cookiesRow);
    cookiesLayout->setContentsMargins(0, 0, 0, 0);
    cookiesLayout->setSpacing(6);
    cookiesLayout->addWidget(m_cookies, 1);
    cookiesLayout->addWidget(cookiesBrowse);
    m_cookies->setFixedHeight(34);
    auto* optionsBody = new QWidget;
    auto* optionsLayout = new QFormLayout(optionsBody);
    optionsLayout->setContentsMargins(0, 0, 0, 0);
    optionsLayout->setHorizontalSpacing(10);
    optionsLayout->setVerticalSpacing(10);
    optionsLayout->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    m_format->setFixedHeight(34);
    optionsLayout->addRow(formLabel(L("Download type", "다운로드 종류")), m_format);
    optionsLayout->addRow(formLabel(L("Resolution", "해상도")), resolutionRow);
    optionsLayout->addRow(formLabel(L("Cookies", "쿠키")), cookiesRow);
    auto* optionsSection = section(L("Options", "옵션"), optionsBody, QStringLiteral("settings"));

    m_folder = new QLineEdit;
    QString folder = QSettings().value("videoDownloader/dir").toString();
    if (folder.isEmpty()) folder = QDir(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)).filePath("CHARONOS Downloads");
    m_folder->setText(QDir::toNativeSeparators(folder));
    m_folder->setFixedHeight(34);
    auto* browse = new QPushButton(L("Browse...", "찾아보기..."));
    browse->setIcon(Icons::icon("folder"));
    sizeButton(browse);
    connect(browse, &QPushButton::clicked, this, &VideoDownloaderDialog::browseFolder);
    auto* destination = new QWidget;
    auto* destRow = new QHBoxLayout(destination);
    destRow->setContentsMargins(0, 0, 0, 0);
    destRow->setSpacing(6);
    destRow->addWidget(m_folder, 1);
    destRow->addWidget(browse);
    auto* destSection = section(L("Save to", "저장 위치"), destination, QStringLiteral("folder"));

    m_status = new QLabel(L("Ready", "준비됨"));
    m_status->setObjectName("Muted");
    m_status->setWordWrap(true);
    m_statusIcon = new QLabel;
    m_statusIcon->setPixmap(Icons::icon("download-progress").pixmap(16, 16));
    m_progress = new QProgressBar;
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setFixedHeight(12);
    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(250);
    m_log->setMinimumHeight(90);
    m_log->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_log->setPlaceholderText(L("Download progress and messages will appear here.", "다운로드 진행 상황과 안내가 여기에 표시됩니다."));
    auto* progressBody = new QWidget;
    auto* progressLayout = new QVBoxLayout(progressBody);
    progressLayout->setContentsMargins(0, 0, 0, 0);
    progressLayout->setSpacing(8);
    auto* statusRow = new QHBoxLayout;
    statusRow->setContentsMargins(0, 0, 0, 0);
    statusRow->setSpacing(6);
    statusRow->addWidget(m_statusIcon);
    statusRow->addWidget(m_status, 1);
    progressLayout->addLayout(statusRow);
    progressLayout->addWidget(m_progress);
    progressLayout->addWidget(m_log, 1);

    m_cancel = new QPushButton(L("Close", "닫기"));
    sizeButton(m_cancel, 104, 34);
    m_cancel->setIcon(Icons::icon("cancel"));
    m_download = new QPushButton(L("Download", "다운로드"));
    sizeButton(m_download, 104, 34);
    m_download->setIcon(Icons::icon("download"));
    m_download->setObjectName("Primary");
    m_download->setDefault(true);
    connect(m_cancel, &QPushButton::clicked, this, &VideoDownloaderDialog::cancelOrClose);
    connect(m_download, &QPushButton::clicked, this, &VideoDownloaderDialog::ensureDownloaderAndStart);
    connect(m_native, &QPushButton::clicked, this, [this] {
        const int index = m_resolution->findData(m_nativeHeight);
        if (m_videoInfoReady && index >= 0) m_resolution->setCurrentIndex(index);
    });
    connect(&m_androidPoll, &QTimer::timeout, this, &VideoDownloaderDialog::pollAndroidDownload);
    m_infoDebounce.setSingleShot(true);
    m_infoDebounce.setInterval(500);
    connect(&m_infoDebounce, &QTimer::timeout, this, &VideoDownloaderDialog::lookupVideoInfo);
    connect(m_url, &QLineEdit::textEdited, this, [this] { handleUrlChanged(); });
    connect(m_format, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        const bool video = m_format->currentData().toString() != "audio-only";
        if (!m_infoLoading) {
            m_resolution->setEnabled(m_videoInfoReady && video);
            m_native->setEnabled(m_videoInfoReady && m_nativeHeight > 0 && video);
        }
    });
    connect(&m_process, &QProcess::readyReadStandardOutput, this, [this] {
        const QByteArray output = m_process.readAllStandardOutput();
        if (m_fetchingInfo) m_infoOutput += output;
        else appendOutput(QString::fromUtf8(output));
    });
    connect(&m_process, &QProcess::readyReadStandardError, this, [this] {
        const QByteArray output = m_process.readAllStandardError();
        if (m_fetchingInfo) m_infoErrors += output;
        else appendOutput(QString::fromUtf8(output));
    });
    connect(&m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exitStatus) {
        if (m_fetchingInfo) {
            m_infoOutput += m_process.readAllStandardOutput();
            m_infoErrors += m_process.readAllStandardError();
            m_fetchingInfo = false;
            const bool currentUrl = m_infoUrl == m_url->text().trimmed();
            if (currentUrl) {
                if (exitStatus == QProcess::NormalExit && code == 0) showVideoInfo(m_infoOutput);
                else showVideoInfoError(QString::fromUtf8(m_infoErrors).trimmed());
                m_infoLoading = false;
            }
            setBusy(false);
            m_infoOutput.clear();
            m_infoErrors.clear();
            if (m_pendingInfoLookup) {
                m_pendingInfoLookup = false;
                QTimer::singleShot(0, this, &VideoDownloaderDialog::lookupVideoInfo);
            }
            return;
        }

        setBusy(false);
        appendOutput(QString::fromUtf8(m_process.readAllStandardOutput()));
        appendOutput(QString::fromUtf8(m_process.readAllStandardError()));
        if (!m_consoleBuffer.isEmpty()) {
            const QString line = QString::fromUtf8(m_consoleBuffer).trimmed();
            m_consoleBuffer.clear();
            if (line.startsWith("CHARONOS_FILE:")) m_outputFile = line.mid(QStringLiteral("CHARONOS_FILE:").size()).trimmed();
            else if (!line.isEmpty()) m_log->appendPlainText(line);
        }
        if (exitStatus == QProcess::NormalExit && code == 0 && QFileInfo::exists(m_outputFile)) {
            m_status->setText(L("Download complete. Adding to Sources…", "다운로드 완료. Sources에 추가하는 중…"));
            m_statusIcon->setPixmap(Icons::icon("check").pixmap(16, 16));
            m_progress->setValue(100);
            emit downloaded(m_outputFile);
        } else {
            const bool formatsUnavailable = QString::fromUtf8(m_processOutput).contains("Requested format is not available", Qt::CaseInsensitive);
            m_status->setText(formatsUnavailable
                ? L("yt-dlp could not find a usable format. Update it through a trusted source and check that the link is accessible.",
                    "yt-dlp가 사용할 수 있는 포맷을 찾지 못했습니다. 신뢰하는 출처에서 업데이트하고 링크에 접근할 수 있는지 확인하세요.")
                : L("Download failed. Check the message above.", "다운로드에 실패했습니다. 위 메시지를 확인하세요."));
            m_statusIcon->setPixmap(Icons::icon("error").pixmap(16, 16));
        }
    });

    auto* columns = new QHBoxLayout;
    columns->setSpacing(12);
    auto* leftColumn = new QVBoxLayout;
    leftColumn->setSpacing(12);
    leftColumn->addWidget(urlSection);
    leftColumn->addWidget(optionsSection);
    auto* centerColumn = new QVBoxLayout;
    centerColumn->addWidget(infoSection, 1);
    columns->addLayout(leftColumn, 43);
    columns->addLayout(centerColumn, 57);

    auto* footer = new QVBoxLayout;
    footer->setSpacing(10);
    footer->addWidget(destSection);
    auto* actions = new QHBoxLayout;
    actions->setContentsMargins(0, 0, 0, 0);
    actions->setSpacing(10);
    actions->addStretch(1);
    actions->addWidget(m_cancel);
    actions->addWidget(m_download);
    footer->addLayout(actions);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 16, 20, 16);
    layout->setSpacing(12);
    layout->addWidget(intro);
    layout->addLayout(columns, 1);
    layout->addWidget(section(L("Download status", "다운로드 상태"), progressBody, QStringLiteral("download-progress")));
    layout->addLayout(footer);
    m_resolution->setEnabled(false);
    m_native->setEnabled(false);
    resize(1080, 740);
}

QString VideoDownloaderDialog::downloaderPath() const
{
#ifdef Q_OS_WIN
    // Bundled yt-dlp.exe next to the executable (like ffmpeg.exe), then PATH.
    const QString appYtDlp = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("yt-dlp.exe"));
    if (QFileInfo::exists(appYtDlp)) return appYtDlp;
    return QStandardPaths::findExecutable(QStringLiteral("yt-dlp.exe"));
#elif defined(Q_OS_ANDROID)
    // Android does not bundle yt-dlp (.exe cannot run on ARM). Video downloading is
    // intentionally unavailable on the Android build; the download button stays hidden.
    return QString();
#else
    return QStandardPaths::findExecutable(QStringLiteral("yt-dlp"));
#endif
}

void VideoDownloaderDialog::installDownloader(bool forInfo)
{
#ifdef Q_OS_WIN
    const QString message = L(
        "CHARONOS bundles yt-dlp.exe next to CHARONOS.exe for the video downloader. "
        "To update it, download a newer yt-dlp.exe from "
        "https://github.com/yt-dlp/yt-dlp/releases and replace the bundled file.",
        "CHARONOS는 비디오 다운로더용 yt-dlp.exe를 CHARONOS.exe 옆에 번들로 포함합니다. "
        "업데이트하려면 https://github.com/yt-dlp/yt-dlp/releases에서 최신 yt-dlp.exe를 내려받아 번들 파일을 교체하세요.");
    if (forInfo) {
        m_infoLoading = false;
        showVideoInfoError(message);
    } else {
        m_status->setText(L("Install yt-dlp from a trusted source, then retry.", "신뢰하는 출처에서 yt-dlp를 설치한 뒤 다시 시도하세요."));
        QMessageBox::information(this, L("yt-dlp required", "yt-dlp 필요"), message);
    }
#else
    Q_UNUSED(forInfo);
    const QString message = L("Install yt-dlp and make it available on PATH, then try again.",
                              "yt-dlp를 설치하고 PATH에 등록한 뒤 다시 시도하세요.");
    if (forInfo) {
        m_infoLoading = false;
        showVideoInfoError(message);
    } else {
        QMessageBox::information(this, L("yt-dlp required", "yt-dlp 필요"), message);
    }
#endif
}

void VideoDownloaderDialog::handleUrlChanged()
{
    m_infoDebounce.stop();
    ++m_infoGeneration;
    if (m_thumbnailReply) {
        m_thumbnailReply->abort();
        m_thumbnailReply = nullptr;
    }
    m_thumbnail->setPixmap(Icons::icon("thumbnail").pixmap(32, 32));
    m_thumbnail->setText(L("No preview", "미리보기 없음"));
    m_infoTitle->setText(L("Checking video link…", "영상 링크 확인 중…"));
    m_infoDetails->clear();
    m_videoInfoReady = false;
    m_nativeHeight = 0;
    m_resolution->clear();
    m_resolution->addItem(L("Best available", "최고 해상도"), 0);
    m_statusIcon->setPixmap(Icons::icon("download-progress").pixmap(16, 16));

    const QUrl url(m_url->text().trimmed());
    const bool valid = url.isValid() && (url.scheme() == "http" || url.scheme() == "https") && !url.host().isEmpty();
    m_infoLoading = valid;
    if (!valid) {
        m_infoTitle->setText(L("Paste a link to inspect the video", "링크를 붙여넣으면 영상 정보를 표시합니다"));
    } else {
        m_infoDebounce.start();
    }
    setBusy(false);

    if (m_fetchingInfo && m_process.state() != QProcess::NotRunning) {
        m_pendingInfoLookup = false;
        m_process.kill();
    }
}

void VideoDownloaderDialog::lookupVideoInfo()
{
    const QString url = m_url->text().trimmed();
    if (!SecurityHelpers::isSafeDownloadUrl(url)) {
        m_infoLoading = false;
        setBusy(false);
        return;
    }
    if (m_process.state() != QProcess::NotRunning) {
        m_pendingInfoLookup = true;
        if (m_fetchingInfo && m_infoUrl != url) m_process.kill();
        return;
    }
    if (downloaderPath().isEmpty()) {
#ifdef Q_OS_WIN
        installDownloader(true);
#else
        m_infoLoading = false;
        showVideoInfoError(L("Install yt-dlp and make it available on PATH to inspect video details.",
                             "영상 정보를 확인하려면 yt-dlp를 설치하고 PATH에 등록하세요."));
        setBusy(false);
#endif
        return;
    }

    m_infoUrl = url;
    m_infoOutput.clear();
    m_infoErrors.clear();
    m_fetchingInfo = true;
    setBusy(false);
    QStringList args{"--ignore-config", "--no-warnings", "--no-colors", "--no-playlist", "--skip-download", "--dump-single-json"};
    const QString cookies = m_cookies->text().trimmed();
    if (!cookies.isEmpty()) args << "--cookies" << cookies;
    args << url;
    m_process.setProgram(downloaderPath());
    m_process.setArguments(args);
    m_process.start();
    if (!m_process.waitForStarted(3000)) {
        m_fetchingInfo = false;
        m_infoLoading = false;
        showVideoInfoError(L("Could not start yt-dlp: %1", "yt-dlp를 실행하지 못했습니다: %1").arg(m_process.errorString()));
        setBusy(false);
    }
}

void VideoDownloaderDialog::showVideoInfo(const QByteArray& json)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        showVideoInfoError(L("Could not read video information.", "영상 정보를 읽지 못했습니다."));
        return;
    }

    const QJsonObject video = document.object();
    QSet<int> heights;
    int maxHeight = video.value("height").toInt();
    int maxWidth = video.value("width").toInt();
    double fps = video.value("fps").toDouble();
    const QJsonArray formats = video.value("formats").toArray();
    for (const QJsonValue& value : formats) {
        const QJsonObject format = value.toObject();
        const QString codec = format.value("vcodec").toString();
        if (codec.isEmpty() || codec == "none") continue;
        const int height = format.value("height").toInt();
        const int width = format.value("width").toInt();
        if (height <= 0) continue;
        heights.insert(height);
        if (height > maxHeight || (height == maxHeight && width > maxWidth)) {
            maxHeight = height;
            maxWidth = width;
            fps = format.value("fps").toDouble();
        } else if (height == maxHeight && fps <= 0.0) {
            fps = format.value("fps").toDouble();
        }
    }
    if (maxHeight > 0) heights.insert(maxHeight);
    QList<int> sortedHeights = heights.values();
    std::sort(sortedHeights.begin(), sortedHeights.end(), std::greater<int>());
    m_resolution->clear();
    m_resolution->addItem(L("Best available", "최고 해상도"), 0);
    for (int height : sortedHeights) {
        m_resolution->addItem(L("%1p or lower", "%1p 이하").arg(height), height);
    }
    m_videoInfoReady = true;
    m_nativeHeight = maxHeight;

    QString ratio;
    const QJsonValue ratioValue = video.value("aspect_ratio");
    if (ratioValue.isString()) ratio = ratioValue.toString();
    if (ratio.isEmpty() && maxWidth > 0 && maxHeight > 0) {
        const int divisor = std::gcd(maxWidth, maxHeight);
        ratio = QStringLiteral("%1:%2").arg(maxWidth / divisor).arg(maxHeight / divisor);
    }
    QStringList details;
    if (maxWidth > 0 && maxHeight > 0) details << QStringLiteral("%1 × %2").arg(maxWidth).arg(maxHeight);
    if (!ratio.isEmpty()) details << L("Aspect %1", "비율 %1").arg(ratio);
    if (fps > 0.0) details << L("%1 FPS", "%1 FPS").arg(QString::number(fps, 'f', fps == int(fps) ? 0 : 2));
    const QString duration = video.value("duration_string").toString();
    if (!duration.isEmpty()) details << duration;
    const QString uploader = video.value("uploader").toString();
    if (!uploader.isEmpty()) details << uploader;
    m_infoTitle->setText(video.value("title").toString(L("Video information", "영상 정보")));
    m_infoDetails->setText(details.join(QStringLiteral("  ·  ")));

    QString thumbnail = video.value("thumbnail").toString();
    if (thumbnail.isEmpty()) {
        const QJsonArray thumbnails = video.value("thumbnails").toArray();
        for (const QJsonValue& value : thumbnails) {
            const QString candidate = value.toObject().value("url").toString();
            if (!candidate.isEmpty()) thumbnail = candidate;
        }
    }
    if (!thumbnail.isEmpty()) loadThumbnail(thumbnail, m_infoGeneration);
}

void VideoDownloaderDialog::showVideoInfoError(const QString& message)
{
    m_videoInfoReady = false;
    m_nativeHeight = 0;
    m_infoTitle->setText(L("Video information unavailable", "영상 정보를 불러올 수 없음"));
    m_infoDetails->setText(message.isEmpty()
        ? L("The link may be private, unsupported, or temporarily unavailable. You can still try downloading it.",
            "비공개이거나 지원하지 않는 링크일 수 있습니다. 그래도 다운로드를 시도할 수 있습니다.")
        : message);
}

void VideoDownloaderDialog::loadThumbnail(const QString& url, quint64 generation)
{
    // The URL comes from the video metadata, so treat it as untrusted: no localhost/private/
    // metadata targets (also after redirects), no non-http(s) schemes, and a hard size cap.
    QNetworkReply* reply = SecurityHelpers::getUntrusted(*m_network, url, kMaxThumbnailBytes);
    if (!reply) return;
    m_thumbnailReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation] {
        const QByteArray data = reply->readAll();
        const bool succeeded = reply->error() == QNetworkReply::NoError && data.size() <= kMaxThumbnailBytes;
        reply->deleteLater();
        if (generation != m_infoGeneration) return;
        if (m_thumbnailReply == reply) m_thumbnailReply = nullptr;
        QPixmap image;
        if (succeeded && image.loadFromData(data)) {
            m_thumbnail->setText(QString());
            m_thumbnail->setPixmap(image.scaled(m_thumbnail->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
    });
}

void VideoDownloaderDialog::ensureDownloaderAndStart()
{
    if (!SecurityHelpers::isSafeDownloadUrl(m_url->text())) {
        QMessageBox::warning(this, L("Video Downloader", "비디오 다운로더"), L("Paste a valid http or https video link.", "올바른 http 또는 https 영상 링크를 붙여넣으세요."));
        m_url->setFocus();
        return;
    }
    if (m_folder->text().trimmed().isEmpty() || !QDir().mkpath(m_folder->text().trimmed())) {
        QMessageBox::warning(this, L("Save location", "저장 위치"), L("Choose a folder that can be created.", "만들 수 있는 폴더를 선택하세요."));
        return;
    }
    QSettings().setValue("videoDownloader/dir", QDir::fromNativeSeparators(m_folder->text().trimmed()));
    if (!downloaderPath().isEmpty()) {
        startDownload();
        return;
    }
#ifdef Q_OS_ANDROID
    startDownload();
    return;
#endif
#ifdef Q_OS_WIN
    installDownloader(false);
#else
    QMessageBox::information(this, L("yt-dlp required", "yt-dlp 필요"),
        L("Install yt-dlp and make it available on PATH, then try again.", "yt-dlp를 설치하고 PATH에 등록한 뒤 다시 시도하세요."));
#endif
}

void VideoDownloaderDialog::startDownload()
{
    m_outputFile.clear();
    m_consoleBuffer.clear();
    m_processOutput.clear();
    m_progress->setValue(0);
    m_log->clear();
    m_statusIcon->setPixmap(Icons::icon("download-progress").pixmap(16, 16));
    setBusy(true);
    m_status->setText(L("Downloading video…", "영상 다운로드 중…"));
#ifdef Q_OS_ANDROID
    m_androidToken = QUuid::createUuid().toString(QUuid::Id128);
    m_androidStatusPath = QDir(m_folder->text().trimmed()).filePath(".charonos-yt-dlp-" + m_androidToken + ".status");
    m_androidLogPath = QDir(m_folder->text().trimmed()).filePath(".charonos-yt-dlp-" + m_androidToken + ".log");
    m_androidLogOffset = 0;
    m_androidStarted.start();
    QString error;
    if (!Platform::startYtDlpDownload(m_url->text().trimmed(), m_folder->text().trimmed(), m_androidToken,
                                      m_format->currentData().toString(), m_cookies->text().trimmed(), &error)) {
        setBusy(false);
        m_status->setText(L("Android downloader setup is required.", "Android 다운로더 설정이 필요합니다."));
        QMessageBox::information(this, L("Termux setup", "Termux 설정"),
            L("%1\n\nInstall Termux from F-Droid, install yt-dlp in Termux, enable allow-external-apps, and grant CHARONOS the Run Commands permission. See the Termux RUN_COMMAND setup guide.",
              "%1\n\nF-Droid에서 Termux를 설치하고, Termux에서 yt-dlp를 설치한 뒤 allow-external-apps를 켜세요. Android 설정에서 CHARONOS에 Run Commands 권한도 허용해야 합니다. 자세한 내용은 Termux RUN_COMMAND 설정 안내를 참고하세요.").arg(error));
        return;
    }
    m_androidPoll.start(350);
    return;
#endif
    QStringList args{"--ignore-config", "--encoding", "UTF-8", "--newline", "--progress", "--progress-delta", "1", "--no-playlist",
        "--progress-template", "download:CHARONOS_PROGRESS:%(progress._percent_str)s|%(progress._speed_str)s|%(progress._eta_str)s",
        "--print", "after_move:CHARONOS_FILE:%(filepath)s"};
    const QString format = m_format->currentData().toString();
    const int height = m_resolution->currentData().toInt();
    if (format == "video-only") {
        args << "-f" << (height > 0 ? QStringLiteral("bestvideo[height<=%1]/best[height<=%1]").arg(height)
                                    : QStringLiteral("bestvideo/best"));
    }
    else if (format == "audio-only") args << "-f" << "bestaudio/best";
    else {
        args << "-f" << (height > 0 ? QStringLiteral("bv*[height<=%1]+ba/b[height<=%1]").arg(height)
                                    : QStringLiteral("bv*+ba/best"))
             << "--merge-output-format" << "mp4/mkv";
    }
    const QString cookies = m_cookies->text().trimmed();
    if (!cookies.isEmpty()) args << "--cookies" << cookies;
    args << "-o" << QDir(m_folder->text().trimmed()).filePath("%(title).200B [%(id)s].%(ext)s")
         << m_url->text().trimmed();
    const QString appFfmpeg = QDir(QCoreApplication::applicationDirPath()).filePath("ffmpeg.exe");
    if (QFileInfo::exists(appFfmpeg)) {
        args << "--ffmpeg-location" << appFfmpeg;
    } else {
        const QString systemFfmpeg = QStandardPaths::findExecutable("ffmpeg.exe");
        if (!systemFfmpeg.isEmpty()) args << "--ffmpeg-location" << systemFfmpeg;
    }
    m_process.setProgram(downloaderPath());
    m_process.setArguments(args);
    m_process.setWorkingDirectory(m_folder->text().trimmed());
    m_process.start();
    if (!m_process.waitForStarted(3000)) {
        setBusy(false);
        m_status->setText(L("Could not start yt-dlp: %1", "yt-dlp를 실행하지 못했습니다: %1").arg(m_process.errorString()));
    }
}

void VideoDownloaderDialog::appendOutput(const QString& text)
{
    m_processOutput += text.toUtf8();
    m_consoleBuffer += text.toUtf8();
    while (true) {
        const int end = m_consoleBuffer.indexOf('\n');
        if (end < 0) break;
        const QString line = QString::fromUtf8(m_consoleBuffer.left(end)).trimmed();
        m_consoleBuffer.remove(0, end + 1);
        if (line.startsWith("CHARONOS_PROGRESS:")) updateProgress(line.mid(18));
        else if (line.contains(QRegularExpression(R"(\[download\]\s+\d+(?:\.\d+)?%)"))) {
            const auto match = QRegularExpression(R"(\[download\]\s+(\d+(?:\.\d+)?%).*?(?:at\s+([^\s]+))?.*?(?:ETA\s+([^\s]+))?)").match(line);
            if (match.hasMatch()) updateProgress(match.captured(1) + "|" + match.captured(2) + "|" + match.captured(3));
            else m_log->appendPlainText(line);
        }
        else if (!line.isEmpty() && !line.startsWith("CHARONOS_FILE:")) m_log->appendPlainText(line);
        else if (line.startsWith("CHARONOS_FILE:")) m_outputFile = line.mid(QStringLiteral("CHARONOS_FILE:").size()).trimmed();
    }
    const int carriage = m_consoleBuffer.lastIndexOf('\r');
    if (carriage >= 0) {
        const QString line = QString::fromUtf8(m_consoleBuffer.left(carriage)).trimmed();
        m_consoleBuffer.remove(0, carriage + 1);
        if (line.startsWith("CHARONOS_PROGRESS:")) updateProgress(line.mid(18));
    }
}

void VideoDownloaderDialog::setSourceImportResult(bool added)
{
    if (added) {
        m_status->setText(L("Added to Sources: %1", "Sources에 추가됨: %1").arg(QFileInfo(m_outputFile).fileName()));
    } else {
        m_status->setText(L("Downloaded, but could not add the file to Sources. Check the message above.",
                            "다운로드했지만 Sources에 추가하지 못했습니다. 위 메시지를 확인하세요."));
    }
}

void VideoDownloaderDialog::updateProgress(const QString& text)
{
    const QStringList values = text.split('|');
    if (values.isEmpty()) return;
    bool ok = false;
    QString percentText = values[0];
    const double percent = percentText.remove('%').trimmed().toDouble(&ok);
    if (ok) m_progress->setValue(qBound(0, int(percent), 100));
    QString status = L("Downloading", "다운로드 중");
    if (ok) status += QStringLiteral(" · %1%").arg(int(percent));
    if (values.size() > 1 && !values[1].trimmed().isEmpty()) status += QStringLiteral(" · %1").arg(values[1].trimmed());
    if (values.size() > 2 && !values[2].trimmed().isEmpty()) status += QStringLiteral(" · ETA %1").arg(values[2].trimmed());
    m_status->setText(status);
}

void VideoDownloaderDialog::setBusy(bool busy)
{
    m_url->setEnabled(!busy);
    m_folder->setEnabled(!busy);
    m_format->setEnabled(!busy);
    m_cookies->setEnabled(!busy);
    const bool video = m_format->currentData().toString() != "audio-only";
    m_resolution->setEnabled(!busy && !m_infoLoading && m_videoInfoReady && video);
    m_native->setEnabled(!busy && !m_infoLoading && m_videoInfoReady && m_nativeHeight > 0 && video);
    m_download->setEnabled(!busy && !m_infoLoading);
    m_cancel->setText((busy || m_fetchingInfo) ? L("Cancel", "취소") : L("Close", "닫기"));
}

void VideoDownloaderDialog::cancelOrClose()
{
#ifdef Q_OS_ANDROID
    if (m_androidPoll.isActive()) {
        m_status->setText(L("The Termux download is running. Keep this window open until it finishes.",
                            "Termux에서 다운로드 중입니다. 완료될 때까지 이 창을 열어 두세요."));
        return;
    }
#endif
    if (m_process.state() != QProcess::NotRunning) {
        if (m_fetchingInfo) {
            m_infoDebounce.stop();
            m_infoUrl.clear();
            m_pendingInfoLookup = false;
            m_infoLoading = false;
            showVideoInfoError(L("Video information lookup canceled.", "영상 정보 확인을 취소했습니다."));
            setBusy(false);
        }
        m_process.kill();
    } else {
        reject();
    }
}

void VideoDownloaderDialog::pollAndroidDownload()
{
#ifdef Q_OS_ANDROID
    QFile log(m_androidLogPath);
    if (log.open(QIODevice::ReadOnly) && log.size() > m_androidLogOffset) {
        log.seek(m_androidLogOffset);
        const QString chunk = QString::fromUtf8(log.readAll());
        m_androidLogOffset = log.size();
        const QStringList lines = chunk.split(QRegularExpression("[\\r\\n]+"), Qt::SkipEmptyParts);
        for (const QString& line : lines) {
            if (line.startsWith("CHARONOS_PROGRESS:")) updateProgress(line.mid(18));
            else if (!line.isEmpty()) m_log->appendPlainText(line);
        }
    }

    QFile status(m_androidStatusPath);
    if (!status.open(QIODevice::ReadOnly)) {
        if (!QFileInfo::exists(m_androidLogPath) && m_androidStarted.elapsed() > 30000) {
            m_androidPoll.stop();
            setBusy(false);
            m_status->setText(L("Termux did not start the download. Check its setup and permissions.",
                                "Termux에서 다운로드를 시작하지 못했습니다. 설정과 권한을 확인하세요."));
        }
        return;
    }
    const QStringList lines = QString::fromUtf8(status.readAll()).split(QRegularExpression("[\\r\\n]+"), Qt::SkipEmptyParts);
    QString filePath;
    int exitCode = -1;
    for (const QString& line : lines) {
        if (line.startsWith("CHARONOS_FILE:")) filePath = line.mid(QStringLiteral("CHARONOS_FILE:").size()).trimmed();
        else if (line.startsWith("CHARONOS_EXIT:")) exitCode = line.mid(QStringLiteral("CHARONOS_EXIT:").size()).toInt();
    }
    if (exitCode < 0) return;
    m_androidPoll.stop();
    setBusy(false);
    if (exitCode == 0 && QFileInfo::exists(filePath)) {
        m_outputFile = filePath;
        m_status->setText(L("Download complete. Adding to Sources…", "다운로드 완료. Sources에 추가하는 중…"));
        m_progress->setValue(100);
        emit downloaded(m_outputFile);
        QFile::remove(m_androidStatusPath);
        QFile::remove(m_androidLogPath);
        QFile::remove(QDir(m_folder->text().trimmed()).filePath(".charonos-yt-dlp-" + m_androidToken + ".sh"));
    } else {
        const bool formatUnavailable = m_log->toPlainText().contains("Requested format is not available", Qt::CaseInsensitive);
        m_status->setText(formatUnavailable
            ? L("Update yt-dlp in Termux with `python -m pip install -U yt-dlp`, then retry.",
                "Termux에서 `python -m pip install -U yt-dlp`로 yt-dlp를 업데이트한 뒤 다시 시도하세요.")
            : L("Download failed. Check the Termux setup and log.", "다운로드에 실패했습니다. Termux 설정과 로그를 확인하세요."));
    }
#endif
}

void VideoDownloaderDialog::reject()
{
#ifdef Q_OS_ANDROID
    if (m_androidPoll.isActive()) {
        cancelOrClose();
        return;
    }
#endif
    QDialog::reject();
}

void VideoDownloaderDialog::browseFolder()
{
    const QString folder = QFileDialog::getExistingDirectory(this, L("Save videos to", "영상 저장 위치"), m_folder->text());
    if (!folder.isEmpty()) m_folder->setText(QDir::toNativeSeparators(folder));
}
