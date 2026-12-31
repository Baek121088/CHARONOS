#include "FileAssociation.h"
#include "Lang.h"
#include "app/Edition.h"
#include "app/Open3DRelay.h"
#include "platform/Platform.h"
#include "ui/LayerWidgets.h"
#include "ui/MainWindow.h"
#include "ui/SetupWizard.h"
#include "ui/Style.h"

#include <QApplication>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QLibraryInfo>
#include <QListWidget>
#include <QMainWindow>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>
#include <QTranslator>
#include <QSurfaceFormat>

#include <cstdio>

#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
extern "C" {
#include <libavcodec/jni.h>
}
#endif

namespace {

// Runtime geometry probe (CHARONOS_LAYOUT_PROBE=<file>). Builds the real AnimFrameDelegate /
// LayerRowDelegate on real QListWidgets with the exact production configuration and writes the
// measured rectangles to <file>. Used to verify that the 150x84 thumbnail is not collapsed by a
// parent layout, a stylesheet or a view-mode delegate swap.
int runLayoutProbe(const QString& out)
{
    QTextStream ts(stdout);
    QFile f(out);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return 2;
    QTextStream os(&f);

    auto measure = [&](QListWidget* list, const QString& what) {
        list->resize(900, 400);
        list->show();
        QApplication::processEvents();
        const QRect first = list->visualItemRect(list->item(0));
        os << what << "\n";
        os << "  viewMode=" << (list->viewMode() == QListView::IconMode ? "IconMode" : "ListMode") << "\n";
        os << "  iconSize=" << list->iconSize().width() << "x" << list->iconSize().height() << "\n";
        os << "  gridSize=" << list->gridSize().width() << "x" << list->gridSize().height() << "\n";
        os << "  item0.sizeHint=" << list->item(0)->sizeHint().width() << "x" << list->item(0)->sizeHint().height() << "\n";
        os << "  visualItemRect(item0)=" << first.width() << "x" << first.height() << "\n";
        os << "  viewport=" << list->viewport()->width() << "x" << list->viewport()->height() << "\n";
        os << "  movement=" << (list->movement() == QListView::Static ? "Static" : "FREE/SNAP") << "\n";
        os << "  wrapping=" << (list->isWrapping() ? "true" : "false") << "\n";
        os << "  flow=" << (list->flow() == QListView::LeftToRight ? "LeftToRight" : "TopToBottom") << "\n";
        os << "  dragDropMode=" << int(list->dragDropMode()) << " dragEnabled=" << (list->dragEnabled() ? "true" : "false") << "\n";
        os << "  vScroll=" << (list->verticalScrollBarPolicy() == Qt::ScrollBarAlwaysOff ? "off" : "asNeeded") << "\n";
    };

    // Bottom strip
    {
        AnimFrameList list;
        configureAnimList(&list, true);
        for (int i = 0; i < 6; ++i) {
            auto* it = new QListWidgetItem(&list);
            it->setText(QString::number(i + 1));
            it->setData(Qt::UserRole, QVariant::fromValue<qint64>(i));
            it->setData(RoleFrameImage, QImage(layerui::kFrameThumbW, layerui::kFrameThumbH, QImage::Format_ARGB32));
            it->setSizeHint(QSize(layerui::kItemW, layerui::kItemH));
        }
        auto* add = new QListWidgetItem(QStringLiteral("+"), &list);
        add->setData(Qt::UserRole, QStringLiteral("+"));
        add->setSizeHint(QSize(layerui::kItemW, layerui::kItemH));
        measure(&list, QStringLiteral("BOTTOM"));
        os << "  frameItems=" << list.frameItemCount() << " (expect 6)\n";
    }
    // Right sidebar
    {
        AnimFrameList list;
        configureAnimList(&list, false);
        for (int i = 0; i < 6; ++i) {
            auto* it = new QListWidgetItem(&list);
            it->setText(QString::number(i + 1));
            it->setData(Qt::UserRole, QVariant::fromValue<qint64>(i));
            it->setData(RoleFrameImage, QImage(layerui::kListThumbW, layerui::kListThumbH, QImage::Format_ARGB32));
            it->setSizeHint(QSize(layerui::kListRowW, layerui::kListRowH));
        }
        measure(&list, QStringLiteral("RIGHT"));
    }
    // Which resizeDocks() orientation changes a bottom dock's height?
    {
        QMainWindow win;
        auto* central = new QWidget(&win);
        central->setMinimumSize(400, 300);
        win.setCentralWidget(central);  // without this the dock swallows the whole window
        auto* dock = new QDockWidget(QStringLiteral("Anim"), &win);
        dock->setMinimumHeight(layerui::kItemH + 52);
        win.addDockWidget(Qt::BottomDockWidgetArea, dock);
        win.resize(1200, 800);
        win.show();
        QApplication::processEvents();
        const int h0 = dock->height();
        const QList<QDockWidget*> one{ dock };
        QList<int> target{ 260 };
        win.resizeDocks(one, target, Qt::Vertical);
        QApplication::processEvents();
        const int hV = dock->height();
        const int wV = dock->width();
        win.resizeDocks(one, target, Qt::Horizontal);
        QApplication::processEvents();
        const int hH = dock->height();
        const int wH = dock->width();
        os << "DOCKRESIZE\n";
        os << "  initial=" << h0 << "x" << wV << "\n";
        os << "  afterVertical(height)=" << hV << " width=" << wV << "\n";
        os << "  afterHorizontal(height)=" << hH << " width=" << wH << "\n";
        const bool verticalChangesHeight = std::abs(hV - 260) <= std::abs(hH - 260);
        os << "  => use Qt::" << (verticalChangesHeight ? "Vertical" : "Horizontal") << " for a bottom dock height\n";
    }

    // Layer rows
    {
        QListWidget list;
        list.setItemDelegate(new LayerRowDelegate(&list));
        list.setUniformItemSizes(true);
        for (int i = 0; i < 3; ++i) {
            auto* it = new QListWidgetItem(QStringLiteral("Layer %1").arg(i + 1), &list);
            it->setSizeHint(QSize(0, layerui::kRowH));
            it->setData(Qt::UserRole, QStringLiteral("layer_%1").arg(i));
            it->setData(Qt::UserRole + 1, QImage(layerui::kThumbW, layerui::kThumbH, QImage::Format_ARGB32));
        }
        list.resize(300, 200);
        list.show();
        QApplication::processEvents();
        os << "LAYERS\n";
        os << "  rowHeight=" << list.visualItemRect(list.item(0)).height() << "\n";
        os << "  rowWidth=" << list.visualItemRect(list.item(0)).width() << "\n";
        const LayerRowLayout l = layerRowLayout(list.visualItemRect(list.item(0)));
        os << "  eye=" << l.eye.width() << "x" << l.eye.height()
           << " thumb=" << l.thumb.width() << "x" << l.thumb.height()
           << " lock=" << l.lock.width() << "x" << l.lock.height() << "\n";
    }

    f.close();
    ts << "layout probe written to " << out << "\n";
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    QSurfaceFormat format;
    format.setSwapInterval(1);
    format.setDepthBufferSize(0);
    format.setStencilBufferSize(8);  // QPainter on QOpenGLWidget uses stencil for clipping
    // MSAA: 0 on desktop. QPainter's Antialiasing render hint still smooths vector overlays via
    // the GL paint engine's own coverage; MSAA only compounds the framebuffer reallocation cost on
    // fullscreen resize, which at QHD+ is large enough to reset the GPU display output on some
    // driver/monitor combos (monitor briefly turns off). Video textures use GL_LINEAR (smooth).
    format.setSamples(0);
#ifdef Q_OS_ANDROID
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(3, 0);  // GL_RG / unpack row length for the planar video textures
#endif
    QSurfaceFormat::setDefaultFormat(format);
    // Fractional Windows scales (125%, 150%) keep their real ratio instead of rounding to 100% or
    // 200%. Layouts stay proportional and the icon engine renders at the resulting pixel density.
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#ifdef Q_OS_ANDROID
    QApplication::setAttribute(Qt::AA_DontUseNativeMenuBar);  // the menu bar is drawn by the app
#endif

    // --mcp-stdio: run CHARONOS MCP on stdin/stdout, headlessly (offscreen Qt platform), so an MCP
    // client can drive CHARONOS even on a machine with no interactive desktop. Launched by
    // the charonos-mcp.exe bridge when the GUI is not reachable, or run directly.
    bool mcpStdio = false;
    for (int i = 1; i < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]) == QStringLiteral("--mcp-stdio")) { mcpStdio = true; break; }
    }
#ifndef CHARONOS_LITE
    if (mcpStdio) {
        // Headless MCP. The offscreen platform plugin ships with Qt but windeployqt does not copy
        // it by default; when it is missing Qt blocks in its "no platform plugin" dialog before
        // MCP ever starts. Ask for offscreen only when the plugin is really there, otherwise fall
        // back to the normal platform: MCP still answers (with a window) instead of hanging.
        const QString argv0 = argc > 0 ? QString::fromLocal8Bit(argv[0]) : QString();
        const QString beside = QFileInfo(argv0).absolutePath() + QStringLiteral("/platforms/qoffscreen.dll");
        const QString installed = QLibraryInfo::path(QLibraryInfo::PluginsPath) + QStringLiteral("/platforms/qoffscreen.dll");
        if (QFileInfo::exists(beside) || QFileInfo::exists(installed))
            qputenv("QT_QPA_PLATFORM", "offscreen");
        else
            std::fprintf(stderr, "CHARONOS: platforms/qoffscreen.dll is missing; MCP runs with a window.\n");
    }
#endif

    QApplication app(argc, argv);

    // Headless geometry probe (CHARONOS_LAYOUT_PROBE=<file>): measure the real delegates without a
    // window manager, write the numbers, and exit.
    if (const QString probe = qEnvironmentVariable("CHARONOS_LAYOUT_PROBE"); !probe.isEmpty())
        return runLayoutProbe(probe);
#ifdef Q_OS_ANDROID
    // FFmpeg's MediaCodec encoder (H.264 export) talks to Java through the app's VM.
    av_jni_set_java_vm(QJniEnvironment::javaVM(), nullptr);
    // Qt's own file dialog works on plain paths (the system picker hands out content:// URIs that
    // FFmpeg and a project file opened on Windows could not use); it starts in shared storage.
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QDir::setCurrent(QStringLiteral("/storage/emulated/0"));
#endif
    // Settings in a folder instead of the registry: a portable install ("portable.ini" next to the
    // exe) or a test run (CHARONOS_SETTINGS_DIR) leaves the user's own settings alone.
    const QString settingsDir = qEnvironmentVariable("CHARONOS_SETTINGS_DIR");
    const bool portable = !Platform::isAndroid() && QFileInfo::exists(QApplication::applicationDirPath() + QStringLiteral("/portable.ini"));
    if (!settingsDir.isEmpty() || portable) {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                           settingsDir.isEmpty() ? QApplication::applicationDirPath() + QStringLiteral("/settings") : settingsDir);
    }
    QApplication::setOrganizationName("CHARONOS");
    QApplication::setApplicationName(Edition::settingsName());
    QApplication::setApplicationDisplayName(Edition::productName());

    // Maya's "Send to CHARONOS" starts "CHARONOS.exe --open-3d <file>": a CHARONOS that is already
    // running takes the file and this process ends; otherwise this one opens it once it is up.
    QStringList startArgs = app.arguments().mid(1);
    const QString open3d = Open3DRelay::takeOpen3DArg(startArgs);
    if (!mcpStdio && !open3d.isEmpty() && Open3DRelay::forward(open3d)) return 0;
    if (!Edition::lite) {
        // Carry the settings over from the FrameReview days (language, brush, audio, recent files...).
        QSettings now;
        if (now.allKeys().isEmpty()) {
            QSettings old(QStringLiteral("FrameReview"), QStringLiteral("FrameReview"));
            for (const QString& key : old.allKeys()) now.setValue(key, old.value(key));
        }
    }
    QApplication::setApplicationVersion(FRAMEREVIEW_VERSION);
    applyDarkTheme(app);
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/app.png")));
    // A completed update leaves its installer in a private temp folder. Remove only the two file
    // names this app creates, then the folder if it is empty. Never delete unrelated user files.
    {
        QSettings settings;
        const QString pending = settings.value(QStringLiteral("update/pendingTempDir")).toString();
        if (!pending.isEmpty()) {
            const QString tempRoot = QDir::toNativeSeparators(QFileInfo(
                QStandardPaths::writableLocation(QStandardPaths::TempLocation)).canonicalFilePath());
            const QFileInfo dirInfo(pending);
            const QString dirPath = QDir::toNativeSeparators(dirInfo.canonicalFilePath());
            if (!tempRoot.isEmpty() && !dirPath.isEmpty() && dirInfo.isDir() &&
                dirPath.startsWith(tempRoot + QDir::separator(), Qt::CaseInsensitive)) {
                QDir d(dirPath);
                for (const QString& name : { QStringLiteral("update.exe"), QStringLiteral("update.apk") })
                    if (d.exists(name)) d.remove(name);
                if (d.entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty())
                    QDir().rmdir(dirPath);
                settings.remove(QStringLiteral("update/pendingTempDir"));
            }
        }
    }
#ifdef Q_OS_WIN
    if (!mcpStdio) registerFrvmAssociation(!Edition::lite);  // double-clicking a .frvm opens the full build; Lite is in "Open with"
#endif

    // First run: language, start layout, memory, folders, updates. Closing it keeps the defaults.
    // Nobody can click the wizard headlessly, so skip it in MCP-stdio mode.
    if (!mcpStdio && SetupWizard::needed()) {
        SetupWizard wizard;
        if (Platform::isAndroid()) wizard.setWindowState(Qt::WindowMaximized);
        if (wizard.exec() != QDialog::Accepted) SetupWizard::applyDefaults();
    }

    // UI language: English, Korean, Japanese or Chinese (chosen in setup or Edit > Settings > Language).
    Lang::set(Lang::fromCode(QSettings().value("ui/language", "en").toString()));

    // Localized labels for Qt's own dialogs (Yes/No, Save/Discard, file dialogs).
    QTranslator qtTr;
    QString qtQmName;
    switch (Lang::current()) {
    case Lang::Korean:   qtQmName = QStringLiteral("qtbase_ko"); break;
    case Lang::Japanese: qtQmName = QStringLiteral("qtbase_ja"); break;
    case Lang::Chinese:  qtQmName = QStringLiteral("qtbase_zh_CN"); break;
    case Lang::English:
    default: break;
    }
    if (!qtQmName.isEmpty() &&
        (qtTr.load(qtQmName, QStringLiteral(":/translations")) ||
         qtTr.load(qtQmName, QApplication::applicationDirPath() + QStringLiteral("/translations"))))
        QApplication::installTranslator(&qtTr);

#ifndef CHARONOS_LITE
    if (mcpStdio) {
        // Headless: create everything, show nothing, serve CHARONOS MCP on stdin/stdout.
        MainWindow window;
        window.show();   // offscreen: invisible; lets layout initialise normally
        QApplication::processEvents();
        if (!window.startMcpStdio()) {
            std::fprintf(stderr, "CHARONOS: could not start MCP on stdin/stdout (MCP access is disabled or stdin is unavailable).\n");
            return 3;
        }
        std::fprintf(stderr, "CHARONOS: serving CHARONOS MCP on stdin/stdout.\n");
        return app.exec();
    }
#endif

    MainWindow window;
    if (Platform::isAndroid()) window.showMaximized();
    else window.show();

    if (!startArgs.isEmpty()) window.openPaths(startArgs);
    if (!open3d.isEmpty()) window.openModel3DPath(open3d);

    return app.exec();
}
