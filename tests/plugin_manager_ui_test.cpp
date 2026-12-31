// Phase 3 + Item #6 + Item #7:
// - Edit -> Plugins opens the real manager; backend reflects state.
// - Timeline & Tracking Official Plugins: disabled by default, hidden when disabled,
//   reappear in exact original positions when enabled, hide again when disabled.
// - Japanese (ja) & Simplified Chinese (zh) localization + Settings/Plugin UI verification.

#include "Lang.h"
#include "bridge/MayaPlayblastBridge.h"
#include "model/Annotation.h"
#include "model/AnnotationPainter.h"
#include "model/Mesh3D.h"
#include "ui/MainWindow.h"
#include "ui/Style.h"
#include "ui/Viewport3D.h"
#include "plugins/HostContext.h"
#include "plugins/NullPluginRuntime.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginManagerDock.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include <QToolButton>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QWheelEvent>
#include <QtEndian>
#include <QtCore/private/qzipwriter_p.h>

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace charonos::plugins;

namespace {

void wait(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
}

const char* kManifest = R"({"id":"org.charonos.demo","name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo:activate","permissions":["read_metadata"]})";

bool makeZip(const QString& path)
{
    QZipWriter writer(path);
    writer.addFile(QStringLiteral("manifest.json"), QByteArray(kManifest));
    writer.addFile(QStringLiteral("demo.py"), QByteArray("def activate():\n    pass\n"));
    writer.close();
    return QFile::exists(path);
}

int menuActionIndex(QMenuBar* bar, QMenu* target)
{
    if (!bar || !target) return -1;
    const QList<QAction*> acts = bar->actions();
    for (int i = 0; i < acts.size(); ++i)
        if (acts[i]->menu() == target) return i;
    return -1;
}

}  // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    applyDarkTheme(app);
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);

    QTemporaryDir root;
    if (!root.isValid()) return 1;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.filePath(QStringLiteral("settings")));
    QDir().mkpath(root.filePath(QStringLiteral("user")));
    const QString archive = root.filePath(QStringLiteral("demo.chplugin"));
    if (!makeZip(archive)) return 1;

    int failures = 0;
    auto check = [&](bool condition, const char* what) {
        if (!condition) {
            std::printf("FAIL  %s\n", what);
            ++failures;
        }
    };

    PluginHost host(nullptr, root.path(), std::make_unique<NullPluginRuntime>());
    QString error;
    check(host.installArchive(archive, &error), "demo plugin installs");
    check(host.initialize(), "host initializes");
    PluginManagerDock dock(&host);
    dock.show();
    wait(20);
    check(PluginManagerDock::trustWarningText().contains(QStringLiteral("risk")), "trust warning text is present");
    dock.setAutoConfirmForTesting(true);
    check(dock.confirmInstall(), "trust confirmation returns true when approved");
    check(dock.tabWidget()->count() == 4, "Plugin Manager has 4 tabs");
    check(dock.installedCount() == 1, "Installed tab has the real record");
    check(host.setEnabled(QStringLiteral("org.charonos.demo"), true, &error), "enable succeeds");
    dock.refresh();
    check(dock.installedCount() == 1, "Installed tab still has the record");
    check(dock.installedStateText(0).toLower().contains(QStringLiteral("loaded")),
          "Installed tab reflects loaded state");
    check(host.setEnabled(QStringLiteral("org.charonos.demo"), false, &error), "disable succeeds");
    dock.refresh();
    check(dock.installedStateText(0).toLower().contains(QStringLiteral("disabled")),
          "Installed tab reflects disabled state");
    // Store flow: a newer package in packages/ shows up in Discover and Updates and can be applied.
    {
        QDir().mkpath(root.filePath(QStringLiteral("packages")));
        const QString next = root.filePath(QStringLiteral("packages/demo-1.1.0.chplugin"));
        QZipWriter writer(next);
        writer.addFile(QStringLiteral("manifest.json"),
                       QByteArray(kManifest).replace("\"1.0.0\"", "\"1.1.0\"").replace(
                           "\"permissions\"", "\"description\":\"Demo plugin for the store test.\",\"author\":\"QA\",\"permissions\""));
        writer.addFile(QStringLiteral("demo.py"), QByteArray("def activate():\n    pass\n"));
        writer.close();
        dock.refresh();
        check(dock.discoverCount() == 1, "Discover lists the package in packages/");
        check(dock.updateCount() == 1, "Updates lists the newer package");
        check(dock.tabWidget()->tabText(2).contains(QStringLiteral("1")), "Updates tab shows the pending count");
        check(dock.findChild<QWidget*>(QStringLiteral("PluginInstallCard")) != nullptr, "Discover has the install-from-file card");
        check(!PluginManagerDock::guideUrl().isEmpty() && PluginManagerDock::guideUrl().contains(QStringLiteral("PLUGIN_GUIDE.html")),
              "Guide button points at PLUGIN_GUIDE.html");
        dock.resize(1040, 680);
        dock.tabWidget()->setCurrentIndex(2);
        wait(20);
        dock.grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/plugin_manager_updates.png"));
        check(host.updateArchive(next, &error), "update from packages/ succeeds");
        dock.refresh();
        check(dock.updateCount() == 0, "Updates empties after updating");
        const PluginRecord* updated = host.find(QStringLiteral("org.charonos.demo"));
        check(updated && updated->version == QStringLiteral("1.1.0"), "record has the new version");
        check(updated && updated->description == QStringLiteral("Demo plugin for the store test.") && updated->author == QStringLiteral("QA"),
              "manifest description/author reach the record");
        dock.tabWidget()->setCurrentIndex(0);
        wait(20);
        dock.grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/plugin_manager_discover.png"));
        QFile::remove(next);
        dock.refresh();
    }
    check(host.uninstall(QStringLiteral("org.charonos.demo"), &error), "uninstall succeeds");
    dock.refresh();
    check(dock.installedCount() == 0, "Installed tab reflects uninstall");
    host.shutdown();

    // B: a plugin already installed in the user root is discovered by the app host.
    {
        PluginHost persisted(nullptr);
        QString installError;
        check(persisted.installArchive(archive, &installError, true), "persisted plugin installs for restart test");
        persisted.shutdown();
    }

    MainWindow window;
    window.resize(1200, 800);
    window.move(357, 1440);
    window.show();
    wait(80);

    // ---- Official Timeline & Tracking plugins: disabled by default ----
    PluginHost* appHost = window.pluginHost();
    check(appHost != nullptr, "MainWindow initializes PluginHost on startup");
    const PluginRecord* tlRec = appHost ? appHost->find(QStringLiteral("org.charonos.timeline")) : nullptr;
    const PluginRecord* trRec = appHost ? appHost->find(QStringLiteral("org.charonos.tracking")) : nullptr;
    check(tlRec != nullptr && tlRec->rootKind == QLatin1String("official"), "Official Timeline plugin is discovered");
    check(trRec != nullptr && trRec->rootKind == QLatin1String("official"), "Official Tracking plugin is discovered");
    check(tlRec && !tlRec->enabled && !window.isTimelinePluginEnabled(), "Official Timeline plugin is disabled by default");
    check(trRec && !trRec->enabled && !window.isTrackingPluginEnabled(), "Official Tracking plugin is disabled by default");

    QMenu* timelineMenu = window.findChild<QMenu*>(QStringLiteral("TimelineMenu"));
    QMenu* trackingMenu = window.findChild<QMenu*>(QStringLiteral("TrackingMenu"));
    QDockWidget* timelineDock = window.findChild<QDockWidget*>(QStringLiteral("TimelineEditorDock"));
    QDockWidget* trackingDock = window.findChild<QDockWidget*>(QStringLiteral("TrackingManager"));
    QAction* winTimeline = window.findChild<QAction*>(QStringLiteral("Window/Timeline"));
    QAction* winTracking = window.findChild<QAction*>(QStringLiteral("Window/Tracking"));

    check(timelineMenu && !timelineMenu->menuAction()->isVisible(), "Timeline menu is hidden when official plugin is disabled");
    check(trackingMenu && !trackingMenu->menuAction()->isVisible(), "Tracking menu is hidden when official plugin is disabled");
    check(timelineDock && timelineDock->isHidden(), "Timeline dock is hidden when official plugin is disabled");
    check(trackingDock && trackingDock->isHidden(), "Tracking dock is hidden when official plugin is disabled");
    check(winTimeline && !winTimeline->isVisible(), "Window -> Timeline action is hidden when disabled");
    check(winTracking && !winTracking->isVisible(), "Window -> Tracking Manager action is hidden when disabled");

    QString uninstallErr;
    check(appHost && !appHost->uninstall(QStringLiteral("org.charonos.timeline"), &uninstallErr),
          "Official plugin cannot be uninstalled");

    // Enable Official Timeline & Tracking plugins -> appear in exact original positions.
    const int tlIdxBefore = menuActionIndex(window.menuBar(), timelineMenu);
    const int trIdxBefore = menuActionIndex(window.menuBar(), trackingMenu);
    QString toggleErr;
    check(appHost && appHost->setEnabled(QStringLiteral("org.charonos.timeline"), true, &toggleErr),
          "Official Timeline plugin enables");
    check(appHost && appHost->setEnabled(QStringLiteral("org.charonos.tracking"), true, &toggleErr),
          "Official Tracking plugin enables");
    wait(40);

    check(window.isTimelinePluginEnabled(), "MainWindow marks Timeline official plugin enabled");
    check(window.isTrackingPluginEnabled(), "MainWindow marks Tracking official plugin enabled");
    check(timelineMenu && timelineMenu->menuAction()->isVisible(), "Timeline menu appears when enabled");
    check(trackingMenu && trackingMenu->menuAction()->isVisible(), "Tracking menu appears when enabled");
    check(menuActionIndex(window.menuBar(), timelineMenu) == tlIdxBefore && tlIdxBefore >= 0,
          "Timeline menu stays in its exact original menu bar position");
    check(menuActionIndex(window.menuBar(), trackingMenu) == trIdxBefore && trIdxBefore >= 0,
          "Tracking menu stays in its exact original menu bar position");
    check(winTimeline && winTimeline->isVisible(), "Window -> Timeline action appears when enabled");
    check(winTracking && winTracking->isVisible(), "Window -> Tracking Manager action appears when enabled");
    check(timelineDock && !timelineDock->isHidden(), "Timeline dock appears in its bottom position on enable");
    check(trackingDock && !trackingDock->isHidden(), "Tracking Manager dock appears in its right position on enable");

    // Disable Official Timeline & Tracking plugins -> hide cleanly again.
    check(appHost && appHost->setEnabled(QStringLiteral("org.charonos.timeline"), false, &toggleErr),
          "Official Timeline plugin disables");
    check(appHost && appHost->setEnabled(QStringLiteral("org.charonos.tracking"), false, &toggleErr),
          "Official Tracking plugin disables");
    wait(30);
    check(timelineMenu && !timelineMenu->menuAction()->isVisible(), "Timeline menu hides again when disabled");
    check(trackingMenu && !trackingMenu->menuAction()->isVisible(), "Tracking menu hides again when disabled");
    check(timelineDock && timelineDock->isHidden(), "Timeline dock hides again when disabled");
    check(trackingDock && trackingDock->isHidden(), "Tracking dock hides again when disabled");

    // ---- Edit -> Plugins popup checks ----
    QAction* action = window.findChild<QAction*>(QStringLiteral("command/Plugins"));
    check(action != nullptr, "Edit -> Plugins action exists");
    if (action) {
        action->trigger();
        wait(40);
        check(window.pluginManagerPopup() != nullptr, "plugin manager popup is created");
        check(window.pluginManagerPopup()->isVisible(), "plugin manager popup opens");
        check(window.pluginManagerPopup()->isWindow(), "plugin manager is a standalone window");
        check(window.pluginManagerPopup()->parent() == nullptr, "plugin manager is not docked");
        check(window.menuBar()->findChild<QMenu*>(QStringLiteral("PluginMenu")) == nullptr,
              "no top-level Plugins menu is added");
        auto* manager = qobject_cast<PluginManagerDock*>(window.pluginManagerPopup());
        check(manager && manager->installedCount() >= 3,
              "official plugins (Timeline, Tracking) + persisted plugin are discovered");
        if (manager) {
            manager->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/plugin_manager_ui.png"));
            manager->tabWidget()->setCurrentIndex(1);
            wait(20);
            manager->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/plugin_manager_installed.png"));
            manager->tabWidget()->setCurrentIndex(3);
            wait(20);
            manager->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/plugin_manager_developer.png"));
        }
        window.pluginManagerPopup()->close();
        wait(30);
        check(window.pluginManagerPopup() == nullptr, "popup cleanup clears the pointer");
        action->trigger();
        wait(30);
        check(window.pluginManagerPopup() != nullptr, "popup reopens without a duplicate");
        window.pluginManagerPopup()->close();
        wait(20);
    }

    // ---- Settings dialog & 4-language selector ----
    bool settingsOk = false;
    int langCount = 0;
    QAction* settingsAction = nullptr;
    for (QAction* a : window.findChildren<QAction*>()) {
        if (a->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_Comma)) {
            settingsAction = a;
            break;
        }
    }
    check(settingsAction != nullptr, "Edit -> Settings action exists");
    if (settingsAction) {
        QTimer::singleShot(40, [&] {
            auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (d && d->objectName() == QStringLiteral("SettingsDialog")) {
                auto nav = d->findChildren<QPushButton*>(QStringLiteral("SettingsNav"));
                auto* hud = d->findChild<QCheckBox*>(QStringLiteral("SettingsHud"));
                auto* autoUpdate = d->findChild<QCheckBox*>(QStringLiteral("SettingsAutoUpdate"));
                auto* langCombo = d->findChild<QComboBox*>(QStringLiteral("SettingsLanguage"));
                langCount = langCombo ? langCombo->count() : 0;
                settingsOk = (nav.size() == 5 && hud != nullptr && autoUpdate != nullptr && langCount == 4);
                d->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/settings_general.png"));
                if (nav.size() >= 5) {
                    nav[2]->click();
                    wait(20);
                    d->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/settings_playback.png"));
                }
                d->accept();
            }
        });
        settingsAction->trigger();
        check(settingsOk, "Settings dialog opens with 5 nav items and 4 language options (en/ko/ja/zh)");
    }

    // ---- Japanese (ja) & Simplified Chinese (zh) localization verification ----
    check(Lang::fromCode(QStringLiteral("ja")) == Lang::Japanese, "Lang::fromCode('ja') -> Japanese");
    check(Lang::fromCode(QStringLiteral("zh")) == Lang::Chinese, "Lang::fromCode('zh') -> Chinese");

    Lang::set(Lang::Japanese);
    check(L("File", "파일") == QString::fromUtf8("ファイル"), "Japanese translation: File");
    check(L("Settings", "설정") == QString::fromUtf8("設定"), "Japanese translation: Settings");
    check(L("Timeline", "타임라인") == QString::fromUtf8("タイムライン"), "Japanese translation: Timeline");
    check(L("Tracking", "트래킹") == QString::fromUtf8("トラッキング"), "Japanese translation: Tracking");
    check(L("Plugins", "플러그인") == QString::fromUtf8("プラグイン"), "Japanese translation: Plugins");
    if (settingsAction) {
        QTimer::singleShot(40, [&] {
            if (auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                d->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/settings_ja.png"));
                d->accept();
            }
        });
        settingsAction->trigger();
    }
    if (action) {
        action->trigger();
        wait(30);
        if (auto* manager = qobject_cast<PluginManagerDock*>(window.pluginManagerPopup())) {
            manager->tabWidget()->setCurrentIndex(1);
            wait(20);
            manager->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/plugin_manager_ja.png"));
            window.pluginManagerPopup()->close();
            wait(20);
        }
    }

    Lang::set(Lang::Chinese);
    check(L("File", "파일") == QString::fromUtf8("文件"), "Chinese translation: File");
    check(L("Settings", "설정") == QString::fromUtf8("设置"), "Chinese translation: Settings");
    check(L("Timeline", "타임라인") == QString::fromUtf8("时间线"), "Chinese translation: Timeline");
    check(L("Tracking", "트래킹") == QString::fromUtf8("追踪"), "Chinese translation: Tracking");
    check(L("Plugins", "플러그인") == QString::fromUtf8("插件"), "Chinese translation: Plugins");
    if (settingsAction) {
        QTimer::singleShot(40, [&] {
            if (auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                d->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/settings_zh.png"));
                d->accept();
            }
        });
        settingsAction->trigger();
    }
    if (action) {
        action->trigger();
        wait(30);
        if (auto* manager = qobject_cast<PluginManagerDock*>(window.pluginManagerPopup())) {
            manager->tabWidget()->setCurrentIndex(1);
            wait(20);
            manager->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/plugin_manager_zh.png"));
            window.pluginManagerPopup()->close();
            wait(20);
        }
    }
    Lang::set(Lang::English);

    // =========================================================================
    // Item #12: Text background vertical padding balance & opacity control
    // =========================================================================
    {
        Annotation textA;
        textA.id = QStringLiteral("t_bal");
        textA.type = QStringLiteral("text");
        textA.text = QStringLiteral("This is Test Text Background.");
        textA.fontFamily = QStringLiteral("Malgun Gothic");
        textA.fontSize = 36.0;
        textA.color = QColor(255, 255, 255);
        textA.useBg = true;
        textA.bgColor = QStringLiteral("#202020");
        textA.bgOpacity = 0.45;
        textA.x = 0.08;
        textA.y = 0.16;

        // JSON save/load round-trip preserves bgOpacity.
        const Annotation roundTrip = Annotation::fromJson(textA.toJson());
        check(std::abs(roundTrip.bgOpacity - 0.45) < 1e-6, "Annotation JSON round-trip preserves bgOpacity");

        // Render opaque (100%) and translucent (45%) variants on neutral gray canvas.
        QImage img(820, 240, QImage::Format_ARGB32);
        img.fill(QColor(0x9b, 0x9b, 0x9b));
        {
            QPainter p(&img);
            Annotation opaque = textA;
            opaque.bgOpacity = 1.0;
            opaque.y = 0.12;
            AnnotationPainter::paint(p, opaque, QSizeF(img.size()), 1.0, false);

            Annotation translucent = textA;
            translucent.bgOpacity = 0.45;
            translucent.y = 0.56;
            AnnotationPainter::paint(p, translucent, QSizeF(img.size()), 1.0, false);
        }
        img.save(QCoreApplication::applicationDirPath() + QStringLiteral("/qa_text_bg_balanced.png"));

        // Inspect top half (100% opaque bg #202020 with white text): measure visual top & bottom margins!
        int boxTop = img.height(), boxBottom = -1;
        int glyphTop = img.height(), glyphBottom = -1;
        for (int y = 0; y < 120; ++y) {
            for (int x = 0; x < img.width(); ++x) {
                const QColor c = img.pixelColor(x, y);
                if (c.red() < 60 && c.green() < 60 && c.blue() < 60) {
                    boxTop = std::min(boxTop, y);
                    boxBottom = std::max(boxBottom, y);
                }
                if (c.red() > 210 && c.green() > 210 && c.blue() > 210) {
                    glyphTop = std::min(glyphTop, y);
                    glyphBottom = std::max(glyphBottom, y);
                }
            }
        }
        const int topMargin = glyphTop - boxTop;
        const int bottomMargin = boxBottom - glyphBottom;
        check(boxTop < boxBottom && glyphTop < glyphBottom, "Text background and glyphs rendered");
        check(topMargin >= 6 && bottomMargin >= 6, "Text background has healthy top and bottom padding");
        check(std::abs(topMargin - bottomMargin) <= 3,
              "Text background top and bottom padding are visually balanced");

        // Verify 45% opacity variant blends background with gray canvas (lighter than #202020).
        const QRectF halfRect = AnnotationPainter::textBackgroundRect(
            [&] { Annotation t = textA; t.y = 0.56; return t; }(), QSizeF(img.size()));
        const QColor sampleHalf = img.pixelColor(int(halfRect.left() + 4), int(halfRect.top() + 4));
        check(sampleHalf.red() > 70 && sampleHalf.red() < 130,
              "45% background opacity blends semi-transparently onto canvas");
    }

    // =========================================================================
    // Item #13: Native 3D Loaders (OBJ, FBX ASCII/Binary, USD/USDA/USDZ, ABC, STL)
    // =========================================================================
    QTemporaryDir meshDir;
    check(meshDir.isValid(), "3D test temp dir created");
    const QString objPath = meshDir.filePath(QStringLiteral("cube.obj"));
    {
        QFile f(objPath);
        check(f.open(QIODevice::WriteOnly), "write test OBJ");
        f.write(
            "v -1 0 -1\nv 1 0 -1\nv 1 0 1\nv -1 0 1\n"
            "v -1 2 -1\nv 1 2 -1\nv 1 2 1\nv -1 2 1\n"
            "f 1 2 3 4\nf 5 8 7 6\nf 1 5 6 2\nf 2 6 7 3\nf 3 7 8 4\nf 4 8 5 1\n");
    }
    {
        Mesh3D m; QString err;
        check(Mesh3D::loadFromFile(objPath, m, &err) && m.vertexCount() == 8 && m.triangleCount() == 12,
              "Mesh3D loads Wavefront OBJ quads -> 12 triangles");
    }

    // FBX ASCII
    const QString fbxAsciiPath = meshDir.filePath(QStringLiteral("quad_ascii.fbx"));
    {
        QFile f(fbxAsciiPath);
        check(f.open(QIODevice::WriteOnly), "write test FBX ASCII");
        f.write(
            "; FBX 7.4.0 project file\n"
            "Objects: {\n"
            "  Geometry: 100, \"Geometry::Quad\", \"Mesh\" {\n"
            "    Vertices: *12 { a: -1,0,-1, 1,0,-1, 1,2,-1, -1,2,-1 }\n"
            "    PolygonVertexIndex: *4 { a: 0,1,2,-4 }\n"
            "  }\n"
            "}\n");
    }
    {
        Mesh3D m; QString err;
        check(Mesh3D::loadFromFile(fbxAsciiPath, m, &err) && m.vertexCount() == 4 && m.triangleCount() == 2,
              "Mesh3D loads FBX ASCII");
    }

    // FBX Binary v7400 with zlib-compressed arrays
    const QString fbxBinPath = meshDir.filePath(QStringLiteral("quad_bin.fbx"));
    {
        auto appendU32 = [](QByteArray& b, quint32 v) {
            char buf[4]; qToLittleEndian(v, reinterpret_cast<uchar*>(buf)); b.append(buf, 4);
        };
        auto buildNode = [&](const QByteArray& name, const QByteArray& props, quint32 numProps,
                             const QByteArray& children, quint32 baseOffset) {
            QByteArray node;
            const quint32 headerLen = 13u + quint32(name.size());
            const quint32 endOff = baseOffset + headerLen + quint32(props.size()) + quint32(children.size())
                                 + (children.isEmpty() ? 0u : 13u);
            appendU32(node, endOff);
            appendU32(node, numProps);
            appendU32(node, quint32(props.size()));
            node.append(char(name.size()));
            node.append(name);
            node.append(props);
            node.append(children);
            if (!children.isEmpty()) node.append(QByteArray(13, '\0'));
            return node;
        };

        // Build compressed Vertices (double[12]) and PolygonVertexIndex (int32[4])
        const double vertsD[12] = { -1,0,-1, 1,0,-1, 1,2,-1, -1,2,-1 };
        QByteArray rawV(reinterpret_cast<const char*>(vertsD), sizeof(vertsD));
        QByteArray compV = qCompress(rawV).mid(4);  // strip Qt 4-byte BE size -> pure zlib stream
        QByteArray propV;
        propV.append('d');
        appendU32(propV, 12);
        appendU32(propV, 1);  // zlib encoded
        appendU32(propV, quint32(compV.size()));
        propV.append(compV);

        const qint32 idxI[4] = { 0, 1, 2, -4 };
        QByteArray rawI(reinterpret_cast<const char*>(idxI), sizeof(idxI));
        QByteArray compI = qCompress(rawI).mid(4);
        QByteArray propI;
        propI.append('i');
        appendU32(propI, 4);
        appendU32(propI, 1);  // zlib encoded
        appendU32(propI, quint32(compI.size()));
        propI.append(compI);

        QByteArray fbx;
        fbx.append("Kaydara FBX Binary  \0\x1a\x00", 23);
        appendU32(fbx, 7400);
        const quint32 geomStart = quint32(fbx.size());
        const quint32 childStart = geomStart + 13u + 8u;  // "Geometry" = 8 bytes
        QByteArray vNode = buildNode("Vertices", propV, 1, {}, childStart);
        QByteArray iNode = buildNode("PolygonVertexIndex", propI, 1, {}, childStart + quint32(vNode.size()));
        QByteArray geomNode = buildNode("Geometry", {}, 0, vNode + iNode, geomStart);
        fbx.append(geomNode);
        fbx.append(QByteArray(13, '\0'));  // root sentinel

        QFile f(fbxBinPath);
        check(f.open(QIODevice::WriteOnly), "write test FBX Binary");
        f.write(fbx);
    }
    {
        Mesh3D m; QString err;
        check(Mesh3D::loadFromFile(fbxBinPath, m, &err) && m.vertexCount() == 4 && m.triangleCount() == 2,
              "Mesh3D loads FBX Binary v7400 with zlib-compressed arrays");
    }

    // USDA & USDZ & USDC detection
    const QString usdaPath = meshDir.filePath(QStringLiteral("quad.usda"));
    const QByteArray usdaBytes =
        "#usda 1.0\n"
        "def Mesh \"Quad\" {\n"
        "  int[] faceVertexCounts = [4]\n"
        "  int[] faceVertexIndices = [0, 1, 2, 3]\n"
        "  point3f[] points = [(-1, 0, 0), (1, 0, 0), (1, 2, 0), (-1, 2, 0)]\n"
        "}\n";
    {
        QFile f(usdaPath);
        check(f.open(QIODevice::WriteOnly), "write test USDA");
        f.write(usdaBytes);
        f.close();
        Mesh3D m; QString err;
        check(Mesh3D::loadFromFile(usdaPath, m, &err) && m.vertexCount() == 4 && m.triangleCount() == 2,
              "Mesh3D loads USDA ASCII mesh");
    }
    {
        const QString usdzPath = meshDir.filePath(QStringLiteral("quad.usdz"));
        QZipWriter z(usdzPath);
        z.addFile(QStringLiteral("scene.usda"), usdaBytes);
        z.close();
        Mesh3D m; QString err;
        check(Mesh3D::loadFromFile(usdzPath, m, &err) && m.vertexCount() == 4 && m.triangleCount() == 2,
              "Mesh3D loads USDZ packaged archive");
    }
    {
        const QString usdcPath = meshDir.filePath(QStringLiteral("crate.usdc"));
        QFile f(usdcPath);
        check(f.open(QIODevice::WriteOnly), "write test USDC");
        f.write("PXR-USDC\x00\x00\x00\x00", 12);
        f.close();
        Mesh3D m; QString err;
        check(!Mesh3D::loadFromFile(usdcPath, m, &err) && err.contains(QStringLiteral("OpenUSD")),
              "Mesh3D reports clear guidance for binary USDC Crate");
    }

    // Alembic (.abc Ogawa)
    const QString abcPath = meshDir.filePath(QStringLiteral("quad.abc"));
    {
        auto appendU64 = [](QByteArray& b, quint64 v) {
            char buf[8]; qToLittleEndian(v, reinterpret_cast<uchar*>(buf)); b.append(buf, 8);
        };
        QByteArray abc;
        abc.append("Ogawa", 5);
        abc.append('\0'); abc.append('\0'); abc.append('\x01');
        appendU64(abc, 0);  // placeholder root offset

        auto addData = [&](const QByteArray& payload) -> quint64 {
            const quint64 off = quint64(abc.size());
            appendU64(abc, quint64(payload.size()));
            abc.append(payload);
            return off | (quint64(1) << 63);
        };
        auto addGroup = [&](const QVector<quint64>& kids) -> quint64 {
            const quint64 off = quint64(abc.size());
            appendU64(abc, quint64(kids.size()));
            for (quint64 k : kids) appendU64(abc, k);
            return off;
        };

        // 16-byte hash prefix + 4 float3 vertices
        QByteArray pBytes(16, '\x11');
        const float pts[12] = { -1,0,0, 1,0,0, 1,2,0, -1,2,0 };
        pBytes.append(reinterpret_cast<const char*>(pts), sizeof(pts));
        QByteArray idxBytes(16, '\x22');
        const qint32 fidx[4] = { 0, 1, 2, 3 };
        idxBytes.append(reinterpret_cast<const char*>(fidx), sizeof(fidx));
        QByteArray cntBytes(16, '\x33');
        const qint32 fcnt[1] = { 4 };
        cntBytes.append(reinterpret_cast<const char*>(fcnt), sizeof(fcnt));
        QByteArray hdrBytes("P|.faceIndices|.faceCounts");

        const quint64 pGrp = addGroup({ addData(pBytes) });
        const quint64 iGrp = addGroup({ addData(idxBytes) });
        const quint64 cGrp = addGroup({ addData(cntBytes) });
        const quint64 hData = addData(hdrBytes);
        const quint64 rootGrp = addGroup({ pGrp, iGrp, cGrp, hData });

        char rootBuf[8]; qToLittleEndian(rootGrp, reinterpret_cast<uchar*>(rootBuf));
        abc.replace(8, 8, rootBuf, 8);

        QFile f(abcPath);
        check(f.open(QIODevice::WriteOnly), "write test Alembic Ogawa");
        f.write(abc);
        f.close();
        Mesh3D m; QString err;
        check(Mesh3D::loadFromFile(abcPath, m, &err) && m.vertexCount() == 4 && m.triangleCount() == 2,
              "Mesh3D loads Alembic (.abc) Ogawa PolyMesh");
    }

    // =========================================================================
    // Item #13: Official 3D Viewport plugin, New Project UI & Maya Navigation
    // =========================================================================
    const PluginRecord* v3dRec = appHost ? appHost->find(QStringLiteral("org.charonos.viewport3d")) : nullptr;
    check(v3dRec != nullptr && v3dRec->rootKind == QLatin1String("official"),
          "Official 3D Viewport plugin is discovered");
    check(v3dRec && !v3dRec->enabled && !window.isViewport3dPluginEnabled(),
          "Official 3D Viewport plugin is disabled by default");
    QAction* win3d = window.findChild<QAction*>(QStringLiteral("Window/Viewport3D"));
    check(win3d && !win3d->isVisible(), "Window -> 3D Viewport action is hidden when disabled");
    check(appHost && !appHost->uninstall(QStringLiteral("org.charonos.viewport3d"), &uninstallErr),
          "Official 3D Viewport plugin cannot be uninstalled");

    // New Project while 3D Viewport plugin is DISABLED -> NO 3D Animation option!
    QAction* newProjAction = nullptr;
    for (QAction* a : window.findChildren<QAction*>()) {
        if (a->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_N)) {
            newProjAction = a;
            break;
        }
    }
    check(newProjAction != nullptr, "File -> New Project action exists");
    bool npDisabledOk = false;
    if (newProjAction) {
        QTimer::singleShot(40, [&] {
            if (auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                int visibleCards = 0;
                bool hasVisible3d = false;
                QPushButton* anim2dBtn = nullptr;
                for (auto* b : d->findChildren<QPushButton*>(QStringLiteral("TypeCard"))) {
                    auto* lab = b->findChild<QLabel*>(QStringLiteral("TypeCardLabel"));
                    if (!b->isHidden()) {
                        ++visibleCards;
                        if (lab && lab->text().contains(QStringLiteral("3D"))) hasVisible3d = true;
                        if (lab && lab->text().contains(QStringLiteral("2D"))) anim2dBtn = b;
                    }
                }
                if (anim2dBtn) { anim2dBtn->click(); wait(20); }
                d->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/qa_new_project_disabled.png"));
                npDisabledOk = (visibleCards == 2 && !hasVisible3d);
                d->reject();
            }
        });
        newProjAction->trigger();
        check(npDisabledOk, "New Project hides 3D Animation when official 3D Viewport plugin is disabled");
    }

    // Enable Official 3D Viewport plugin -> 3D Animation appears right below 2D Animation!
    check(appHost && appHost->setEnabled(QStringLiteral("org.charonos.viewport3d"), true, &toggleErr),
          "Official 3D Viewport plugin enables");
    wait(40);
    check(window.isViewport3dPluginEnabled(), "MainWindow marks 3D Viewport plugin enabled");
    check(win3d && win3d->isVisible(), "Window -> 3D Viewport action appears when enabled");

    bool npEnabledOk = false;
    bool below2dOk = false;
    if (newProjAction) {
        QTimer::singleShot(40, [&] {
            if (auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                QPushButton* btn2d = nullptr;
                QPushButton* btn3d = nullptr;
                int visibleCards = 0;
                for (auto* b : d->findChildren<QPushButton*>(QStringLiteral("TypeCard"))) {
                    if (b->isHidden()) continue;
                    ++visibleCards;
                    auto* lab = b->findChild<QLabel*>(QStringLiteral("TypeCardLabel"));
                    if (lab && lab->text().contains(QStringLiteral("2D"))) btn2d = b;
                    if (lab && lab->text().contains(QStringLiteral("3D"))) btn3d = b;
                }
                if (btn2d && btn3d) {
                    below2dOk = (btn3d->geometry().top() > btn2d->geometry().bottom() - 2) &&
                                (std::abs(btn3d->geometry().left() - btn2d->geometry().left()) <= 2);
                    btn3d->click();
                    wait(20);
                    if (auto* pEdit = d->findChild<QLineEdit*>(QStringLiteral("Scene3DPath")))
                        pEdit->setText(objPath);
                    wait(20);
                    d->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/qa_new_project_3d_enabled.png"));
                    npEnabledOk = (visibleCards == 3);
                    d->accept();
                } else {
                    d->reject();
                }
            }
        });
        newProjAction->trigger();
        wait(60);
        check(npEnabledOk, "New Project shows 3D Animation when official 3D Viewport plugin is enabled");
        check(below2dOk, "3D Animation card appears directly below 2D Animation");
        check(window.isViewport3dActive(), "Creating a 3D Animation project activates the 3D Viewport");
        check(window.viewport3d() && window.viewport3d()->canvas()->mesh().triangleCount() == 12,
              "Selected 3D model (OBJ) loads into the 3D Viewport on project creation");
    }

    // Verify Maya-identical camera navigation on Viewport3DCanvas!
    if (auto* canvas3d = window.viewport3d() ? window.viewport3d()->canvas() : nullptr) {
        // Switch to Shaded+Wireframe (key 6) and grab screenshot for visual QA.
        QKeyEvent key6(QEvent::KeyPress, Qt::Key_6, Qt::NoModifier);
        QApplication::sendEvent(canvas3d, &key6);
        check(canvas3d->shadingMode() == Viewport3DCanvas::ShadingMode::ShadedWireframe,
              "Maya shortcut '6' enables Wireframe-on-Shaded");

        const float yaw0 = canvas3d->yawDegrees();
        const float pitch0 = canvas3d->pitchDegrees();
        {
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(200, 200), QPointF(200, 200),
                              Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
            QMouseEvent move(QEvent::MouseMove, QPointF(260, 230), QPointF(260, 230),
                             Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
            QMouseEvent rel(QEvent::MouseButtonRelease, QPointF(260, 230), QPointF(260, 230),
                            Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
            QApplication::sendEvent(canvas3d, &press);
            QApplication::sendEvent(canvas3d, &move);
            QApplication::sendEvent(canvas3d, &rel);
        }
        check(canvas3d->yawDegrees() < yaw0 && canvas3d->pitchDegrees() > pitch0,
              "Maya Alt+LMB drag tumbles/orbits camera");

        const QVector3D piv0 = canvas3d->pivot();
        {
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(200, 200), QPointF(200, 200),
                              Qt::MiddleButton, Qt::MiddleButton, Qt::AltModifier);
            QMouseEvent move(QEvent::MouseMove, QPointF(250, 170), QPointF(250, 170),
                             Qt::NoButton, Qt::MiddleButton, Qt::AltModifier);
            QMouseEvent rel(QEvent::MouseButtonRelease, QPointF(250, 170), QPointF(250, 170),
                            Qt::MiddleButton, Qt::NoButton, Qt::AltModifier);
            QApplication::sendEvent(canvas3d, &press);
            QApplication::sendEvent(canvas3d, &move);
            QApplication::sendEvent(canvas3d, &rel);
        }
        check((canvas3d->pivot() - piv0).length() > 0.05f, "Maya Alt+MMB drag tracks/pans camera");

        const float dist0 = canvas3d->distance();
        {
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(200, 200), QPointF(200, 200),
                              Qt::RightButton, Qt::RightButton, Qt::AltModifier);
            QMouseEvent move(QEvent::MouseMove, QPointF(280, 240), QPointF(280, 240),
                             Qt::NoButton, Qt::RightButton, Qt::AltModifier);
            QMouseEvent rel(QEvent::MouseButtonRelease, QPointF(280, 240), QPointF(280, 240),
                            Qt::RightButton, Qt::NoButton, Qt::AltModifier);
            QApplication::sendEvent(canvas3d, &press);
            QApplication::sendEvent(canvas3d, &move);
            QApplication::sendEvent(canvas3d, &rel);
        }
        check(canvas3d->distance() < dist0, "Maya Alt+RMB drag dollies/zooms camera");

        QKeyEvent keyA(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier);
        QApplication::sendEvent(canvas3d, &keyA);
        check(std::abs(canvas3d->yawDegrees() - 45.f) < 0.1f && std::abs(canvas3d->pitchDegrees() - 24.f) < 0.1f,
              "Maya 'A' resets camera angle and frames mesh");

        QKeyEvent keyF(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier);
        QApplication::sendEvent(canvas3d, &keyF);
        check((canvas3d->pivot() - canvas3d->mesh().center()).length() < 1e-3f,
              "Maya 'F' frames and centers pivot on mesh");

        window.viewport3d()->loadSamplePrimitive(2);  // Studio Torus looks awesome for visual QA!
        wait(60);
        window.viewport3d()->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/qa_viewport3d_maya.png"));
    }

    // =========================================================================
    // Item #14: 3D Textures (OBJ+MTL, FBX embedded, USDZ, manual) & SOURCES tree
    // =========================================================================
    {
        // Generate a crisp colorful checkerboard + diagonal stripe PNG texture for visual verification.
        QImage texImg(128, 128, QImage::Format_RGBA8888);
        for (int y = 0; y < 128; ++y) {
            for (int x = 0; x < 128; ++x) {
                const bool chk = ((x / 16) + (y / 16)) % 2 == 0;
                const QColor c = chk ? QColor(225, 118, 72) : QColor(58, 134, 196);
                texImg.setPixelColor(x, y, c);
            }
        }
        const QString texPath = meshDir.filePath(QStringLiteral("checker.png"));
        check(texImg.save(texPath), "save test PNG texture");

        // 1. Textured OBJ + MTL (with UVs & map_Kd)
        const QString mtlPath = meshDir.filePath(QStringLiteral("textured_cube.mtl"));
        {
            QFile f(mtlPath);
            check(f.open(QIODevice::WriteOnly), "write test MTL");
            f.write("newmtl CheckerMat\nKd 1.0 1.0 1.0\nmap_Kd checker.png\n");
            f.close();
        }
        const QString texObjPath = meshDir.filePath(QStringLiteral("textured_cube.obj"));
        {
            QFile f(texObjPath);
            check(f.open(QIODevice::WriteOnly), "write textured OBJ");
            f.write(
                "mtllib textured_cube.mtl\n"
                "usemtl CheckerMat\n"
                "v -1 0 1\nv 1 0 1\nv 1 2 1\nv -1 2 1\n"
                "v -1 0 -1\nv 1 0 -1\nv 1 2 -1\nv -1 2 -1\n"
                "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
                "f 1/1 2/2 3/3 4/4\n"
                "f 6/1 5/2 8/3 7/4\n"
                "f 2/1 6/2 7/3 3/4\n"
                "f 5/1 1/2 4/3 8/4\n"
                "f 4/1 3/2 7/3 8/4\n"
                "f 5/1 6/2 2/3 1/4\n");
            f.close();
        }
        {
            Mesh3D m; QString err;
            check(Mesh3D::loadFromFile(texObjPath, m, &err) && m.hasTexture() && m.textureCount() == 1 && m.uvs.size() == m.vertices.size(),
                  "Mesh3D loads textured OBJ + MTL (UVs + diffuse map_Kd)");
        }

        // 2. Textured USDZ with bundled checker.png + primvars:st + UsdUVTexture
        {
            const QString texUsdzPath = meshDir.filePath(QStringLiteral("textured_quad.usdz"));
            QFile tf(texPath);
            check(tf.open(QIODevice::ReadOnly), "read checker.png bytes");
            const QByteArray pngBytes = tf.readAll();
            tf.close();
            const QByteArray texUsda =
                "#usda 1.0\n"
                "def Mesh \"Quad\" {\n"
                "  int[] faceVertexCounts = [4]\n"
                "  int[] faceVertexIndices = [0, 1, 2, 3]\n"
                "  point3f[] points = [(-1, 0, 0), (1, 0, 0), (1, 2, 0), (-1, 2, 0)]\n"
                "  texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)]\n"
                "}\n"
                "def Shader \"DiffuseTex\" {\n"
                "  uniform token info:id = \"UsdUVTexture\"\n"
                "  asset inputs:file = @checker.png@\n"
                "}\n";
            QZipWriter z(texUsdzPath);
            z.addFile(QStringLiteral("scene.usda"), texUsda);
            z.addFile(QStringLiteral("checker.png"), pngBytes);
            z.close();
            Mesh3D m; QString err;
            check(Mesh3D::loadFromFile(texUsdzPath, m, &err) && m.hasTexture() && m.uvs.size() == m.vertices.size(),
                  "Mesh3D loads textured USDZ with bundled texture & primvars:st UVs");
        }

        // 3. Textured FBX Binary with embedded PNG Content in Video node
        {
            const QString texFbxPath = meshDir.filePath(QStringLiteral("textured_bin.fbx"));
            QFile tf(texPath);
            check(tf.open(QIODevice::ReadOnly), "read checker.png for FBX");
            const QByteArray pngBytes = tf.readAll();
            tf.close();

            auto appendU32 = [](QByteArray& b, quint32 v) {
                char buf[4]; qToLittleEndian(v, reinterpret_cast<uchar*>(buf)); b.append(buf, 4);
            };
            auto buildNode = [&](const QByteArray& name, const QByteArray& props, quint32 numProps,
                                 const QByteArray& children, quint32 baseOffset) {
                QByteArray node;
                const quint32 headerLen = 13u + quint32(name.size());
                const quint32 endOff = baseOffset + headerLen + quint32(props.size()) + quint32(children.size())
                                     + (children.isEmpty() ? 0u : 13u);
                appendU32(node, endOff);
                appendU32(node, numProps);
                appendU32(node, quint32(props.size()));
                node.append(char(name.size()));
                node.append(name);
                node.append(props);
                node.append(children);
                if (!children.isEmpty()) node.append(QByteArray(13, '\0'));
                return node;
            };
            const double vertsD[12] = { -1,0,0, 1,0,0, 1,2,0, -1,2,0 };
            QByteArray propV; propV.append('d'); appendU32(propV, 12); appendU32(propV, 0);
            appendU32(propV, sizeof(vertsD)); propV.append(reinterpret_cast<const char*>(vertsD), sizeof(vertsD));

            const qint32 idxI[4] = { 0, 1, 2, -4 };
            QByteArray propI; propI.append('i'); appendU32(propI, 4); appendU32(propI, 0);
            appendU32(propI, sizeof(idxI)); propI.append(reinterpret_cast<const char*>(idxI), sizeof(idxI));

            const double uvD[8] = { 0,0, 1,0, 1,1, 0,1 };
            QByteArray propU; propU.append('d'); appendU32(propU, 8); appendU32(propU, 0);
            appendU32(propU, sizeof(uvD)); propU.append(reinterpret_cast<const char*>(uvD), sizeof(uvD));

            QByteArray propRaw; propRaw.append('R'); appendU32(propRaw, quint32(pngBytes.size())); propRaw.append(pngBytes);

            QByteArray fbx;
            fbx.append("Kaydara FBX Binary  \0\x1a\x00", 23);
            appendU32(fbx, 7400);
            const quint32 gStart = quint32(fbx.size());
            const quint32 gChildStart = gStart + 13u + 8u;
            QByteArray vNode = buildNode("Vertices", propV, 1, {}, gChildStart);
            QByteArray iNode = buildNode("PolygonVertexIndex", propI, 1, {}, gChildStart + quint32(vNode.size()));
            const quint32 uvStart = gChildStart + quint32(vNode.size()) + quint32(iNode.size());
            QByteArray uInner = buildNode("UV", propU, 1, {}, uvStart + 13u + 14u);
            QByteArray uvNode = buildNode("LayerElementUV", {}, 0, uInner, uvStart);
            QByteArray gNode = buildNode("Geometry", {}, 0, vNode + iNode + uvNode, gStart);
            const quint32 vidStart = gStart + quint32(gNode.size());
            QByteArray contentNode = buildNode("Content", propRaw, 1, {}, vidStart + 13u + 5u);
            QByteArray vidNode = buildNode("Video", {}, 0, contentNode, vidStart);
            fbx.append(gNode);
            fbx.append(vidNode);
            fbx.append(QByteArray(13, '\0'));

            QFile f(texFbxPath);
            check(f.open(QIODevice::WriteOnly), "write textured FBX Binary");
            f.write(fbx);
            f.close();
            Mesh3D m; QString err;
            check(Mesh3D::loadFromFile(texFbxPath, m, &err) && m.hasTexture() && m.uvs.size() == m.vertices.size(),
                  "Mesh3D loads FBX Binary with LayerElementUV and embedded PNG texture");
        }

        // 4. Open textured_cube.obj through MainWindow::openPaths -> appears in Project View SOURCES + renders textured!
        window.openPaths({ texObjPath });
        wait(80);
        check(window.isViewport3dActive(), "Opening textured OBJ activates 3D Viewport");
        auto* canvas3d = window.viewport3d() ? window.viewport3d()->canvas() : nullptr;
        check(canvas3d && canvas3d->mesh().hasTexture(), "Textured OBJ mesh carries diffuse texture into 3D Viewport");

        // Switch to Smooth Shaded (key 5) so the texture is clearly visible without dark wireframe lines, then grab screenshot!
        if (canvas3d) {
            QKeyEvent key5(QEvent::KeyPress, Qt::Key_5, Qt::NoModifier);
            QApplication::sendEvent(canvas3d, &key5);
            wait(60);
            check(canvas3d->uploadedTextureCount() >= 1, "3D Viewport uploaded diffuse GL texture to GPU");
            window.viewport3d()->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/qa_viewport3d_textured.png"));

            // Verify Maya 'T' shortcut toggles textures off and back on.
            QKeyEvent keyT1(QEvent::KeyPress, Qt::Key_T, Qt::NoModifier);
            QApplication::sendEvent(canvas3d, &keyT1);
            check(!canvas3d->showTextures(), "Shortcut 'T' toggles 3D textures off");
            QKeyEvent keyT2(QEvent::KeyPress, Qt::Key_T, Qt::NoModifier);
            QApplication::sendEvent(canvas3d, &keyT2);
            check(canvas3d->showTextures(), "Shortcut 'T' toggles 3D textures back on");
        }

        // 5. Verify Project View -> SOURCES lists both 3D files (cube.obj and textured_cube.obj) and clicking switches!
        QTreeWidget* projTree = nullptr;
        for (QTreeWidget* t : window.findChildren<QTreeWidget*>()) {
            if (t->topLevelItemCount() > 0 && t->topLevelItem(0)->text(0) == QStringLiteral("SOURCES")) {
                projTree = t;
                break;
            }
        }
        check(projTree != nullptr, "Project View tree with SOURCES root found");
        QTreeWidgetItem* cubeItem = nullptr;
        QTreeWidgetItem* texCubeItem = nullptr;
        if (projTree && projTree->topLevelItemCount() > 0) {
            QTreeWidgetItem* srcRoot = projTree->topLevelItem(0);
            for (int i = 0; i < srcRoot->childCount(); ++i) {
                QTreeWidgetItem* child = srcRoot->child(i);
                if (child->text(0) == QStringLiteral("cube.obj")) cubeItem = child;
                if (child->text(0) == QStringLiteral("textured_cube.obj")) texCubeItem = child;
            }
        }
        check(cubeItem != nullptr, "Project View SOURCES displays cube.obj");
        check(texCubeItem != nullptr, "Project View SOURCES displays textured_cube.obj");

        // Click cube.obj in SOURCES -> 3D Viewport switches to cube.obj; re-find textured_cube.obj (tree rebuilt) -> switches back!
        if (projTree && cubeItem && texCubeItem && canvas3d) {
            emit projTree->itemClicked(cubeItem, 0);
            wait(40);
            check(canvas3d->mesh().name == QStringLiteral("cube.obj"), "Clicking cube.obj in SOURCES switches 3D Viewport");
            QTreeWidgetItem* refreshedTexItem = nullptr;
            if (projTree->topLevelItemCount() > 0) {
                QTreeWidgetItem* srcRoot = projTree->topLevelItem(0);
                for (int i = 0; i < srcRoot->childCount(); ++i) {
                    if (srcRoot->child(i)->text(0) == QStringLiteral("textured_cube.obj"))
                        refreshedTexItem = srcRoot->child(i);
                }
            }
            check(refreshedTexItem != nullptr, "textured_cube.obj remains in SOURCES after switching");
            if (refreshedTexItem) {
                emit projTree->itemClicked(refreshedTexItem, 0);
                wait(60);
            }
            check(canvas3d->mesh().name == QStringLiteral("textured_cube.obj") && canvas3d->mesh().hasTexture(),
                  "Clicking textured_cube.obj in SOURCES switches back to textured 3D model");
            window.grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/qa_sources_3d_window.png"));
        }

        // =====================================================================
        // Item #14 Addendum: 2D Annotation overlay on 3D Viewport + 3D Animation
        // =====================================================================
        if (canvas3d) {
            // 1. Draw a 2D Pencil stroke on top of 3D (plain LMB drag, NO Alt) -> camera stays still!
            canvas3d->setTool(Tool::Pencil);
            canvas3d->setBrush(QColor(0xff, 0xd1, 0x3b), 5.0, 1.0);
            const float yawBefore = canvas3d->yawDegrees();
            const float pitchBefore = canvas3d->pitchDegrees();
            {
                QMouseEvent p1(QEvent::MouseButtonPress, QPointF(180, 180), QPointF(180, 180), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent m1(QEvent::MouseMove, QPointF(300, 150), QPointF(300, 150), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent m2(QEvent::MouseMove, QPointF(420, 210), QPointF(420, 210), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent r1(QEvent::MouseButtonRelease, QPointF(420, 210), QPointF(420, 210), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(canvas3d, &p1);
                QApplication::sendEvent(canvas3d, &m1);
                QApplication::sendEvent(canvas3d, &m2);
                QApplication::sendEvent(canvas3d, &r1);
            }
            wait(30);
            check(canvas3d->annotations().size() == 1 && canvas3d->annotations().first().type == QLatin1String("stroke"),
                  "Plain LMB drag draws 2D Pencil stroke on top of 3D Viewport");
            check(std::abs(canvas3d->yawDegrees() - yawBefore) < 1e-4f && std::abs(canvas3d->pitchDegrees() - pitchBefore) < 1e-4f,
                  "Drawing 2D annotation on 3D does not move Maya camera");

            // 2. Draw a 2D Arrow annotation on top of 3D
            canvas3d->setTool(Tool::Arrow);
            canvas3d->setBrush(QColor(0xe5, 0x48, 0x3e), 4.0, 1.0);
            {
                QMouseEvent p1(QEvent::MouseButtonPress, QPointF(220, 110), QPointF(220, 110), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent m1(QEvent::MouseMove, QPointF(380, 220), QPointF(380, 220), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent r1(QEvent::MouseButtonRelease, QPointF(380, 220), QPointF(380, 220), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(canvas3d, &p1);
                QApplication::sendEvent(canvas3d, &m1);
                QApplication::sendEvent(canvas3d, &r1);
            }
            wait(30);
            check(canvas3d->annotations().size() == 2 && canvas3d->annotations().last().type == QLatin1String("arrow"),
                  "Plain LMB drag draws 2D Arrow annotation on top of 3D Viewport");

            // 3. Alt+LMB drag while Pencil tool is active -> tumbles Maya camera WITHOUT drawing a stroke!
            canvas3d->setTool(Tool::Pencil);
            {
                QMouseEvent p1(QEvent::MouseButtonPress, QPointF(300, 300), QPointF(300, 300), Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
                QMouseEvent m1(QEvent::MouseMove, QPointF(350, 320), QPointF(350, 320), Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
                QMouseEvent r1(QEvent::MouseButtonRelease, QPointF(350, 320), QPointF(350, 320), Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
                QApplication::sendEvent(canvas3d, &p1);
                QApplication::sendEvent(canvas3d, &m1);
                QApplication::sendEvent(canvas3d, &r1);
            }
            wait(30);
            check(canvas3d->yawDegrees() < yawBefore && canvas3d->annotations().size() == 2,
                  "Alt+LMB tumbles Maya camera without conflicting with active 2D drawing tool");

            // 4. Add a 2D Text annotation on top of 3D
            canvas3d->setTool(Tool::Text);
            canvas3d->setBrush(QColor(0xff, 0xff, 0xff), 4.0, 1.0);
            {
                QMouseEvent p1(QEvent::MouseButtonPress, QPointF(160, 80), QPointF(160, 80), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(canvas3d, &p1);
            }
            wait(20);
            check(canvas3d->isEditingText(), "Text tool opens inline editor on 3D Viewport");
            if (auto* te = canvas3d->findChild<QPlainTextEdit*>(QStringLiteral("Viewport3DTextEdit"))) {
                te->setPlainText(QStringLiteral("3D Review Note"));
                QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QApplication::sendEvent(te, &enter);
            }
            wait(40);
            check(canvas3d->annotations().size() == 3 && canvas3d->annotations().last().type == QLatin1String("text"),
                  "Committing inline text creates 2D text annotation on top of 3D Viewport");

            // Capture visual QA screenshot of textured 3D cube + 2D stroke/arrow/text overlay!
            window.viewport3d()->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/qa_viewport3d_annotated.png"));
        }

        // 5. Verify 3D vertex-cache frame animation: USD points.timeSamples & Alembic multi-sample P
        {
            const QString animUsdaPath = meshDir.filePath(QStringLiteral("anim_quad.usda"));
            QFile f(animUsdaPath);
            check(f.open(QIODevice::WriteOnly), "write animated USDA");
            f.write(
                "#usda 1.0\n"
                "def Mesh \"AnimQuad\" {\n"
                "  int[] faceVertexCounts = [4]\n"
                "  int[] faceVertexIndices = [0, 1, 2, 3]\n"
                "  point3f[] points.timeSamples = {\n"
                "    0: [(-1, 0, 0), (1, 0, 0), (1, 1, 0), (-1, 1, 0)],\n"
                "    1: [(-1, 1, 0), (1, 1, 0), (1, 2, 0), (-1, 2, 0)],\n"
                "    2: [(-1, 2, 0), (1, 2, 0), (1, 3, 0), (-1, 3, 0)]\n"
                "  }\n"
                "}\n");
            f.close();
            Mesh3D m; QString err;
            check(Mesh3D::loadFromFile(animUsdaPath, m, &err) && m.isAnimated() && m.animationFrameCount() == 3,
                  "Mesh3D loads USD points.timeSamples 3-frame vertex animation");
            check(m.setAnimationFrame(2) && std::abs(m.vertices[0].y() - 2.0f) < 1e-4f,
                  "USD setAnimationFrame(2) updates vertex positions accurately");
        }
        {
            const QString animAbcPath = meshDir.filePath(QStringLiteral("anim_quad.abc"));
            auto appendU64 = [](QByteArray& b, quint64 v) {
                char buf[8]; qToLittleEndian(v, reinterpret_cast<uchar*>(buf)); b.append(buf, 8);
            };
            QByteArray abc;
            abc.append("Ogawa", 5);
            abc.append('\0'); abc.append('\0'); abc.append('\x01');
            appendU64(abc, 0);
            auto addData = [&](const QByteArray& payload) -> quint64 {
                const quint64 off = quint64(abc.size());
                appendU64(abc, quint64(payload.size()));
                abc.append(payload);
                return off | (quint64(1) << 63);
            };
            auto addGroup = [&](const QVector<quint64>& kids) -> quint64 {
                const quint64 off = quint64(abc.size());
                appendU64(abc, quint64(kids.size()));
                for (quint64 k : kids) appendU64(abc, k);
                return off;
            };
            auto makeP = [&](float yOff) {
                QByteArray b(16, '\x11');
                const float pts[12] = { -1,yOff,0, 1,yOff,0, 1,yOff+1,0, -1,yOff+1,0 };
                b.append(reinterpret_cast<const char*>(pts), sizeof(pts));
                return b;
            };
            QByteArray idxBytes(16, '\x22');
            const qint32 fidx[4] = { 0, 1, 2, 3 };
            idxBytes.append(reinterpret_cast<const char*>(fidx), sizeof(fidx));
            QByteArray cntBytes(16, '\x33');
            const qint32 fcnt[1] = { 4 };
            cntBytes.append(reinterpret_cast<const char*>(fcnt), sizeof(fcnt));
            QByteArray hdrBytes("P|.faceIndices|.faceCounts");

            const quint64 pGrp = addGroup({ addData(makeP(0.f)), addData(makeP(1.5f)), addData(makeP(3.0f)) });
            const quint64 iGrp = addGroup({ addData(idxBytes) });
            const quint64 cGrp = addGroup({ addData(cntBytes) });
            const quint64 rootGrp = addGroup({ pGrp, iGrp, cGrp, addData(hdrBytes) });
            char rootBuf[8]; qToLittleEndian(rootGrp, reinterpret_cast<uchar*>(rootBuf));
            abc.replace(8, 8, rootBuf, 8);

            QFile f(animAbcPath);
            check(f.open(QIODevice::WriteOnly), "write animated Alembic Ogawa");
            f.write(abc);
            f.close();
            Mesh3D m; QString err;
            check(Mesh3D::loadFromFile(animAbcPath, m, &err) && m.isAnimated() && m.animationFrameCount() == 3,
                  "Mesh3D loads Alembic Ogawa 3-frame P vertex cache animation");
            check(m.setAnimationFrame(2) && std::abs(m.vertices[0].y() - 3.0f) < 1e-4f,
                  "Alembic setAnimationFrame(2) updates vertex positions accurately");
        }
    }

    // Disable Official 3D Viewport plugin -> exits 3D view and hides menu action cleanly.
    check(appHost && appHost->setEnabled(QStringLiteral("org.charonos.viewport3d"), false, &toggleErr),
          "Official 3D Viewport plugin disables");
    wait(30);
    check(!window.isViewport3dActive(), "Disabling 3D Viewport plugin returns to 2D Viewport");
    check(win3d && !win3d->isVisible(), "Window -> 3D Viewport action hides again when disabled");

    // -------------------------------------------------------------------------
    // Item #16: Maya Playblast Receive Toggle (default OFF) & TCP 127.0.0.1:47285 Bridge
    // -------------------------------------------------------------------------
    {
        auto* mayaBtn = window.findChild<QToolButton*>(QStringLiteral("MayaReceiveButton"));
        auto* mayaAct = window.findChild<QAction*>(QStringLiteral("Tools/MayaReceive"));
        check(mayaBtn != nullptr, "BottomBar has MayaReceiveButton toggle");
        check(mayaAct != nullptr, "Tools menu has MayaReceive action");
        check(mayaBtn && mayaBtn->isCheckable() && !mayaBtn->isChecked(),
              "MayaReceiveButton is checkable and OFF by default");
        check(mayaAct && mayaAct->isCheckable() && !mayaAct->isChecked(),
              "Tools/MayaReceive action is checkable and OFF by default");
        check(!window.isMayaReceiveEnabled(), "MayaPlayblastBridge is OFF by default");

        // Helper: send raw bytes to 127.0.0.1:47285 and read single-line JSON ACK while pumping Qt events.
        auto sendToBridge = [&](const QByteArray& payload, bool* connectedOut, QJsonObject* ackOut) {
            QTcpSocket client;
            client.connectToHost(QHostAddress::LocalHost, MayaPlayblastBridge::kDefaultPort);
            QElapsedTimer t;
            t.start();
            while (client.state() == QAbstractSocket::ConnectingState && t.elapsed() < 1500) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            }
            const bool connected = (client.state() == QAbstractSocket::ConnectedState);
            if (connectedOut) *connectedOut = connected;
            if (!connected) return false;
            client.write(payload);
            client.flush();
            QByteArray resp;
            t.restart();
            while (t.elapsed() < 3000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                resp.append(client.readAll());
                if (resp.contains('\n')) break;
                if (client.state() == QAbstractSocket::UnconnectedState && !resp.isEmpty()) break;
            }
            client.abort();
            const int nl = resp.indexOf('\n');
            if (nl < 0) return false;
            const QJsonDocument doc = QJsonDocument::fromJson(resp.left(nl));
            if (!doc.isObject()) return false;
            if (ackOut) *ackOut = doc.object();
            return true;
        };

        // 1. Default OFF -> TCP connection refused.
        bool connOff = true;
        sendToBridge("{}\n", &connOff, nullptr);
        check(!connOff, "TCP 127.0.0.1:47285 refuses connections when Maya Receive is OFF");

        // 2. Toggle ON via BottomBar button -> listening on 127.0.0.1:47285.
        if (mayaBtn) mayaBtn->click();
        wait(40);
        check(window.isMayaReceiveEnabled(), "Clicking MayaReceiveButton enables MayaPlayblastBridge");
        check(mayaBtn && mayaBtn->isChecked() && mayaBtn->text().contains(QLatin1String("ON")),
              "MayaReceiveButton shows checked ON state");
        check(mayaAct && mayaAct->isChecked(), "Tools/MayaReceive action syncs to ON");

        // Capture visual QA screenshot of MainWindow showing the native Maya Receive toggle in BottomBar.
        {
            const QString qaMayaPath = QDir(QCoreApplication::applicationDirPath())
                .filePath(QStringLiteral("../qa_maya_receive_toggle.png"));
            window.grab().save(qaMayaPath);
        }

        // 3. Protocol v1 validation checks.
        bool connected = false;
        QJsonObject ack;

        check(sendToBridge("not-valid-json\n", &connected, &ack) && connected
              && ack.value("type").toString() == "ack" && !ack.value("ok").toBool(),
              "Bridge rejects invalid JSON with ack ok:false");

        check(sendToBridge("{\"type\":\"ping\",\"version\":1,\"path\":\"C:/a.mp4\"}\n", &connected, &ack)
              && !ack.value("ok").toBool(),
              "Bridge rejects unsupported message type");

        check(sendToBridge("{\"type\":\"playblast\",\"version\":2,\"path\":\"C:/a.mp4\"}\n", &connected, &ack)
              && !ack.value("ok").toBool(),
              "Bridge rejects unsupported protocol version");

        check(sendToBridge("{\"type\":\"playblast\",\"version\":1,\"path\":\"C:/no_such_playblast_999.mp4\"}\n", &connected, &ack)
              && !ack.value("ok").toBool(),
              "Bridge rejects non-existent file path");

        // Create temporary disallowed (.txt) and allowed real 1x1 GIF (.gif) files.
        QTemporaryDir pbDir;
        const QString badFile = pbDir.filePath(QStringLiteral("not_a_video.txt"));
        { QFile f(badFile); if (f.open(QIODevice::WriteOnly)) f.write("hello"); }
        QJsonObject badReq{
            {"type", "playblast"}, {"version", 1}, {"path", badFile},
            {"name", "not_a_video"}, {"source", "MultiPlayBlast_v2_1"}
        };
        check(sendToBridge(QJsonDocument(badReq).toJson(QJsonDocument::Compact) + "\n", &connected, &ack)
              && !ack.value("ok").toBool(),
              "Bridge rejects non-video extension (.txt)");

        // Oversized (>64 KB) payload must be rejected cleanly.
        QByteArray huge(MayaPlayblastBridge::kMaxPayloadBytes + 512, 'a');
        huge.append('\n');
        check(sendToBridge(huge, &connected, &ack) && connected && !ack.value("ok").toBool(),
              "Bridge rejects >64KB oversized payload with ack ok:false");

        // Valid playblast request with a real valid 1x1 GIF -> ack ok:true + playblastReceived + FFmpeg openPaths!
        static const unsigned char kValidGif1x1[] = {
            0x47,0x49,0x46,0x38,0x39,0x61, 0x01,0x00,0x01,0x00,0x80,0x00,0x00,
            0x00,0x00,0x00, 0xFF,0xFF,0xFF,
            0x21,0xF9,0x04,0x01,0x00,0x00,0x00,0x00,
            0x2C,0x00,0x00,0x00,0x00,0x01,0x00,0x01,0x00,0x00,
            0x02,0x02,0x44,0x01,0x00, 0x3B
        };
        const QString mp4File = pbDir.filePath(QStringLiteral("shot01_v003.gif"));
        {
            QFile f(mp4File);
            check(f.open(QIODevice::WriteOnly), "write valid test playblast gif");
            f.write(reinterpret_cast<const char*>(kValidGif1x1), sizeof(kValidGif1x1));
        }

        QString gotPath, gotName, gotSource;
        QMetaObject::Connection sigConn = QObject::connect(
            window.mayaBridge(), &MayaPlayblastBridge::playblastReceived,
            [&](const QString& p, const QString& n, const QString& s) {
                gotPath = p; gotName = n; gotSource = s;
            });

        QJsonObject okReq{
            {"type", "playblast"}, {"version", 1}, {"path", mp4File},
            {"name", "shot01_v003"}, {"source", "MultiPlayBlast_v2_1"}
        };
        check(sendToBridge(QJsonDocument(okReq).toJson(QJsonDocument::Compact) + "\n", &connected, &ack)
              && connected && ack.value("type").toString() == "ack" && ack.value("ok").toBool(),
              "Bridge accepts valid playblast request and returns ack ok:true");
        wait(40);
        QObject::disconnect(sigConn);
        check(gotPath == QDir::cleanPath(QFileInfo(mp4File).absoluteFilePath())
              && gotName == QStringLiteral("shot01_v003")
              && gotSource == QStringLiteral("MultiPlayBlast_v2_1"),
              "Bridge emits playblastReceived with normalized path, name, and source");

        // 4. Toggle OFF via Tools menu action -> server closes immediately and refuses connections.
        if (mayaAct) mayaAct->trigger();
        wait(40);
        check(!window.isMayaReceiveEnabled(), "Triggering Tools/MayaReceive OFF stops bridge immediately");
        check(mayaBtn && !mayaBtn->isChecked() && mayaBtn->text().contains(QLatin1String("OFF")),
              "MayaReceiveButton syncs back to OFF");
        bool connAfterOff = true;
        sendToBridge("{}\n", &connAfterOff, nullptr);
        check(!connAfterOff, "TCP 127.0.0.1:47285 refuses connections again after toggle OFF");

        // 5. Verify i18n keys for Maya Receive in ja and zh.
        Lang::set(Lang::Japanese);
        check(L("Maya: OFF", "Maya 수신: OFF") == QStringLiteral("Maya受信: OFF"), "ja i18n Maya: OFF");
        check(L("Maya: ON", "Maya 수신: ON") == QStringLiteral("Maya受信: ON"), "ja i18n Maya: ON");
        Lang::set(Lang::Chinese);
        check(L("Maya: OFF", "Maya 수신: OFF") == QStringLiteral("Maya 接收: OFF"), "zh i18n Maya: OFF");
        check(L("Maya: ON", "Maya 수신: ON") == QStringLiteral("Maya 接收: ON"), "zh i18n Maya: ON");
        Lang::set(Lang::English);
    }

    if (failures == 0) {
        std::printf("plugin_manager_ui_test: PASS\n");
        return 0;
    }
    std::printf("plugin_manager_ui_test: %d failure(s)\n", failures);
    return 1;
}
