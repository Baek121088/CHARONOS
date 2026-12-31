#include "MainWindow.h"
#include "Lang.h"

#include "app/SecurityHelpers.h"
#include "Icons.h"
#include "Metrics.h"
#include "Palette.h"
#include "export/Exporter.h"
#include "media/ImageSequenceSource.h"
#include "model/AnnotationPainter.h"
#include "model/Mesh3D.h"
#include "ui/Viewport3D.h"
#include "ui/ABDelegate.h"
#include "ui/ExportDialog.h"
#ifndef CHARONOS_LITE
#include "ui/VideoDownloaderDialog.h"
#endif
#include "ui/FrameExportDialog.h"
#include "ui/ConsoleDock.h"
#include "ui/HotkeyManager.h"
#include "media/CanvasSource.h"
#include "media/VideoDecoder.h"
#ifndef CHARONOS_LITE
#include "ai/McpServer.h"
#include "app/Open3DRelay.h"
#include "plugins/PluginHost.h"
#include "plugins/NullPluginRuntime.h"
#include "plugins/PluginManagerDock.h"
#endif
#include "app/Edition.h"
#include "app/UpdateChecker.h"
#include "bridge/MayaPlayblastBridge.h"
#include <QScopedValueRollback>

#include "platform/Platform.h"
#include "ui/CompareBar.h"
#include "ui/MotionGraph.h"
#include "ui/PlaybackResolution.h"
#include "ui/TimelineEditor.h"
#include <QDirIterator>
#include <QDialogButtonBox>
#include <QDebug>
#include "ui/StrokePanel.h"
#include "ui/PenSettingsPanel.h"
#include "track/Tracker.h"
#include "ui/Timeline.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QCollator>
#include <QRegularExpression>
#include <QCloseEvent>
#include <QColorDialog>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QDockWidget>
#include <QCheckBox>
#include <QSignalBlocker>
#include <QComboBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QKeyEvent>
#include <QPlainTextEdit>
#include <QPalette>
#include <QMimeData>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QBuffer>
#include <QImageReader>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImageWriter>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QProcess>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCoreApplication>
#include <QProgressDialog>
#include <QPushButton>
#include <QSet>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QSlider>
#include <QShortcut>
#include <QAbstractSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <cstdio>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QSpinBox>
#include <QUuid>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QButtonGroup>
#include <QRadioButton>
#include <QResizeEvent>
#include <QFrame>

#include <atomic>

namespace {

// tools/maya next to the executable (or one level up in a build tree): the Maya plug-in lives there.
QString mayaToolsDir()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString rel = QStringLiteral("tools/maya/charonos_maya_plugin.py");
    for (const QString& c : { appDir + QLatin1Char('/') + rel, QDir(appDir + QStringLiteral("/..")).absoluteFilePath(rel),
                              QDir::current().absoluteFilePath(rel) })
        if (QFileInfo::exists(c)) return QDir::cleanPath(QFileInfo(c).absolutePath());
    return QDir::cleanPath(appDir + QStringLiteral("/tools/maya"));
}

// Run once in Maya's Script Editor: loads the CHARONOS plug-in (menu + shelf button) and marks it auto-load.
QString mayaSetupSnippet()
{
    const QString plugin = QDir::toNativeSeparators(mayaToolsDir() + QStringLiteral("/charonos_maya_plugin.py"));
    return QStringLiteral(
               "import maya.cmds as cmds\n"
               "p = r\"%1\"\n"
               "cmds.loadPlugin(p)\n"
               "cmds.pluginInfo(p, edit=True, autoload=True)\n")
        .arg(plugin);
}

QString formatBytes(qint64 bytes)
{
    const double gb = bytes / double(qint64(1) << 30);
    if (gb >= 1.0) return QStringLiteral("%1 GB").arg(gb, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / double(1 << 20), 0, 'f', 0);
}

QString timecode(int64_t frame, double fps)
{
    const int f = std::max(1, int(std::round(fps)));
    const int64_t secs = frame / f;
    return QStringLiteral("%1:%2:%3:%4")
        .arg(secs / 3600, 2, 10, QChar('0'))
        .arg((secs / 60) % 60, 2, 10, QChar('0'))
        .arg(secs % 60, 2, 10, QChar('0'))
        .arg(int(frame % f), 2, 10, QChar('0'));
}

QIcon swatchIcon(const QColor& c)
{
    QPixmap pm(QSize(20, 20) * 2);
    pm.setDevicePixelRatio(2);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(255, 255, 255, 60), 1));
    p.setBrush(c);
    p.drawRoundedRect(QRectF(2.5, 2.5, 15, 15), 4, 4);
    return QIcon(pm);
}

// Built on use (not at static-init time) so they follow the UI language.
QString mediaFilter(bool include3d = false)
{
    const QString videoImgs = QStringLiteral(
        "*.mp4 *.mov *.m4v *.mkv *.avi *.webm *.mxf *.wmv *.mpg *.mpeg *.gif "
        "*.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp *.tga");
    const QString models3d = QStringLiteral("*.fbx *.obj *.usd *.usda *.usdc *.usdz *.abc *.stl");
    if (include3d) {
        return L("Media & 3D Models", "미디어 및 3D 모델") +
               QStringLiteral(" (") + videoImgs + QLatin1Char(' ') + models3d + QStringLiteral(");;") +
               L("3D Models", "3D 모델") + QStringLiteral(" (") + models3d + QStringLiteral(");;") +
               L("All Files", "모든 파일") + QStringLiteral(" (*.*)");
    }
    return L("Media", "미디어") + QStringLiteral(" (") + videoImgs + QStringLiteral(");;") +
           L("All Files", "모든 파일") + QStringLiteral(" (*.*)");
}

QString projectFilter()
{
    return L("CHARONOS Project (*.frvm);;Older Project (*.mirup *.json);;All Files (*.*)",
             "CHARONOS 프로젝트 (*.frvm);;이전 버전 프로젝트 (*.mirup *.json);;모든 파일 (*.*)");
}

QList<QPair<QString, QColor>> noteColors()
{
    return {
        { L("Red", "빨강"), QColor(0xe5, 0x48, 0x3e) },  { L("Orange", "주황"), QColor(0xf0, 0x8c, 0x2e) },
        { L("Yellow", "노랑"), QColor(0xf2, 0xc9, 0x4c) },  { L("Green", "초록"), QColor(0x4c, 0xbb, 0x6c) },
        { L("Blue", "파랑"), QColor(0x3d, 0x8b, 0xfd) },  { L("Purple", "보라"), QColor(0x9b, 0x6b, 0xf2) },
        { L("White", "흰색"), QColor(0xf5, 0xf4, 0xef) },  { L("Black", "검정"), QColor(0x1a, 0x1a, 0x19) },
    };
}

} // namespace

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
{
    QSettings settings;
    setObjectName("MainWindow");
    m_alwaysOnTop = !Platform::isAndroid() && settings.value("window/alwaysOnTop", false).toBool();
    setWindowFlag(Qt::WindowStaysOnTopHint, m_alwaysOnTop);
    m_realtime = settings.value("realtimePlayback", false).toBool();
    {
        // A preset (light / balanced / high, chosen in setup) unless a size was set by hand; always
        // inside physical RAM even if the setting came from a bigger machine. 1.x used half the RAM.
        const qint64 ram = totalPhysicalMemory();
        const qint64 wanted = settings.contains("cacheBudgetBytes") ? settings.value("cacheBudgetBytes").toLongLong()
                                                                     : Platform::cacheBudgetForPreset(settings.value("cache/preset", 1).toInt());
        m_media.setCacheBudget(std::clamp<qint64>(wanted, qint64(256) << 20, std::max<qint64>(qint64(512) << 20, ram - (qint64(2) << 30))));
        m_adaptiveMemory = settings.value("memory/adaptive", true).toBool();
        m_trimInBackground = settings.value("memory/trimWhenMinimized", true).toBool();
    }
    VideoDecoder::setHardwareDecodingEnabled(settings.value("decode/hardware", true).toBool());

    m_endlessScrubbing = settings.value("endlessScrubbing", true).toBool();
    m_view = new Viewport;
    m_timeline = new Timeline;
    m_clipBar = new ClipBar;
    m_view->setEndlessScrubbing(m_endlessScrubbing);
    m_timeline->setEndlessScrubbing(m_endlessScrubbing);
    m_grid = std::make_unique<GridOverlay>();
    m_grid->load();
    m_view->setAnalysisGrid(m_grid.get());

    auto* viewerColumn = new QWidget;
    m_viewerColumn = viewerColumn;
    auto* vc = new QVBoxLayout(viewerColumn);
    vc->setContentsMargins(0, 0, 0, 0);
    vc->setSpacing(0);
    m_compareBar = new CompareBar;
    m_compareBar->hide();
    vc->addWidget(m_clipBar);
    vc->addWidget(m_compareBar);
    m_viewerStack = new QStackedWidget;
    m_viewerStack->setObjectName(QStringLiteral("ViewerStack"));
    m_viewerStack->addWidget(m_view);
    m_viewport3d = new Viewport3DPanel;
    m_viewerStack->addWidget(m_viewport3d);
    // A QStackedWidget is as wide as its widest page, shown or not: the 3D viewport page
    // (wide toolbars) kept the window from narrowing for a portrait clip. Only the shown page counts.
    auto fitStackToPage = [this](int current) {
        for (int i = 0; i < m_viewerStack->count(); ++i) {
            QWidget* page = m_viewerStack->widget(i);
            QSizePolicy p = page->sizePolicy();
            p.setHorizontalPolicy(i == current ? QSizePolicy::Preferred : QSizePolicy::Ignored);
            p.setVerticalPolicy(i == current ? QSizePolicy::Preferred : QSizePolicy::Ignored);
            page->setSizePolicy(p);
        }
    };
    fitStackToPage(m_viewerStack->currentIndex());
    connect(m_viewerStack, &QStackedWidget::currentChanged, this, fitStackToPage);
    m_viewerStack->setCurrentWidget(m_view);
    connect(m_viewport3d, &Viewport3DPanel::switchTo2DRequested, this, [this] { setViewport3dActive(false); });
    connect(m_viewport3d, &Viewport3DPanel::modelLoaded, this, [this](const QString& modelPath) {
        const QString id = registerModel3DSource(modelPath);
        if (!id.isEmpty()) {
            m_activeModel3dId = id;
            refreshProjectTree();
        }
    });
    vc->addWidget(m_viewerStack, 1);
    vc->addWidget(m_timeline);

    m_toast = new QLabel(m_view);
    m_toast->setStyleSheet(QStringLiteral("background: rgba(38,38,36,235); color: %1; border: 1px solid %2; border-radius: 8px; padding: 7px 12px;")
                               .arg(Pal::text.name(), Pal::border.name()));
    m_toast->hide();
    m_toastTimer.setSingleShot(true);
    connect(&m_toastTimer, &QTimer::timeout, m_toast, &QLabel::hide);

    auto* left = new QSplitter(Qt::Vertical);
    m_leftSplit = left;
    left->setObjectName("LeftPanels");
    left->setChildrenCollapsible(false);
    left->setMinimumWidth(240);
    left->addWidget(buildProjectPanel());
    left->addWidget(buildTimelinePanel());
    for (QWidget* panel : {m_projectPanel, m_timelinePanel}) {
        QList<QWidget*> targets = panel->findChildren<QWidget*>();
        targets.append(panel);
        for (QWidget* target : targets) {
            target->setAcceptDrops(true);
            target->installEventFilter(this);
        }
    }
    left->setStretchFactor(0, 1);
    left->setStretchFactor(1, 1);

    auto* main = new QSplitter(Qt::Horizontal);
    m_mainSplit = main;
    main->setObjectName("MainSplit");
    main->setChildrenCollapsible(false);
    main->addWidget(left);
    auto* strip = buildToolStrip();
    auto* right = new QWidget;
    m_rightPane = right;
    auto* rh = new QHBoxLayout(right);
    rh->setContentsMargins(0, 0, 0, 0);
    rh->setSpacing(0);
    rh->addWidget(strip);
    rh->addWidget(viewerColumn, 1);
    main->addWidget(right);
    main->setStretchFactor(0, 0);
    main->setStretchFactor(1, 1);
    main->setSizes({ 260, 1300 });
    connect(main, &QSplitter::splitterMoved, this, [left] { left->setVisible(left->width() > 0); });

    auto* root = new QWidget;
    auto* rootLayout = new QVBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);
    rootLayout->addWidget(main, 1);
    m_bottomBar = buildBottomBar();
    rootLayout->addWidget(m_bottomBar);
    setCentralWidget(root);
    setDockNestingEnabled(true);

    m_console = new ConsoleDock(this);
    m_console->setObjectName("ConsoleDock");
    addDockWidget(Qt::BottomDockWidgetArea, m_console);
    m_console->hide();
    connect(m_console, &ConsoleDock::commandEntered, this, &MainWindow::runConsoleCommand);
    // Lite leaves out the multi-track timeline editor and the motion graph; the Easy 2D Animation
    // frame strip and the Layers panel belong to every edition.
    buildAnimPanel();
    buildLayerPanel();
    buildNotesPanel();
    buildFxPanel();
#ifndef CHARONOS_LITE
    buildTimelineEditor();
    buildMotionGraph();
#endif
    buildMenus();

#ifndef CHARONOS_LITE
    // Plugin foundation: lazy discovery/load after the UI exists. A broken plugin
    // is contained and logged; it never blocks startup.
#endif

    connect(&m_media, &MediaLibrary::frameReady, this, &MainWindow::onFrameReady);
    connect(&m_media, &MediaLibrary::decodeFailed, this, [this](const QString&, qint64 index, const QString& msg) {
        showToast(L("Frame %1 failed to decode: %2", "프레임 %1 디코딩 실패: %2").arg(index).arg(msg), 4000);
    });
    connect(m_timeline, &Timeline::scrubbed, this, [this](qint64 f) {
        if (m_playing) stopPlayback();
        goToFrame(f);
        scrubSound();
    });
    connect(m_timeline, &Timeline::rateClicked, this, [this] {
        bool ok = false;
        const double fps = QInputDialog::getDouble(this, L("Playback FPS", "재생 FPS"), L("Frames per second", "초당 프레임"), viewFps(), 1, 240, 3, &ok);
        if (ok) setViewFps(fps);
    });
    connect(m_clipBar, &ClipBar::scrubbed, this, [this](qint64 local) {
        const Loc loc = locate(m_current);
        if (!loc) return;
        if (m_playing) stopPlayback();
        goToFrame(loc.segment->start + local);
    });
    connect(m_view, &Viewport::annotationCreated, this, [this](Annotation a) { onAnnotationCreated(a); });
    connect(m_view, &Viewport::editStarted, this, &MainWindow::stopPlayback);
    connect(m_view, &Viewport::editStarted, this, [this] { m_deleteContext = DeleteContext::View; });
    connect(m_view, &Viewport::selectionChanged, this, [this](int count) {
        if (count > 0) m_deleteContext = DeleteContext::View;
    });
    connect(m_view, &Viewport::eraseBegin, this, [this] { m_eraseOpen = false; });
    connect(m_view, &Viewport::eraseAt, this, &MainWindow::onEraseAt);
    connect(m_view, &Viewport::eraseEnd, this, [this] {
        if (m_eraseOpen) commitEdit();
        m_eraseOpen = false;
    });
    connect(m_view, &Viewport::annotationsEdited, this, &MainWindow::onAnnotationsEdited);
    connect(m_view, &Viewport::compareSlotAddRequested, this, &MainWindow::showCompareAddMenu);
    connect(m_view, &Viewport::compareSplitRequested, this, [this] {
        // Item #41 (10): one more compare window: A and B stay, the grid adds C and D panes.
        if (m_compareMode != CompareMode::Off && m_compareMode != CompareMode::Grid) setCompareMode(CompareMode::Grid);
    });
    connect(m_view, &Viewport::annotationsRemoved, this, &MainWindow::removeAnnotations);
    // Item #41 (3): a colour / thickness chosen in the text or shape editor becomes the brush, so
    // the next text or shape starts with it instead of the old default.
    connect(m_view, &Viewport::brushPicked, this, [this](const QColor& color, double size) {
        if (!color.isValid()) return;
        m_color = color;
        m_brushSize = size;
        if (m_swatch) m_swatch->setIcon(swatchIcon(color));
        if (m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->setBrush(m_color, m_brushSize, m_brushOpacity);
        QSettings s;
        s.setValue("noteColor", color.name());
        s.setValue("brushSize", size);
    });
    if (auto* c3d = m_viewport3d ? m_viewport3d->canvas() : nullptr) {
        connect(c3d, &Viewport3DCanvas::annotationCreated, this, [this](Annotation a) { onAnnotationCreated(a); });
        connect(c3d, &Viewport3DCanvas::editStarted, this, &MainWindow::stopPlayback);
        connect(c3d, &Viewport3DCanvas::eraseBegin, this, [this] { m_eraseOpen = false; });
        connect(c3d, &Viewport3DCanvas::eraseAt, this, &MainWindow::onEraseAt);
        connect(c3d, &Viewport3DCanvas::eraseEnd, this, [this] {
            if (m_eraseOpen) commitEdit();
            m_eraseOpen = false;
        });
        connect(c3d, &Viewport3DCanvas::annotationsEdited, this, &MainWindow::onAnnotationsEdited);
        connect(c3d, &Viewport3DCanvas::annotationsRemoved, this, &MainWindow::removeAnnotations);
        connect(c3d, &Viewport3DCanvas::meshChanged, this, [this](const Mesh3D&) {
            if (isViewport3dActive()) sync3DTimelineRange();
        });
    }
    connect(m_view, &Viewport::trackPlaced, this, &MainWindow::placeTrack);
    connect(m_view, &Viewport::trackMoved, this, &MainWindow::moveTrack);
    connect(m_view, &Viewport::trackSelected, this, [this](const QString& id) {
        m_selectedTrackId = id;
        refreshAnnotations();
        refreshMotionGraph();
    });
    connect(m_view, &Viewport::filesDropped, this, [this](const QStringList& paths) {
        // 2D animation: dropping picture files inserts them as image annotations; anything else
        // falls through to the normal media import so unrelated modes keep working.
        if (isCanvasSolo()) {
            QStringList rest;
            for (const QString& p : paths) {
                if (isSupportedImage(p))
                    insertImageFile(p);
                else
                    rest << p;
            }
            if (rest.isEmpty()) return;
            if (!rest.isEmpty()) openPaths(rest);
            return;
        }
        openPaths(paths);
    });
    connect(m_view, &Viewport::scrubBy, this, &MainWindow::scrubRelative);
    connect(m_timeline, &Timeline::scrubBy, this, &MainWindow::scrubRelative);
    connect(m_view, &Viewport::contextMenuAt, this, &MainWindow::showViewportMenu);
    connect(m_view, &Viewport::activeSideChanged, this, [this] {
        m_selectedTrackId.clear();  // tracks belong to one clip
        refreshAnnotations();
        refreshMotionGraph();
        if (m_notesDock && m_notesDock->isVisible()) syncNoteEditor();
    });
    connect(m_timeline, &Timeline::contextMenuAt, this, [this](qint64 f, QPoint g) { showTimelineMenu(f, g); });
    connect(m_clipBar, &ClipBar::contextMenuAt, this, [this](qint64 local, QPoint g) {
        const Loc loc = locate(m_current);
        if (loc) showTimelineMenu(loc.segment->start + local, g);
    });
    connect(m_view, &Viewport::zoomChanged, this, [this](double s) {
        m_zoomBtn->setText(QStringLiteral("%1%").arg(qRound(s * 100)));
    });
    connect(m_compareBar, &CompareBar::sourceAChosen, this, [this](const QString& id) {
        const Loc loc = locate(m_current);
        if (!loc || loc.source->id != id) chooseA(id);
    });
    connect(m_compareBar, &CompareBar::sourceBChosen, this, [this](const QString& id) {
        if (id != m_compareId) setCompareSource(id);
    });
    connect(m_compareBar, &CompareBar::swapRequested, this, &MainWindow::swapCompare);
    connect(m_compareBar, &CompareBar::modeChosen, this, &MainWindow::setCompareMode);
    connect(m_compareBar, &CompareBar::syncByTimeChanged, this, &MainWindow::setCompareByTime);
    connect(m_compareBar, &CompareBar::offsetChanged, this, &MainWindow::setCompareOffset);
    connect(m_compareBar, &CompareBar::audioSourceChosen, this, [this](int mode) {
        m_compareAudio = mode == 1 ? CompareAudio::A : mode == 2 ? CompareAudio::B
                        : mode == 3 ? CompareAudio::Both : CompareAudio::Auto;
        QSettings().setValue("audio/compare", mode == 1 ? "a" : mode == 2 ? "b" : mode == 3 ? "both" : "auto");
        if (m_playing) syncAudio(true);
        refreshWaveform();
    });
    connect(m_compareBar, &CompareBar::closeRequested, this, [this] { setCompareMode(CompareMode::Off); });

    m_playTimer.setTimerType(Qt::PreciseTimer);
    m_playTimer.setInterval(4);
    connect(&m_playTimer, &QTimer::timeout, this, &MainWindow::onPlayTick);

    m_cacheTimer.setInterval(250);
    connect(&m_cacheTimer, &QTimer::timeout, this, [this] {
        if (m_seq.total <= 0) return;
        if (m_playing) m_timeline->setRates(viewFps(), m_measuredFps);
        const quint64 rev = m_media.cacheRevision();
        if (rev == m_maskCacheRev && m_seqRev == m_maskSeqRev) return;
        m_maskCacheRev = rev;
        m_maskSeqRev = m_seqRev;
        QBitArray mask(m_seq.total);
        QHash<QString, QBitArray> parts;  // a source used by many segments is scanned once
        for (const Sequence::Segment& s : m_seq.segments) {
            FrameServer* srv = m_media.server(s.sourceId);
            if (!srv) continue;
            auto partIt = parts.find(s.sourceId);
            if (partIt == parts.end()) partIt = parts.insert(s.sourceId, srv->cachedMask());
            const QBitArray& part = *partIt;
            for (qsizetype i = 0; i < s.count; ++i) {
                const int64_t f = s.sourceFrame(i);
                if (f >= 0 && f < part.size() && part.testBit(qsizetype(f))) mask.setBit(qsizetype(s.start + i));
            }
        }
        m_timeline->setCacheMask(mask);
        if (m_editor && m_editorDock && m_editorDock->isVisible() && m_soloId.isEmpty()) m_editor->setCacheMask(mask);
    });
    m_cacheTimer.start();

    // Adaptive memory: the frame cache gives RAM back while the system runs short, and most of
    // it while the window is minimized (Android: in the background).
    m_memoryTimer.setInterval(2000);
    connect(&m_memoryTimer, &QTimer::timeout, this, &MainWindow::checkMemory);
    m_memoryTimer.start();
    m_backgroundTimer.setSingleShot(true);
    m_backgroundTimer.setInterval(Platform::isAndroid() ? 500 : 20000);
    connect(&m_backgroundTimer, &QTimer::timeout, this, &MainWindow::releaseForBackground);
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (!Platform::isAndroid()) return;
        if (state == Qt::ApplicationActive) {
            m_backgroundTimer.stop();
            resumeFromBackground();
        } else {
            autosaveForBackground();  // Android may end a background app without asking
            m_backgroundTimer.start();
        }
    });

    m_trackPoll.setInterval(40);
    connect(&m_trackPoll, &QTimer::timeout, this, &MainWindow::pollTracking);

    // Fullscreen repaint debounce: wait until the window stops resizing, then draw the viewer once.
    m_viewSettleTimer.setSingleShot(true);
    m_viewSettleTimer.setInterval(120);
    connect(&m_viewSettleTimer, &QTimer::timeout, this, &MainWindow::finishViewerStateChange);

    m_continueDrawing = settings.value("continueDrawing", false).toBool();
    m_drawingMode = settings.value("drawing/mode", false).toBool();
    {
        const int layout = settings.value("compare/layout", int(CompareMode::SideBySide)).toInt();
        if (layout > int(CompareMode::Off) && layout <= int(CompareMode::Grid)) m_lastCompareMode = CompareMode(layout);
    }
    m_onion = settings.value("onion/on", false).toBool();
    m_onionMode = std::clamp(settings.value("onion/mode", 0).toInt(), 0, 1);
    m_onionBefore = std::clamp(settings.value("onion/before", 2).toInt(), 0, 8);
    m_onionAfter = std::clamp(settings.value("onion/after", 1).toInt(), 0, 8);
    {
        // 0.0.1 had one "video frames" count for both directions.
        const int legacy = std::clamp(settings.value("onion/video", 0).toInt(), 0, 8);
        m_onionVideoBefore = std::clamp(settings.value("onion/videoBefore", legacy).toInt(), 0, 8);
        m_onionVideoAfter = std::clamp(settings.value("onion/videoAfter", legacy).toInt(), 0, 8);
    }
    m_onionStep = std::clamp(settings.value("onion/step", 1).toInt(), 1, 12);
    m_onionOpacity = std::clamp(settings.value("onion/opacity", 0.45).toDouble(), 0.05, 0.9);
    m_onionTint = settings.value("onion/tint", true).toBool();
    m_onionWhilePlaying = settings.value("onion/whilePlaying", false).toBool();
    if (const QColor c(settings.value("onion/beforeColor").toString()); c.isValid()) m_onionBeforeColor = c;
    if (const QColor c(settings.value("onion/afterColor").toString()); c.isValid()) m_onionAfterColor = c;
    populateOnionMenu();
    m_textSize = settings.value("textSize", 36.0).toDouble();
    m_brushOpacity = settings.value("brushOpacity", 1.0).toDouble();
    m_view->setTextSize(m_textSize);
    m_onionBtn->setChecked(m_onion);
    if (m_onionAction) m_onionAction->setChecked(m_onion);
    setVolume(settings.value("audio/volume", 0.8).toDouble());
    setMuted(settings.value("audio/muted", false).toBool());

    m_penStyle = static_cast<Tool>(std::clamp(settings.value("penStyle", int(Tool::Pen)).toInt(), int(Tool::Pencil), int(Tool::Highlighter)));
    m_eraserMode = static_cast<EraserMode>(
        std::clamp(settings.value("eraser/mode", int(EraserMode::Pixel)).toInt(), int(EraserMode::Object), int(EraserMode::Pixel)));
    setTool(Tool::Select);
    setColor(QColor::fromString(settings.value("noteColor", m_color.name()).toString()));
    setBrushSize(settings.value("brushSize", 3.0).toDouble());
    applyPenSettings(PenSettings::load());
    m_view->setPlaceholder(L("Drop media or start File > New Project", "미디어를 놓거나 파일 > 새 프로젝트로 시작하세요"));
    resize(1600, 940);
    m_defaultState = saveState(kLayoutVersion);  // every dock hidden: Window > Reset Layout
    restoreGeometry(settings.value("geometry").toByteArray());
    restoreLayout();
    refreshProjectTree();
    refreshClipList();
    refreshProperties();
    updateTitle();
    updateReadout();
    updateHud();

#ifndef CHARONOS_LITE
    // Built-in MCP endpoint for AI assistants (local named pipe, this Windows user only).
    m_mcp = new McpServer(this);
    if (settings.value("ai/mcpConsent", false).toBool() && settings.value("ai/mcpEnabled", false).toBool()) m_mcp->start();
    if (m_mcpAction) m_mcpAction->setChecked(m_mcp->isListening());
#endif

    // New version on GitHub? Asked once per version; Help > Check for Updates any time.
    m_updates = new UpdateChecker(this);
    m_mayaBridge = new MayaPlayblastBridge(this);
    connect(m_mayaBridge, &MayaPlayblastBridge::enabledChanged, this, &MainWindow::syncMayaReceiveUi);
    connect(m_mayaBridge, &MayaPlayblastBridge::playblastReceived, this, &MainWindow::handleMayaPlayblastReceived);
    syncMayaReceiveUi(false);
    // "CHARONOS.exe --open-3d <file>" from another process (Maya's Send to CHARONOS) lands here.
    m_open3d = new Open3DServer(this);
    connect(m_open3d, &Open3DServer::openRequested, this, &MainWindow::openModel3DPath);
    m_open3d->listen();
    if (settings.value("update/autoCheck", true).toBool() && !qEnvironmentVariableIsSet("CHARONOS_NO_UPDATE_CHECK"))
        QTimer::singleShot(2500, this, [this] { m_updates->check(false); });
    updateResponsiveLayout();
    initPluginHost();

    if (Platform::isAndroid()) {
        m_view->setPenOnlyDrawing(settings.value("touch/penOnly", true).toBool());
        QTimer::singleShot(700, this, [this] {
            if (!Platform::hasStorageAccess() &&
                QMessageBox::question(this, L("Storage Access", "저장소 접근"),
                                      L("CHARONOS reads videos and saves projects in your shared folders (Movies, Documents...).\n"
                                        "Allow access to files now?",
                                        "CHARONOS는 공유 폴더(동영상, 문서 등)에서 영상을 읽고 프로젝트를 저장합니다.\n지금 파일 접근을 허용할까요?"))
                    == QMessageBox::Yes)
                Platform::requestStorageAccess();
            // A project that was never saved is kept when Android ends the app in the background.
            QSettings s;
            const QString recovered = s.value("recovery/path").toString();
            if (recovered.isEmpty() || !QFileInfo::exists(recovered) || !m_project.sources.isEmpty()) return;
            s.remove("recovery/path");
            if (QMessageBox::question(this, L("Recover Project", "프로젝트 복구"),
                                      L("CHARONOS was closed with unsaved work. Open the recovered project?",
                                        "저장하지 않은 작업이 있었습니다. 복구한 프로젝트를 열까요?")) == QMessageBox::Yes)
                loadProject(recovered);
        });
    }
}

#ifndef CHARONOS_LITE
bool MainWindow::startMcpStdio()
{
    if (!m_mcp) return false;
    return m_mcp->startStdio();
}
#endif

bool MainWindow::isMayaReceiveEnabled() const
{
    return m_mayaBridge && m_mayaBridge->isEnabled();
}

void MainWindow::setMayaReceiveEnabled(bool on, bool persist)
{
    if (!m_mayaBridge) return;
    if (on && !m_mayaPluginEnabled) {
        syncMayaReceiveUi(false);
        return;
    }
    QString err;
    if (!m_mayaBridge->setEnabled(on, &err)) {
        syncMayaReceiveUi(false);
        if (persist)
            QSettings().setValue(QStringLiteral("maya/receiveEnabled"), false);
        showToast(L("Failed to start Maya Receive on 127.0.0.1:%1: %2",
                    "Maya 수신 시작 실패 (127.0.0.1:%1): %2")
                      .arg(m_mayaBridge->port())
                      .arg(err));
        return;
    }
    syncMayaReceiveUi(m_mayaBridge->isEnabled());
    if (persist) {
        QSettings().setValue(QStringLiteral("maya/receiveEnabled"), m_mayaBridge->isEnabled());
        if (m_mayaBridge->isEnabled()) {
            showToast(L("Maya Playblast Receive ON (127.0.0.1:%1)",
                        "Maya Playblast 수신 켜짐 (127.0.0.1:%1)").arg(m_mayaBridge->port()));
        } else {
            showToast(L("Maya Playblast Receive OFF", "Maya Playblast 수신 꺼짐"));
        }
    }
}

void MainWindow::syncMayaReceiveUi(bool on)
{
    if (m_mayaReceiveAction) {
        const QSignalBlocker blocker(m_mayaReceiveAction);
        m_mayaReceiveAction->setChecked(on);
    }
}

void MainWindow::handleMayaPlayblastReceived(const QString& path, const QString& name, const QString& source)
{
    if (path.isEmpty()) return;
    if (isViewport3dActive())
        setViewport3dActive(false);

    openPaths({ path });

    if (isMinimized())
        showNormal();
    raise();
    activateWindow();

    const QString label = name.isEmpty() ? QFileInfo(path).completeBaseName() : name;
    if (m_console) {
        m_console->append(QStringLiteral("[MayaBridge] Received playblast from %1: %2")
                              .arg(source.isEmpty() ? QStringLiteral("Maya") : source, path));
    }
    showToast(L("Maya Playblast received: %1", "Maya Playblast 수신됨: %1").arg(label));
}


MainWindow::~MainWindow()
{
#ifndef CHARONOS_LITE
    if (m_mcp) m_mcp->stop();
    if (m_plugins) m_plugins->shutdown();
#endif
    *m_audioCancel = true;  // long soundtrack decodes stop instead of holding up the exit
    if (m_mayaBridge) m_mayaBridge->stop();
    if (m_trackJob) m_trackJob->cancel = true;
    if (m_trackThread) {
        m_trackThread->wait();
        delete m_trackThread;
    }
    m_playTimer.stop();
    m_shuttleTimer.stop();
    m_audio.stop();
    for (QThread* t : m_audioThreads) {
        t->wait();
        delete t;
    }
    for (QThread* t : m_plateThreads) {
        t->wait();
        delete t;
    }
    m_media.clear();
}

// ================================================================== UI construction

QToolButton* MainWindow::iconButton(const QString& icon, const QString& tip, int box, int iconPx)
{
    auto* b = new QToolButton;
    b->setIcon(Icons::icon(icon));
    b->setIconSize(QSize(iconPx, iconPx));
    b->setFixedSize(box, box);
    b->setToolTip(tip);
    b->setFocusPolicy(Qt::NoFocus);
    b->setAutoRaise(true);
    return b;
}

QWidget* MainWindow::panelHeader(const QString& title, QWidget* panel, QLabel** titleLabel)
{
    auto* header = new QWidget;
    header->setObjectName("PanelHeader");
    header->setAttribute(Qt::WA_StyledBackground);
    header->setFixedHeight(Ui::panelHeaderHeight);
    auto* h = new QHBoxLayout(header);
    h->setContentsMargins(Ui::space3, 0, Ui::space1, 0);
    h->setSpacing(Ui::space2);
    auto* label = new QLabel(title);
    label->setObjectName("PanelTitle");
    auto* close = iconButton("close", L("Close Panel", "패널 닫기"), 22, 14);
    connect(close, &QToolButton::clicked, this, [this, panel] { setPanelVisible(panel, false); });
    h->addWidget(label);
    h->addStretch(1);
    h->addWidget(close);
    if (titleLabel) *titleLabel = label;
    return header;
}

QWidget* MainWindow::buildProjectPanel()
{
    m_projectPanel = new QWidget;
    m_projectPanel->setObjectName("Panel");
    m_projectPanel->setAttribute(Qt::WA_StyledBackground);
    auto* v = new QVBoxLayout(m_projectPanel);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    v->addWidget(panelHeader(QStringLiteral("Project View"), m_projectPanel));

    m_tree = new QTreeWidget;
    m_tree->setObjectName(QStringLiteral("ProjectTree"));
    m_tree->setColumnCount(1);
    m_tree->setHeaderLabels({ L("Name", "이름") });
    m_tree->setItemDelegate(makeABDelegate(m_tree));
    m_tree->setIndentation(14);
    m_tree->setIconSize(QSize(16, 16));
    m_tree->setFocusPolicy(Qt::NoFocus);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tree->setDragEnabled(true);
    m_tree->setDragDropMode(QAbstractItemView::DragDrop); // file imports are handled by eventFilter
    m_tree->setDefaultDropAction(Qt::CopyAction);
    connect(m_tree, &QTreeWidget::itemPressed, this, [this](QTreeWidgetItem* item) {
        if (item && item->data(0, RoleKind).toString() == "source") m_deleteContext = DeleteContext::Sources;
    });
    connect(m_tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        if (!item) return;
        if (item->data(0, RoleKind).toString() == "source") {
            const QString id = item->data(0, RoleId).toString();
            if (const Source* s = m_project.find(id); s && s->media.isModel3D())
                openModel3DSource(id);
        }
    });
    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
        const QString kind = item->data(0, RoleKind).toString();
        if (kind == "source") {
            const QString id = item->data(0, RoleId).toString();
            if (const Source* s = m_project.find(id); s && s->media.isModel3D()) openModel3DSource(id);
            else setSolo(id);
        } else if (kind == "session") {
            setViewport3dActive(false);
            switchToSession(item->data(0, RoleSessionIndex).toInt());
        } else if (kind == "timeline") {
            setViewport3dActive(false);
            setSolo(QString());
        }
    });
    connect(m_tree, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QTreeWidgetItem* item = m_tree->itemAt(pos);
        const QString kind = item ? item->data(0, RoleKind).toString() : QString();
        QMenu menu(this);
        if (kind == "folder") {
            const QString name = item->data(0, Qt::UserRole + 2).toString();
            menu.addAction(L("Rename Folder...", "폴더 이름 변경..."), this, [this, name] {
                bool ok; const QString next = QInputDialog::getText(this, L("Folder Name", "폴더 이름"), QString(), QLineEdit::Normal, name, &ok).trimmed();
                if (!ok || next.isEmpty() || m_project.folders.contains(next)) return;
                m_project.folders[m_project.folders.indexOf(name)] = next;
                for (auto& s : m_project.sources) if (s.folder == name) s.folder = next;
                setDirty(true); refreshProjectTree();
            });
            menu.addAction(L("Remove Folder (keep sources)", "폴더 제거 (소스 유지)"), this, [this, name] {
                m_project.folders.removeAll(name);
                for (auto& s : m_project.sources) if (s.folder == name) s.folder.clear();
                setDirty(true); refreshProjectTree();
            });
        } else if (kind == "source") {
            addSourceActions(menu, item->data(0, RoleId).toString(), -1);
        } else if (kind == "session") {
            const int idx = item->data(0, RoleSessionIndex).toInt();
            menu.addAction(L("Rename...", "이름 바꾸기..."), this, [this, idx] {
                if (idx < 0 || idx >= m_project.sessions.size()) return;
                bool ok = false;
                const QString name = QInputDialog::getText(this, L("Session Name", "세션 이름"), QString(), QLineEdit::Normal,
                                                           m_project.sessions[idx].name, &ok);
                if (!ok || name.trimmed().isEmpty()) return;
                m_project.sessions[idx].name = name.trimmed();
                if (idx == m_project.currentSession) {
                    m_timelineTitle->setText(name.trimmed());
                    m_project.timeline.name = name.trimmed();
                }
                setDirty(true); refreshProjectTree();
            });
            menu.addAction(L("Delete Session...", "세션 삭제..."), this, [this, idx] {
                if (idx < 0 || idx >= m_project.sessions.size() || m_project.sessions.size() <= 1) {
                    showToast(L("Cannot delete the last session", "마지막 세션은 삭제할 수 없습니다"));
                    return;
                }
                if (QMessageBox::question(this, L("Delete Session", "세션 삭제"),
                        L("Delete session \"%1\" and all its sources?", "\"%1\" 세션과 모든 소스를 삭제하시겠습니까?").arg(m_project.sessions[idx].name))
                    != QMessageBox::Yes) return;
                const bool active = idx == m_project.currentSession;
                if (active) {
                    // Commit pending edits before the session (and its live source ids) go away.
                    m_view->commitEdits();
                    if (m_pending) commitEdit();
                }
                m_project.sessions.remove(idx);
                if (active) {
                    // The live fields still hold the deleted session's data; load a surviving
                    // session without writing those fields over it.
                    const int target = std::min(idx, static_cast<int>(m_project.sessions.size()) - 1);
                    m_project.currentSession = target;  // keep session() valid while switching
                    switchToSession(target, false);
                } else if (idx < m_project.currentSession) {
                    --m_project.currentSession;
                }
                setDirty(true); refreshProjectTree();
            });
        } else if (kind == "timeline") {
            menu.addAction(Icons::icon("film"), L("View Timeline", "타임라인 보기"), this, [this] { setSolo(QString()); });
            menu.addAction(L("Rename...", "이름 바꾸기..."), this, [this] {
                bool ok = false;
                const QString name = QInputDialog::getText(this, L("Timeline Name", "타임라인 이름"), QString(), QLineEdit::Normal,
                                                           m_project.timeline.name, &ok);
                if (!ok || name.trimmed().isEmpty()) return;
                m_project.timeline.name = name.trimmed();
                m_timelineTitle->setText(m_project.timeline.name);
                setDirty(true);
                refreshProjectTree();
                updateTitle();
            });
        } else {
            menu.addAction(Icons::icon("import"), L("Import Media...", "미디어 가져오기..."), this, &MainWindow::importDialog);
            menu.addAction(L("Open Project...", "프로젝트 열기..."), this, &MainWindow::openProjectDialog);
        }
        menu.addSeparator();
        menu.addAction(Icons::icon("timeline-add"), L("New Session", "새 세션"), this, [this] { newSession(); });
        menu.addAction(L("New Folder...", "새 폴더..."), this, &MainWindow::addFolder);
        menu.addAction(L("Import Folder...", "폴더 가져오기..."), this, &MainWindow::importFolderDialog);
        menu.exec(m_tree->viewport()->mapToGlobal(pos));
    });
    v->addWidget(m_tree, 1);

    auto* footer = new QWidget;
    footer->setObjectName("PanelFooter");
    footer->setAttribute(Qt::WA_StyledBackground);
    auto* f = new QHBoxLayout(footer);
    f->setContentsMargins(6, 3, 6, 3);
    f->setSpacing(2);
    auto* imp = iconButton("import", L("Import Media", "미디어 가져오기"), 26, 16);
    connect(imp, &QToolButton::clicked, this, &MainWindow::importDialog);
    auto* addTl = iconButton("timeline-add", L("New Session", "새 세션"), 26, 16);
    connect(addTl, &QToolButton::clicked, this, [this] { newSession(); });
    auto* cmp = iconButton("compare", L("Compare as B", "B로 비교"), 26, 16);
    connect(cmp, &QToolButton::clicked, this, [this] {
        for (QTreeWidgetItem* it : m_tree->selectedItems())
            if (it->data(0, RoleKind).toString() == "source") return setCompareSource(it->data(0, RoleId).toString());
    });
    auto* del = iconButton("trash", L("Remove from Project", "프로젝트에서 제거"), 26, 16);
    connect(del, &QToolButton::clicked, this, [this] {
        QStringList ids;
        for (QTreeWidgetItem* it : m_tree->selectedItems())
            if (it->data(0, RoleKind).toString() == "source") ids << it->data(0, RoleId).toString();
        for (const QString& id : ids) removeSource(id);
    });
    f->addWidget(imp);
    f->addWidget(addTl);
    f->addWidget(cmp);
    f->addStretch(1);
    f->addWidget(del);
    v->addWidget(footer);
    return m_projectPanel;
}

QWidget* MainWindow::buildTimelinePanel()
{
    m_timelinePanel = new QWidget;
    m_timelinePanel->setObjectName("Panel");
    m_timelinePanel->setAttribute(Qt::WA_StyledBackground);
    auto* v = new QVBoxLayout(m_timelinePanel);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    v->addWidget(panelHeader(m_project.timeline.name, m_timelinePanel, &m_timelineTitle));

    m_tabs = new QTabWidget;
    m_tabs->setDocumentMode(true);
    m_clipList = new QListWidget(m_tabs);
    m_clipList->hide();  // Sources tab removed; keep widget alive for refreshClipList()
    // Also allow copying a source out to the timeline canvas. Same-list drops still move.
    m_clipList->setDragDropMode(QAbstractItemView::DragDrop);
    m_clipList->setDefaultDropAction(Qt::MoveAction);
    m_clipList->setFocusPolicy(Qt::NoFocus);
    m_clipList->setIconSize(QSize(16, 16));
    m_clipList->setItemDelegate(makeABDelegate(m_clipList));
    m_clipList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_clipList->setTextElideMode(Qt::ElideMiddle);
    m_clipList->setResizeMode(QListView::Adjust);  // re-layout rows to the new width
    connect(m_clipList->model(), &QAbstractItemModel::rowsMoved, this, [this] {
        if (m_fillingClipList) return;
        QStringList order;
        for (int i = 0; i < m_clipList->count(); ++i) order << m_clipList->item(i)->data(RoleClip).toString();
        // Deferred: the list is still inside its own drop handling here. The new order packs the
        // clips of V1 back to back (clips on other tracks keep their place).
        QTimer::singleShot(0, this, [this, order] {
            QStringList v1;
            for (const QString& uid : order)
                if (const TimelineClip* c = m_project.timeline.clip(uid); c && c->track == 0) v1 << uid;
            editTimeline([&](TimelineDoc& doc) { return tl::reorderTrack(doc, v1, lengthFn()); }, L("Reorder Clips", "클립 순서"));
        });
    });
    connect(m_clipList, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!m_soloId.isEmpty()) setSolo(QString());
        if (const TimelineClip* c = m_project.timeline.clip(item->data(RoleClip).toString())) goToFrame(tl::span(*c, lengthFn()).start);
        if (m_editor) {
            m_editor->setSelectedClip(item->data(RoleClip).toString());
            if (m_editorDock && m_editorDock->isVisible()) m_editor->setFocus(Qt::MouseFocusReason);
        }
    });
    m_clipList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_clipList, &QListWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QListWidgetItem* item = m_clipList->itemAt(pos);
        QMenu menu(this);
        if (item)
            addSourceActions(menu, item->data(RoleId).toString(), m_clipList->row(item), item->data(RoleClip).toString());
        else
            menu.addAction(Icons::icon("import"), L("Import Media...", "미디어 가져오기..."), this, &MainWindow::importDialog);
        menu.addSeparator();
        menu.addAction(L("Import Folder...", "폴더 가져오기..."), this, &MainWindow::importFolderDialog);
        menu.addAction(L("New Folder...", "새 폴더..."), this, &MainWindow::addFolder);
        menu.addAction(L("New Project...", "새 프로젝트..."), this, &MainWindow::newProject);
        menu.exec(m_clipList->viewport()->mapToGlobal(pos));
    });
    m_props = new QWidget;
    new QFormLayout(m_props);
    auto* propsScroll = new QScrollArea;
    propsScroll->setWidgetResizable(true);
    propsScroll->setFrameShape(QFrame::NoFrame);
    propsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    propsScroll->setWidget(m_props);
    m_tabs->addTab(propsScroll, L("Properties", "속성"));
    m_tabs->tabBar()->hide();  // single tab: no tab bar needed
    v->addWidget(m_tabs, 1);

    auto* footer = new QWidget(m_timelinePanel);
    footer->setObjectName("PanelFooter");
    footer->setAttribute(Qt::WA_StyledBackground);
    footer->hide();  // Sources list removed; footer not needed
    auto* f = new QHBoxLayout(footer);
    f->setContentsMargins(6, 3, 6, 3);
    f->setSpacing(2);
    auto move = [this](int delta) {
        QListWidgetItem* item = m_clipList->currentItem();
        if (!item) return;
        const QString uid = item->data(RoleClip).toString();
        if (editTimeline([&](TimelineDoc& doc) { return tl::swapNeighbour(doc, uid, delta, lengthFn()); }, L("Reorder Clips", "클립 순서")))
            for (int i = 0; i < m_clipList->count(); ++i)
                if (m_clipList->item(i)->data(RoleClip).toString() == uid) m_clipList->setCurrentRow(i);
    };
    auto* up = iconButton("up", L("Move Up", "위로"), 26, 16);
    auto* down = iconButton("down", L("Move Down", "아래로"), 26, 16);
    connect(up, &QToolButton::clicked, this, [move] { move(-1); });
    connect(down, &QToolButton::clicked, this, [move] { move(1); });
    auto* sort = iconButton("sort", L("Sort by Name", "이름순 정렬"), 26, 16);
    connect(sort, &QToolButton::clicked, this, [this] {
        QCollator col;
        col.setNumericMode(true);
        auto nameOf = [this](const QString& uid) {
            const TimelineClip* c = m_project.timeline.clip(uid);
            const Source* s = c ? m_project.find(c->sourceId) : nullptr;
            return s ? s->displayName() : QString();
        };
        QStringList v1;
        for (const QString& uid : videoClipOrder())
            if (const TimelineClip* c = m_project.timeline.clip(uid); c && c->track == 0) v1 << uid;
        std::stable_sort(v1.begin(), v1.end(), [&](const QString& a, const QString& b) {
            const int byName = col.compare(nameOf(a), nameOf(b));
            return byName != 0 ? byName < 0 : m_project.timeline.clip(a)->in < m_project.timeline.clip(b)->in;
        });
        editTimeline([&](TimelineDoc& doc) { return tl::reorderTrack(doc, v1, lengthFn()); }, L("Sort by Name", "이름순 정렬"));
    });
    auto* remove = iconButton("trash", L("Remove from Timeline", "타임라인에서 빼기"), 26, 16);
    connect(remove, &QToolButton::clicked, this, [this] {
        if (QListWidgetItem* item = m_clipList->currentItem()) removeClip(item->data(RoleClip).toString());
    });
    auto* folder = iconButton("folder", L("Import Folder (right-click: New Folder)", "폴더 가져오기 (우클릭: 새 폴더)"), 26, 16);
    folder->setObjectName("SourcesFolderButton");
    connect(folder, &QToolButton::clicked, this, &MainWindow::importFolderDialog);
    folder->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(folder, &QToolButton::customContextMenuRequested, this, [this] { addFolder(); });
    f->addWidget(folder);
    f->addWidget(up);
    f->addWidget(down);
    f->addWidget(sort);
    f->addStretch(1);
    f->addWidget(remove);
    // footer hidden above; not added to layout
    return m_timelinePanel;
}

QWidget* MainWindow::buildToolStrip()
{
    m_toolStrip = new QWidget;
    m_toolStrip->setObjectName("ToolStrip");
    m_toolStrip->setAttribute(Qt::WA_StyledBackground);
    m_toolStrip->setFixedWidth(42);
    auto* v = new QVBoxLayout(m_toolStrip);
    v->setContentsMargins(5, 8, 5, 8);
    v->setSpacing(3);

    // Inset hairline between tool groups; the line stops short of the strip edges.
    auto divider = [v] {
        v->addSpacing(5);
        auto* line = new QWidget;
        line->setFixedSize(18, 1);
        line->setAutoFillBackground(true);
        QPalette p = line->palette();
        p.setColor(QPalette::Window, Pal::border);
        line->setPalette(p);
        v->addWidget(line, 0, Qt::AlignHCenter);
        v->addSpacing(5);
    };

    const QList<std::tuple<Tool, QString, QString>> tools = {
        { Tool::Select, "cursor", L("Select  V", "선택  V") },
        { Tool::Pencil, "pencil", L("Pencil  P", "펜슬  P") },
        { Tool::Eraser, "eraser", L("Eraser  E", "지우개  E") }, { Tool::Text, "text", L("Text  T", "텍스트  T") },
        { Tool::Arrow, "arrow", L("Arrow  A", "화살표  A") },   { Tool::Line, "line", L("Line  L", "직선  L") },
        { Tool::Rect, "rect", L("Rectangle  R", "사각형  R") },     { Tool::Circle, "ellipse", L("Ellipse  C", "원  C") },
    };
    for (const auto& [tool, icon, tip] : tools) {
        auto* b = iconButton(icon, tip, 32, 18);
        b->setCheckable(true);
        const Tool t = tool;
        connect(b, &QToolButton::clicked, this, [this, t] { setTool(t == Tool::Pencil ? m_penStyle : t); });
        if (t == Tool::Pencil) {
            m_penButton = b;
            b->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(b, &QToolButton::customContextMenuRequested, this, [this, b](QPoint pos) {
                QMenu menu(this);
                for (const auto& [style, name, icon] : {
                    std::tuple{Tool::Pencil, L("Pencil", "연필"), QString("pencil")},
                    std::tuple{Tool::Pen, L("Pen", "펜"), QString("pen")},
                    std::tuple{Tool::Highlighter, L("Highlighter", "형광펜"), QString("highlighter")} }) {
                    auto* action = menu.addAction(Icons::icon(icon), name, this, [this, style] { setTool(style); });
                    action->setCheckable(true); action->setChecked(m_penStyle == style);
                }
                menu.addSeparator();
                const QPoint at = b->mapToGlobal(QPoint(b->width() + 6, 0));
                menu.addAction(Icons::icon("settings"), L("Pen Settings...", "펜 설정..."), this, [this, at] { openPenSettings(at); });
                menu.exec(b->mapToGlobal(pos));
            });
        }
        if (t == Tool::Eraser) {
            // Right-click the eraser to switch between whole-object and pixel-level erasing.
            b->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(b, &QToolButton::customContextMenuRequested, this, [this, b](QPoint pos) {
                QMenu menu(this);
                auto* object = menu.addAction(Icons::icon("eraser"), L("Object", "개체"),
                                              this, [this] { setEraserMode(EraserMode::Object); });
                object->setCheckable(true);
                object->setChecked(m_eraserMode == EraserMode::Object);
                auto* pixel = menu.addAction(Icons::icon("pencil"), L("Pixel", "픽셀"),
                                             this, [this] { setEraserMode(EraserMode::Pixel); });
                pixel->setCheckable(true);
                pixel->setChecked(m_eraserMode == EraserMode::Pixel);
                menu.addSeparator();
                menu.addAction(L("Right-click: switch eraser mode", "우클릭: 지우개 모드 전환"));
                menu.exec(b->mapToGlobal(pos));
            });
            b->setToolTip(L("Eraser  E · right-click: object / pixel", "지우개  E · 우클릭: 개체/픽셀"));
        }
        m_toolButtons[tool] = b;
        v->addWidget(b);
        if (t == Tool::Select) divider();
    }
    divider();

    m_swatch = new QToolButton;
    m_swatch->setObjectName("Swatch");
    m_swatch->setFixedSize(32, 32);
    m_swatch->setIconSize(QSize(20, 20));
    m_swatch->setToolTip(L("Annotation Color", "주석 색상"));
    m_swatch->setFocusPolicy(Qt::NoFocus);
    m_swatch->setPopupMode(QToolButton::InstantPopup);
    auto* colorMenu = new QMenu(m_swatch);
    for (const auto& [name, color] : noteColors()) {
        const QColor c = color;
        colorMenu->addAction(swatchIcon(c), name, this, [this, c] { setColor(c); });
    }
    colorMenu->addSeparator();
    colorMenu->addAction(L("More Colors...", "다른 색상..."), this, [this] {
        const QColor c = QColorDialog::getColor(m_color, this, L("Annotation Color", "주석 색상"));
        if (c.isValid()) setColor(c);
    });
    m_swatch->setMenu(colorMenu);
    v->addWidget(m_swatch);

    // Free values for width / opacity / text size. With a selection the values apply to it.
    auto* width = iconButton("width", L("Stroke", "선 설정"), 32, 18);
    m_strokePanel = new StrokePanel(this);
    connect(width, &QToolButton::clicked, this, [this, width] {
        double w = m_brushSize, o = m_brushOpacity, t = m_textSize;
        if (const Annotation* a = firstSelected()) {
            w = a->size;
            o = a->opacity;
            if (a->type == "text") t = a->fontSize;
        }
        m_strokePanel->setValues(w, o, t);
        m_strokePanel->popupBelow(width);
    });
    connect(m_strokePanel, &StrokePanel::widthChanged, this, [this](double v) {
        if (!applyToSelection([v](Annotation& a) { a.size = v; })) setBrushSize(v);
    });
    connect(m_strokePanel, &StrokePanel::opacityChanged, this, [this](double v) {
        if (applyToSelection([v](Annotation& a) { a.opacity = v; })) return;
        m_brushOpacity = v;
        m_view->setBrush(m_color, m_brushSize, m_brushOpacity);
        if (m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->setBrush(m_color, m_brushSize, m_brushOpacity);
        QSettings().setValue("brushOpacity", v);
    });
    connect(m_strokePanel, &StrokePanel::textSizeChanged, this, [this](double v) {
        if (applyToSelection([v](Annotation& a) { if (a.type == "text") a.fontSize = v / a.scale; })) return;
        m_textSize = v;
        m_view->setTextSize(v);
        QSettings().setValue("textSize", v);
    });
    connect(m_strokePanel, &StrokePanel::closed, this, [this] {
        if (m_pending) commitEdit();  // one undo step for the whole panel session
    });
    v->addWidget(width);

    m_onionBtn = iconButton("onion", L("Onion Skin  Shift+O", "어니언 스킨  Shift+O"), 32, 18);
    m_onionBtn->setCheckable(true);
    connect(m_onionBtn, &QToolButton::clicked, this, [this](bool on) { setOnion(on); });
    m_onionMenu = new QMenu(m_onionBtn);
    m_onionMenu->setObjectName("OnionMenu");
    m_onionBtn->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_onionBtn, &QToolButton::customContextMenuRequested, this, [this] {
        m_onionMenu->exec(m_onionBtn->mapToGlobal(QPoint(m_onionBtn->width() + 4, 0)));
    });
    m_onionBtn->setToolTip(L("Onion Skin  Shift+O · right-click: settings", "어니언 스킨  Shift+O · 우클릭: 설정"));
    v->addWidget(m_onionBtn);
    divider();

    auto* undoBtn = iconButton("undo", L("Undo  Ctrl+Z", "실행 취소  Ctrl+Z"), 32, 18);
    auto* redoBtn = iconButton("redo", L("Redo  Ctrl+Shift+Z", "다시 실행  Ctrl+Shift+Z"), 32, 18);
    auto* trashBtn = iconButton("trash", L("Clear Clip Annotations", "클립 주석 모두 삭제"), 32, 18);
    connect(undoBtn, &QToolButton::clicked, this, &MainWindow::undo);
    connect(redoBtn, &QToolButton::clicked, this, &MainWindow::redo);
    connect(trashBtn, &QToolButton::clicked, this, &MainWindow::clearAllInClip);
    v->addWidget(undoBtn);
    v->addWidget(redoBtn);
    v->addWidget(trashBtn);
    v->addStretch(1);
    return m_toolStrip;
}

QWidget* MainWindow::buildBottomBar()
{
    auto* bar = new QWidget;
    bar->setObjectName("BottomBar");
    bar->setAttribute(Qt::WA_StyledBackground);
    bar->setFixedHeight(Ui::bottomBarHeight);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(Ui::space2, 0, Ui::space3, 0);
    h->setSpacing(2);

    // left: panel toggles + compare
    auto* sidebar = iconButton("sidebar", L("Project Panel", "프로젝트 패널"), 30, 18);
    connect(sidebar, &QToolButton::clicked, this, [this] {
        const bool show = !(m_projectPanel->isVisible() || m_timelinePanel->isVisible());
        m_projectPanel->setVisible(show);
        m_timelinePanel->setVisible(show);
        m_projectPanel->parentWidget()->setVisible(show);
    });
    auto* toolbarBtn = iconButton("toolbar", L("Annotation Toolbar", "주석 도구 막대"), 30, 18);
    auto* strip = toolbarBtn;
    connect(strip, &QToolButton::clicked, this, [this] { m_toolStrip->setVisible(!m_toolStrip->isVisible()); });
    m_compareBtn = iconButton("compare", L("Compare A / B  (click: on / off · arrow: layout)", "A / B 비교  (클릭: 켜기 / 끄기 · 화살표: 보기 방식)"), 42, 18);
    m_compareBtn->setCheckable(true);
    m_compareBtn->setPopupMode(QToolButton::MenuButtonPopup);
    m_compareBtn->setObjectName("CompareButton");
    connect(m_compareBtn, &QToolButton::clicked, this, [this] {
        setCompareMode(m_compareMode == CompareMode::Off ? m_lastCompareMode : CompareMode::Off);
    });
    auto* cmpMenu = new QMenu(m_compareBtn);
    const QList<std::tuple<CompareMode, QString, QString>> modes = {
        { CompareMode::Off, "", L("Compare Off", "비교 끄기") },
        { CompareMode::SideBySide, "side", L("Side by Side", "좌우") },
        { CompareMode::TopBottom, "stack", L("Top / Bottom", "위아래") },
        { CompareMode::Wipe, "wipe", L("Wipe", "와이프") },
        { CompareMode::Blend, "blend", L("Overlay (50%)", "겹쳐 보기 (50%)") },
        { CompareMode::Grid, "layout", L("4-Up Grid", "4분할") },
    };
    for (const auto& [mode, icon, label] : modes) {
        const CompareMode m = mode;
        cmpMenu->addAction(icon.isEmpty() ? QIcon() : Icons::icon(icon), label, this, [this, m] { setCompareMode(m); });
    }
    cmpMenu->addSeparator();
    cmpMenu->addAction(Icons::icon("swap"), L("Swap A / B", "A / B 바꾸기"), this, &MainWindow::swapCompare);
    m_compareBtn->setMenu(cmpMenu);
    h->addWidget(sidebar);
    h->addWidget(strip);
    h->addWidget(m_compareBtn);
    h->addSpacing(10);
    m_readout = new QLabel;
    m_readout->setObjectName("Readout");
    m_readout->setMinimumWidth(210);
    m_readout->setToolTip(L("Timecode · current frame / total frames", "타임코드 · 현재 프레임 / 전체 프레임"));
    h->addWidget(m_readout);
    h->addStretch(1);

    // center: transport
    auto add = [&](const QString& icon, const QString& tip, auto slot, int box = 30, int px = 18) {
        auto* b = iconButton(icon, tip, box, px);
        connect(b, &QToolButton::clicked, this, slot);
        h->addWidget(b);
        return b;
    };
    add("start", L("First Frame  Home", "처음  Home"), [this] { stopPlayback(); goToFrame(playRange().first); });
    QToolButton* prevMark = add("prev-mark", L("Previous Bookmark  Ctrl+←", "이전 북마크  Ctrl+←"), [this] { jumpBookmark(-1); });
    add("step-back", L("Previous Frame  ←", "이전 프레임  ←"), [this] { step(-1); });
    m_playBtn = add("play", L("Play / Pause  Space · Ctrl: bookmarked frames only", "재생 / 정지  Space · Ctrl: 북마크 단계 재생"), [this] { togglePlay(QApplication::keyboardModifiers() & Qt::ControlModifier); }, 36, 22);
    m_playBtn->setObjectName("PlayButton");
    add("step-fwd", L("Next Frame  →", "다음 프레임  →"), [this] { step(1); });
    QToolButton* nextMark = add("next-mark", L("Next Bookmark  Ctrl+→", "다음 북마크  Ctrl+→"), [this] { jumpBookmark(1); });
    add("end", L("Last Frame  End", "끝  End"), [this] { stopPlayback(); goToFrame(playRange().second); });
    h->addSpacing(6);
    m_loopBtn = add("loop", L("Loop In/Out  Ctrl+L", "In/Out 반복  Ctrl+L"), [this] { toggleLoop(); });
    m_loopBtn->setCheckable(true);
    h->addStretch(1);

    // right: zoom
    m_zoomBtn = new QToolButton;
    m_zoomBtn->setObjectName(QStringLiteral("ZoomButton"));
    m_zoomBtn->setText("100%");
    m_zoomBtn->setToolTip(L("Zoom", "확대 비율"));
    m_zoomBtn->setFocusPolicy(Qt::NoFocus);
    m_zoomBtn->setPopupMode(QToolButton::InstantPopup);
    m_zoomBtn->setMinimumWidth(56);
    auto* zoomMenu = new QMenu(m_zoomBtn);
    zoomMenu->addAction(L("Fit  F", "화면에 맞추기  F"), this, [this] { m_view->fitToView(); });
    zoomMenu->addSeparator();
    for (int z : { 25, 50, 100, 200, 400 })
        zoomMenu->addAction(QStringLiteral("%1%").arg(z), this, [this, z] { m_view->setZoom(z / 100.0); });
    m_zoomBtn->setMenu(zoomMenu);
    m_fullscreenBtn = iconButton("fullscreen", L("Full Screen  F11", "전체 화면  F11"), 30, 18);
    m_fullscreenBtn->setCheckable(true);
    connect(m_fullscreenBtn, &QToolButton::clicked, this, &MainWindow::toggleFullscreenMode);
    m_viewModeBtn = iconButton("eye", L("View Mode", "보기 모드"), 30, 18);
    m_viewModeBtn->setCheckable(true);
    connect(m_viewModeBtn, &QToolButton::clicked, this, [this](bool on) { setViewerOnly(on); });
    // Keep on Top is a desktop window feature; Android has no such state, so the button is skipped.
    if (!Platform::isAndroid()) {
        m_topmostBtn = iconButton("pin", L("Keep on Top", "항상 위에 표시"), 30, 18);
        m_topmostBtn->setCheckable(true);
        m_topmostBtn->setChecked(m_alwaysOnTop);
        connect(m_topmostBtn, &QToolButton::toggled, this, &MainWindow::setAlwaysOnTop);
    }
    // Playback resolution, immediately left of the volume control. Compact text button with an
    // instant popup, matching the zoom dropdown. Choices are populated from the source dimensions.
    m_resBtn = new QToolButton;
    m_resBtn->setObjectName(QStringLiteral("ResolutionButton"));
    m_resBtn->setText(QStringLiteral("Unknown"));
    m_resBtn->setToolTip(L("Playback resolution", "재생 해상도"));
    m_resBtn->setFocusPolicy(Qt::NoFocus);
    m_resBtn->setPopupMode(QToolButton::InstantPopup);
    m_resBtn->setMinimumWidth(58);
    m_resMenu = new QMenu(m_resBtn);
    m_resBtn->setMenu(m_resMenu);
    updateResolutionMenu({});

    // volume (Keyframe Pro puts it next to the zoom readout)
    m_muteBtn = iconButton("volume", L("Mute", "소리 끄기"), 30, 18);
    m_muteBtn->setCheckable(true);
    connect(m_muteBtn, &QToolButton::clicked, this, [this](bool on) { setMuted(on); });
    m_volumeSlider = new QSlider(Qt::Horizontal);
    m_volumeSlider->setRange(0, 100);
    m_volumeSlider->setFixedWidth(84);
    m_volumeSlider->setFocusPolicy(Qt::NoFocus);
    m_volumeSlider->setToolTip(L("Volume", "볼륨"));
    connect(m_volumeSlider, &QSlider::valueChanged, this, [this](int v) { setVolume(v / 100.0); });
    h->addWidget(m_resBtn);
    h->addWidget(m_muteBtn);
    h->addWidget(m_volumeSlider);
    h->addSpacing(14);
    auto* zoomIcon = iconButton("zoom", QString(), 24, 15);
    h->addWidget(zoomIcon);
    h->addWidget(m_zoomBtn);
    h->addWidget(m_viewModeBtn);
    if (m_topmostBtn) h->addWidget(m_topmostBtn);
    h->addWidget(m_fullscreenBtn);
    // Narrow windows (a portrait clip, view mode): these give way first-to-last so the bar never
    // holds the window wide; play / step / first / last, view mode and full screen always stay.
    m_transportCollapse = { m_volumeSlider, m_resBtn, zoomIcon, m_topmostBtn, m_readout, prevMark, nextMark,
                            m_zoomBtn, m_muteBtn, m_loopBtn, toolbarBtn, m_compareBtn };
    m_transportCollapse.removeAll(nullptr);
    bar->installEventFilter(this);
    return bar;
}

void MainWindow::updateResolutionMenu(const QSize& sourceSize)
{
    if (!m_resBtn || !m_resMenu) return;
    // A selection that the new source cannot support falls back to the original size.
    m_playbackHeight = PlaybackResolution::clampSelection(m_playbackHeight, sourceSize.height());
    m_resMenu->clear();
    auto add = [&](int height, const QString& label) {
        QAction* a = m_resMenu->addAction(label);
        a->setCheckable(true);
        a->setChecked(m_playbackHeight == height);
        a->setData(height);
        connect(a, &QAction::triggered, this, [this, height] { setPlaybackResolution(height); });
    };
    add(0, L("Original / Source", "원본 / 소스"));
    if (!sourceSize.isEmpty()) {
        // Only genuine downsample steps are meaningful: no upscaling is offered.
        for (int h : PlaybackResolution::available(sourceSize.height())) add(h, QStringLiteral("%1p").arg(h));
    }
    m_sourceResolutionLabel = PlaybackResolution::sourceLabel(sourceSize);
    m_resBtn->setText(m_playbackHeight ? PlaybackResolution::stepLabel(m_playbackHeight) : m_sourceResolutionLabel);
    const QString tip = sourceSize.isEmpty()
        ? L("Playback resolution", "재생 해상도")
        : L("Playback resolution (source %1x%2)", "재생 해상도 (원본 %1x%2)").arg(sourceSize.width()).arg(sourceSize.height());
    m_resBtn->setToolTip(tip);
    // A source switch can reset the selection; keep the renderer in sync with the control.
    if (m_view) m_view->setPlaybackResolution(m_playbackHeight);
}

void MainWindow::setPlaybackResolution(int height)
{
    m_playbackHeight = std::max(0, height);
    if (m_view) m_view->setPlaybackResolution(m_playbackHeight);
    if (!m_resMenu) return;
    for (QAction* a : m_resMenu->actions())
        a->setChecked(a->data().toInt() == m_playbackHeight);
    if (m_resBtn)
        m_resBtn->setText(m_playbackHeight ? PlaybackResolution::stepLabel(m_playbackHeight) : m_sourceResolutionLabel);
}

QSize MainWindow::currentSourceMediaSize()
{
    const Loc loc = locate(m_current);
    if (!loc || !loc.server) return {};
    const MediaInfo& info = loc.server->info();
    if (info.width <= 0 || info.height <= 0) return {};
    return QSize(info.width, info.height);
}

QAction* MainWindow::addCommand(QMenu* menu, const QString& text, const QKeySequence& key, std::function<void()> slot)
{
    QAction* a = menu ? menu->addAction(text) : new QAction(text, this);
    const QString defaultKey = key.toString(QKeySequence::PortableText);
    QString id = !defaultKey.isEmpty() ? defaultKey : QStringLiteral("command-%1").arg(m_hotkeys.size());
    if (m_hotkeys.contains(id)) {
        // Two commands must never share one default key; keep the first binding.
        qWarning().noquote() << "Shortcut" << defaultKey << "is already used by" << m_hotkeys[id]->text();
        id = QStringLiteral("command-%1").arg(m_hotkeys.size());
    }
    a->setObjectName("command/" + id);
    a->setProperty("defaultShortcut", id.startsWith(QLatin1String("command-")) ? QString() : defaultKey);
    a->setProperty("commandLabel", text.isEmpty() ? L("Alternate: %1", "보조: %1").arg(defaultKey) : text);
    a->setProperty("commandMenu", menu ? menu->title() : QString());
    HotkeyManager::assign(a, QKeySequence(QSettings().value("hotkeys/" + id, a->property("defaultShortcut").toString()).toString(), QKeySequence::PortableText));
    m_hotkeys[id] = a;
    a->setShortcutContext(Qt::WindowShortcut);
    addAction(a);
    connect(a, &QAction::triggered, this, [slot = std::move(slot)] { slot(); });
    return a;
}

void MainWindow::buildMenus()
{
    auto add = [this](QMenu* menu, const QString& text, const QKeySequence& key, auto slot) {
        return addCommand(menu, text, key, std::function<void()>(slot));
    };

    QMenu* file = menuBar()->addMenu(L("File", "파일"));
    add(file, L("New Project", "새 프로젝트"), QKeySequence::New, [this] { newProject(); });
    add(file, L("Open Project...", "프로젝트 열기..."), QKeySequence(Qt::CTRL | Qt::Key_O), [this] { openProjectDialog(); });
    add(file, L("Import Media...", "미디어 가져오기..."), QKeySequence(Qt::CTRL | Qt::Key_I), [this] { importDialog(); });
    add(file, L("Import Folder...", "폴더 가져오기..."), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_I), [this] { importFolderDialog(); });
#ifndef CHARONOS_LITE
    add(file, L("Video Downloader...", "비디오 다운로더..."), QKeySequence(), [this] {
        VideoDownloaderDialog dialog(this);
        connect(&dialog, &VideoDownloaderDialog::downloaded, this, [this, &dialog](const QString& path) {
            dialog.setSourceImportResult(!importPaths({path}, false).isEmpty());
        });
        dialog.exec();
    });
#endif
    add(nullptr, L("New Project (2D Animation)", "새 프로젝트 (2D 애니메이션)"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_N), [this] { newCanvasDialog(); });
    file->addSeparator();
    add(file, L("Save", "저장"), QKeySequence::Save, [this] { saveProject(false); });
    add(file, L("Save As...", "다른 이름으로 저장..."), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S), [this] { saveProject(true); });
    file->addSeparator();
    add(file, L("Export...", "내보내기..."), QKeySequence(Qt::CTRL | Qt::Key_E), [this] { exportDialog(); });
    add(file, L("Export Frame...", "현재 프레임 저장..."), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E), [this] { exportCurrentFrame(); });
    file->addSeparator();
    add(file, L("Exit", "종료"), QKeySequence(Qt::ALT | Qt::Key_F4), [this] { close(); });

    QMenu* edit = menuBar()->addMenu(L("Edit", "편집"));
    add(edit, L("Undo", "실행 취소"), QKeySequence::Undo, [this] { undo(); });
    add(edit, L("Redo", "다시 실행"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z), [this] { redo(); });
    add(nullptr, QString(), QKeySequence(Qt::CTRL | Qt::Key_Y), [this] { redo(); });
    edit->addSeparator();
    add(edit, L("Select All", "모두 선택"), QKeySequence::SelectAll, [this] {
        setTool(Tool::Select);
        m_view->selectAll();
    });
    add(edit, L("Copy", "복사"), QKeySequence::Copy, [this] { copySelection(); });
    add(edit, L("Paste", "붙여넣기"), QKeySequence::Paste, [this] { pasteClipboard(); });
    add(edit, L("Import Image...", "이미지 가져오기..."), QKeySequence(), [this] { importImage(); });
    add(edit, L("Join to Selected Track", "선택한 트래킹 마커에 결합"), QKeySequence(Qt::CTRL | Qt::Key_J), [this] { joinSelectionToTrack(); });
    add(edit, L("Detach from Track", "트래킹 결합 해제"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_J), [this] { joinSelectionToTrack(true); });
    add(edit, L("Delete", "삭제"), QKeySequence(Qt::Key_Delete), [this] { deleteContextual(); });
    add(edit, L("Clear Frame", "현재 프레임 비우기"), QKeySequence(), [this] { clearCurrentFrame(); });
    add(nullptr, QString(), QKeySequence(Qt::Key_Backspace), [this] { deleteContextual(); });
    add(nullptr, QString(), QKeySequence(Qt::Key_Escape), [this] {
        if (m_trackJob) {
            m_trackJob->cancel = true;
            return;
        }
        // Escape cancels a freshly inserted, still-unconfirmed image.
        if (cancelImageInsert()) return;
        m_view->clearSelection();
        if (!m_selectedTrackId.isEmpty()) {
            m_selectedTrackId.clear();
            refreshAnnotations();
        }
    });
    add(nullptr, QString(), QKeySequence(Qt::Key_Return), [this] { confirmImageInsert(); });
    add(nullptr, QString(), QKeySequence(Qt::Key_Enter), [this] { confirmImageInsert(); });
    edit->addSeparator();
    m_splitAction = add(edit, L("Split Clips at Playhead", "재생 위치에서 클립 자르기"), QKeySequence(Qt::CTRL | Qt::Key_B), [this] { splitAtPlayhead(); });
    m_splitAction->setIcon(Icons::icon("split"));
    add(edit, L("Add / Edit Frame Note...", "프레임 메모 추가 / 편집..."), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N), [this] { writeCurrentFrameNote(false); });
    add(edit, L("View Frame Note", "프레임 메모 보기"), QKeySequence(), [this] { viewCurrentFrameNote(); });
    edit->addSeparator();
    add(edit, L("Clear Frame", "현재 프레임 비우기"), QKeySequence(Qt::SHIFT | Qt::Key_Delete), [this] {
        if (timelineHasFocus()) m_editor->deleteSelection(!m_editor->ripple());
        else clearCurrentFrame();
    });
    add(edit, L("Clear Clip Annotations", "클립 주석 모두 삭제"), QKeySequence(), [this] { clearAllInClip(); });
    edit->addSeparator();
    QAction* cont = edit->addAction(L("Continue Previous Drawing", "이전 주석에 이어 그리기"));
    cont->setCheckable(true);
    cont->setChecked(m_continueDrawing);
    connect(cont, &QAction::toggled, this, [this](bool on) {
        m_continueDrawing = on;
        QSettings().setValue("continueDrawing", on);
    });
    QMenu* tools = edit->addMenu(L("Tools", "도구"));
    const QList<std::tuple<Tool, QString, Qt::Key>> list = {
        { Tool::Select, L("Select", "선택"), Qt::Key_V },   { Tool::Pencil, L("Pencil", "펜슬"), Qt::Key_P },
        { Tool::Pen, L("Pen", "펜"), Qt::Key_N }, { Tool::Highlighter, L("Highlighter", "형광펜"), Qt::Key_B },
        { Tool::Eraser, L("Eraser", "지우개"), Qt::Key_E }, { Tool::Text, L("Text", "텍스트"), Qt::Key_T },
        { Tool::Arrow, L("Arrow", "화살표"), Qt::Key_A },  { Tool::Line, L("Line", "직선"), Qt::Key_L },
        { Tool::Rect, L("Rectangle", "사각형"), Qt::Key_R },   { Tool::Circle, L("Ellipse", "원"), Qt::Key_C },
        { Tool::Track, L("Tracker", "트래커"), Qt::Key_M },
    };
    for (const auto& [tool, name, key] : list) {
        const Tool t = tool;
        QAction* act = add(tools, name, QKeySequence(key), [this, t] { setTool(t); });
        if (t == Tool::Track) m_trackerToolAction = act;
    }

    QAction* pluginsAction = add(edit, L("Plugins...", "플러그인..."), QKeySequence(), [this] { showPluginManager(); });
    pluginsAction->setObjectName(QStringLiteral("command/Plugins"));

    QMenu* play = menuBar()->addMenu(L("Playback", "재생"));
    add(play, L("Play / Pause", "재생 / 정지"), QKeySequence(Qt::Key_Space), [this] {
        togglePlay();
    });
    add(play, L("Stepped Playback (Bookmarks Only)", "단계 재생 (북마크만)"), QKeySequence(Qt::CTRL | Qt::Key_Space), [this] { togglePlay(true); });
    QMenu* onNs = play->addMenu(Icons::icon("steps"), L("Play on 2s / 3s / 4s", "2s / 3s / 4s로 재생"));
    add(onNs, L("Play on 2s", "2프레임씩 (2s)"), QKeySequence(Qt::ALT | Qt::Key_2), [this] { playOnNs(2); });
    add(onNs, L("Play on 3s", "3프레임씩 (3s)"), QKeySequence(Qt::ALT | Qt::Key_3), [this] { playOnNs(3); });
    add(onNs, L("Play on 4s", "4프레임씩 (4s)"), QKeySequence(Qt::ALT | Qt::Key_4), [this] { playOnNs(4); });
    QMenu* speed = play->addMenu(L("Playback Speed", "재생 속도"));
    for (double factor : { 0.25, 0.5, 1.0, 1.5, 2.0 }) {
        speed->addAction(QStringLiteral("%1×").arg(factor), this, [this, factor] {
            const MediaInfo* info = currentInfo();
            const double native = info ? info->fps : viewFps();
            setViewFps(std::clamp(native * factor, 1.0, 240.0));
            showToast(L("Playback %1× · %2 fps", "재생 %1배 · %2 fps").arg(factor).arg(viewFps(), 0, 'f', 2));
        });
    }
    add(play, L("Next Frame", "다음 프레임"), QKeySequence(Qt::Key_Right), [this] { step(1); });
    add(play, L("Previous Frame", "이전 프레임"), QKeySequence(Qt::Key_Left), [this] { step(-1); });
    add(play, L("Forward 10 Frames", "10프레임 앞으로"), QKeySequence(Qt::SHIFT | Qt::Key_Right), [this] { step(10); });
    add(play, L("Back 10 Frames", "10프레임 뒤로"), QKeySequence(Qt::SHIFT | Qt::Key_Left), [this] { step(-10); });
    add(play, L("First Frame", "처음으로"), QKeySequence(Qt::Key_Home), [this] { stopPlayback(); goToFrame(playRange().first); });
    add(play, L("Last Frame", "끝으로"), QKeySequence(Qt::Key_End), [this] { stopPlayback(); goToFrame(playRange().second); });
    // 1.1: edit points of every visible track (clip starts and ends), like an editing program.
    add(play, L("Next Clip / Edit", "다음 클립 / 편집점"), QKeySequence(Qt::Key_Down), [this] { jumpEditPoint(1); });
    add(play, L("Previous Clip / Edit", "이전 클립 / 편집점"), QKeySequence(Qt::Key_Up), [this] { jumpEditPoint(-1); });
    play->addSeparator();
    add(play, L("Set In", "In 지점"), QKeySequence(Qt::Key_I), [this] { setLoopIn(); });
    add(play, L("Set Out", "Out 지점"), QKeySequence(Qt::Key_O), [this] { setLoopOut(); });
    add(play, L("Clear In/Out", "In/Out 지우기"), QKeySequence(Qt::ALT | Qt::Key_X), [this] { clearLoop(); });
    add(play, L("Loop In/Out", "In/Out 반복"), QKeySequence(Qt::CTRL | Qt::Key_L), [this] { toggleLoop(); });
    play->addSeparator();
    m_realtimeAction = play->addAction(L("Skip Frames to Keep Up", "프레임 건너뛰기"));
    m_realtimeAction->setCheckable(true);
    m_realtimeAction->setChecked(m_realtime);
    connect(m_realtimeAction, &QAction::toggled, this, [this](bool on) {
        m_realtime = on;
        QSettings().setValue("realtimePlayback", on);
    });
    play->addAction(L("Playback FPS...", "재생 FPS..."), this, [this] {
        bool ok = false;
        const double fps = QInputDialog::getDouble(this, L("Playback FPS", "재생 FPS"), L("Frames per second", "초당 프레임"), viewFps(), 1, 240, 3, &ok);
        if (ok) setViewFps(fps);
    });

    buildTimelineMenu();
    QMenu* audio = menuBar()->addMenu(L("Audio", "오디오"));
    {
        QSettings s;
        m_scrubAudio = s.value("audio/scrub", true).toBool();
        const QString ca = s.value("audio/compare", "auto").toString();
        m_compareAudio = ca == "a" ? CompareAudio::A : ca == "b" ? CompareAudio::B
                        : ca == "both" ? CompareAudio::Both : CompareAudio::Auto;
    }
    QAction* mute = add(audio, L("Mute", "소리 끄기"), QKeySequence(Qt::CTRL | Qt::Key_M), [this] { setMuted(!m_muted); });
    connect(audio, &QMenu::aboutToShow, mute, [this, mute] { mute->setText(m_muted ? L("Unmute", "소리 켜기") : L("Mute", "소리 끄기")); });
    add(audio, L("Volume Up", "볼륨 올리기"), QKeySequence(Qt::CTRL | Qt::Key_Up), [this] { setVolume(m_volume + 0.1); });
    add(audio, L("Volume Down", "볼륨 내리기"), QKeySequence(Qt::CTRL | Qt::Key_Down), [this] { setVolume(m_volume - 0.1); });
    audio->addSeparator();
    QAction* scrub = audio->addAction(L("Scrub Audio", "스크럽 오디오"));
    scrub->setCheckable(true);
    scrub->setChecked(m_scrubAudio);
    connect(scrub, &QAction::toggled, this, [this](bool on) {
        m_scrubAudio = on;
        QSettings().setValue("audio/scrub", on);
    });
    m_audioOffsetMs = QSettings().value("audio/offsetMs", 0).toInt();
    audio->addAction(L("Audio Offset...", "오디오 오프셋..."), this, [this] {
        bool ok = false;
        const int ms = QInputDialog::getInt(this, L("Audio Offset", "오디오 오프셋"), L("Milliseconds", "밀리초"), m_audioOffsetMs, -500, 500, 5, &ok);
        if (!ok) return;
        m_audioOffsetMs = ms;
        QSettings().setValue("audio/offsetMs", ms);
        showToast(L("Audio offset %1 ms", "오디오 오프셋 %1 ms").arg(ms));
    });
    QMenu* cmpAudio = audio->addMenu(L("Compare Audio", "비교 오디오"));
    auto* cmpAudioGroup = new QActionGroup(cmpAudio);
    const std::pair<CompareAudio, QString> cmpAudioModes[] = {
        { CompareAudio::Auto, L("Auto", "자동") }, { CompareAudio::A, QStringLiteral("A") },
        { CompareAudio::B, QStringLiteral("B") }, { CompareAudio::Both, L("Both", "둘 다") } };
    for (const auto& [mode, label] : cmpAudioModes) {
        QAction* act = cmpAudio->addAction(label);
        act->setCheckable(true);
        act->setChecked(m_compareAudio == mode);
        cmpAudioGroup->addAction(act);
        connect(act, &QAction::triggered, this, [this, mode = mode] {
            m_compareAudio = mode;
            QSettings().setValue("audio/compare", mode == CompareAudio::A ? "a" : mode == CompareAudio::B ? "b"
                                                        : mode == CompareAudio::Both ? "both" : "auto");
            if (m_playing) syncAudio(true);
            refreshWaveform();
        });
    }
    if (!m_audio.available()) {
        audio->addSeparator();
        audio->addAction(L("No audio output device", "오디오 출력 장치 없음"))->setEnabled(false);
    }

    QMenu* video = menuBar()->addMenu(L("Video", "비디오"));
    add(video, L("Fit to View", "화면에 맞추기"), QKeySequence(Qt::Key_F), [this] {
        if (isViewport3dActive() && m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->frameSelection();
        else m_view->fitToView();
    });
    add(video, L("Actual Size", "실제 크기"), QKeySequence(Qt::CTRL | Qt::Key_1), [this] { m_view->setZoom(1.0); });
    video->addSeparator();
    QMenu* channels = video->addMenu(L("Color Channels", "색상 채널"));
    auto* channelGroup = new QActionGroup(channels);
    const std::pair<ColorChannel, QString> channelModes[] = {
        {ColorChannel::RGB, L("RGB (All)", "RGB (전체)")},
        {ColorChannel::Red, L("Red Only", "Red만 보기")},
        {ColorChannel::Green, L("Green Only", "Green만 보기")},
        {ColorChannel::Blue, L("Blue Only", "Blue만 보기")}
    };
    for (const auto& [mode, label] : channelModes) {
        QAction* action = channels->addAction(label);
        action->setObjectName(QStringLiteral("ColorChannel%1").arg(int(mode)));
        action->setCheckable(true);
        action->setChecked(m_view->colorChannel() == mode);
        channelGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, mode] { m_view->setColorChannel(mode); });
    }
    m_gridAction = add(video, L("Grid", "그리드"), QKeySequence(Qt::Key_G), [this] { m_view->setShowGrid(m_gridAction->isChecked()); });
    m_gridAction->setCheckable(true);
    QAction* showNotes = add(video, L("Show Annotations", "주석 표시"), QKeySequence(Qt::Key_H), [] {});
    showNotes->setCheckable(true);
    showNotes->setChecked(true);
    connect(showNotes, &QAction::toggled, m_view, &Viewport::setShowAnnotations);
    if (m_viewport3d && m_viewport3d->canvas())
        connect(showNotes, &QAction::toggled, m_viewport3d->canvas(), &Viewport3DCanvas::setShowAnnotations);
    // Checkable so the menu shows a check mark while onion skin is on; setOnion() keeps it in sync
    // with the toolbar button, Shift+O, the viewer menu, settings and MCP.
    m_onionAction = add(video, L("Onion Skin", "어니언 스킨"), QKeySequence(Qt::SHIFT | Qt::Key_O), [this] { setOnion(!m_onion); });
    m_onionAction->setCheckable(true);
    m_onionAction->setChecked(m_onion);
    video->addAction(L("Onion Skin Settings...", "어니언 스킨 설정..."), this, [this] {
        m_onionMenu->exec(m_onionBtn->isVisible() ? m_onionBtn->mapToGlobal(QPoint(m_onionBtn->width() + 4, 0))
                                                  : m_view->mapToGlobal(QPoint(40, 40)));
    });
    video->addSeparator();
    m_flipAction = add(video, L("Mirror (Flip Horizontal)", "좌우 반전 (미러)"), QKeySequence(Qt::SHIFT | Qt::Key_F), [this] {
        setFlip(m_flipAction->isChecked());
    });
    m_flipAction->setCheckable(true);
    m_flipAction->setIcon(Icons::icon("flip"));
    m_hudAction = add(video, L("Frame Counter Overlay", "프레임 카운터 표시"), QKeySequence(Qt::SHIFT | Qt::Key_H), [this] {
        m_view->setShowHud(m_hudAction->isChecked());
        QSettings().setValue("view/hud", m_hudAction->isChecked());
        updateHud();
    });
    m_hudAction->setCheckable(true);
    m_hudAction->setIcon(Icons::icon("hud"));
    m_hudAction->setChecked(QSettings().value("view/hud", false).toBool());
    m_view->setShowHud(m_hudAction->isChecked());
    video->addSeparator();
    QMenu* cmp = video->addMenu(Icons::icon("compare"), L("Compare", "비교"));
    add(cmp, L("Off", "끄기"), QKeySequence(Qt::SHIFT | Qt::Key_0), [this] { setCompareMode(CompareMode::Off); });
    add(cmp, L("Wipe", "와이프"), QKeySequence(Qt::SHIFT | Qt::Key_1), [this] { setCompareMode(CompareMode::Wipe); });
    add(cmp, L("Side by Side", "좌우"), QKeySequence(Qt::SHIFT | Qt::Key_2), [this] { setCompareMode(CompareMode::SideBySide); });
    add(cmp, L("Top / Bottom", "위아래"), QKeySequence(Qt::SHIFT | Qt::Key_3), [this] { setCompareMode(CompareMode::TopBottom); });
    add(cmp, L("Blend", "겹쳐 보기"), QKeySequence(Qt::SHIFT | Qt::Key_4), [this] { setCompareMode(CompareMode::Blend); });
    add(cmp, L("4-Up Grid", "4분할"), QKeySequence(Qt::SHIFT | Qt::Key_5), [this] { setCompareMode(CompareMode::Grid); });
    cmp->addSeparator();
    add(cmp, L("Swap A / B", "A / B 바꾸기"), QKeySequence(Qt::Key_Tab), [this] { swapCompare(); });
    QAction* annotateB = add(cmp, L("Annotate B", "B에 주석"), QKeySequence(Qt::SHIFT | Qt::Key_Tab), [this] {
        if (m_compareMode == CompareMode::Off) return;
        m_view->setActiveSide(m_view->activeSide() == 1 ? 0 : 1);
        showToast(m_view->activeSide() == 1 ? L("Editing B", "B 편집") : L("Editing A", "A 편집"));
    });
    annotateB->setCheckable(true);
    connect(cmp, &QMenu::aboutToShow, annotateB, [this, annotateB] {
        annotateB->setChecked(m_view->activeSide() == 1);
        annotateB->setEnabled(m_compareMode != CompareMode::Off);
    });
    cmp->addSeparator();
    m_compareByTime = QSettings().value("compare/byTime", true).toBool();
    QAction* byTime = cmp->addAction(L("Sync B by Time", "B를 시간으로 맞추기"));
    byTime->setCheckable(true);
    byTime->setChecked(m_compareByTime);
    connect(byTime, &QAction::toggled, this, &MainWindow::setCompareByTime);
    connect(cmp, &QMenu::aboutToShow, byTime, [this, byTime] {
        const QSignalBlocker block(byTime);
        byTime->setChecked(m_compareByTime);
    });
    add(cmp, L("B Offset +1 Frame", "B 오프셋 +1 프레임"), QKeySequence(Qt::ALT | Qt::Key_BracketRight), [this] { setCompareOffset(m_compareOffset + 1); });
    add(cmp, L("B Offset -1 Frame", "B 오프셋 -1 프레임"), QKeySequence(Qt::ALT | Qt::Key_BracketLeft), [this] { setCompareOffset(m_compareOffset - 1); });
    cmp->addAction(L("Reset B Offset", "B 오프셋 초기화"), this, [this] { setCompareOffset(0); });

    // 1.2.9 stage 4: fx (adjustments and layer styles) has its own menu, right of Video.
    QMenu* fxTop = menuBar()->addMenu(QStringLiteral("fx"));
    fxTop->setObjectName("FxMenu");
    buildFxTopMenu(fxTop);  // never empty (some platforms skip aboutToShow on empty menus)
    connect(fxTop, &QMenu::aboutToShow, this, [this, fxTop] { buildFxTopMenu(fxTop); });
    buildGridMenu();
    buildFilterMenu();
    QMenu* marks = menuBar()->addMenu(L("Bookmarks", "북마크"));
    add(marks, L("Toggle Bookmark", "북마크 추가 / 삭제"), QKeySequence(Qt::Key_K), [this] { toggleBookmark(); });
    add(marks, L("Next Bookmark", "다음 북마크"), QKeySequence(Qt::CTRL | Qt::Key_Right), [this] { jumpBookmark(1); });
    add(marks, L("Previous Bookmark", "이전 북마크"), QKeySequence(Qt::CTRL | Qt::Key_Left), [this] { jumpBookmark(-1); });
    add(marks, L("Next Annotated Frame", "다음 주석 프레임"), QKeySequence(Qt::Key_Period), [this] {
        const QVector<qint64> frames = annotatedGlobals();
        auto it = std::upper_bound(frames.begin(), frames.end(), m_current);
        if (it != frames.end()) goToFrame(*it);
    });
    add(marks, L("Previous Annotated Frame", "이전 주석 프레임"), QKeySequence(Qt::Key_Comma), [this] {
        const QVector<qint64> frames = annotatedGlobals();
        auto it = std::lower_bound(frames.begin(), frames.end(), m_current);
        if (it != frames.begin()) goToFrame(*std::prev(it));
    });
    marks->addSeparator();
    add(marks, L("Next Edit Key", "다음 편집 키"), QKeySequence(Qt::SHIFT | Qt::Key_Period), [this] { jumpReviewKey(1); });
    add(marks, L("Previous Edit Key", "이전 편집 키"), QKeySequence(Qt::SHIFT | Qt::Key_Comma), [this] { jumpReviewKey(-1); });
    add(marks, L("Loop Current Review Range", "현재 주석 / 편집 구간 반복"), QKeySequence(), [this] { loopReviewRange(m_current); });
    marks->addSeparator();
    QMenu* listMenu = marks->addMenu(L("All Bookmarks", "모든 북마크"));
    connect(listMenu, &QMenu::aboutToShow, this, [this, listMenu] {
        listMenu->clear();
        for (const Sequence::Segment& s : m_seq.segments) {
            const Source* src = m_project.find(s.sourceId);
            if (!src) continue;
            for (int f : src->bookmarkFrames()) {
                const int64_t g = Sequence::globalIn(s, f);
                if (g < 0) continue;
                listMenu->addAction(QStringLiteral("%1   %2").arg(g, 5).arg(src->displayName()), this, [this, g] { goToFrame(g); });
            }
        }
        if (listMenu->isEmpty()) listMenu->addAction(L("No bookmarks", "북마크 없음"))->setEnabled(false);
    });

    QMenu* trackMenu = menuBar()->addMenu(L("Tracking", "트래킹"));
    trackMenu->setObjectName(QStringLiteral("TrackingMenu"));
    m_trackMenu = trackMenu;
    buildTrackingManager();
    trackMenu->addAction(m_trackingManager->toggleViewAction());
    trackMenu->addSeparator();
    add(trackMenu, L("Tracker Tool", "트래커 도구"), QKeySequence(), [this] { setTool(Tool::Track); });
    add(trackMenu, L("Track Forward", "앞으로 추적"), QKeySequence(Qt::CTRL | Qt::Key_T), [this] { startTracking(1); });
    add(trackMenu, L("Track Backward", "뒤로 추적"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_T), [this] { startTracking(-1); });
    add(trackMenu, L("Stop Tracking  Esc", "추적 멈추기  Esc"), QKeySequence(), [this] {
        if (m_trackJob) m_trackJob->cancel = true;
    });
    trackMenu->addSeparator();
    add(trackMenu, L("Delete Selected Track", "선택한 트랙 삭제"), QKeySequence(), [this] { deleteTrack(m_selectedTrackId); });
    add(trackMenu, L("Delete All Tracks in Clip", "클립 트랙 모두 삭제"), QKeySequence(), [this] {
        const Loc loc = locate(m_current);
        if (!loc || loc.source->tracks.isEmpty()) return;
        if (QMessageBox::question(this, L("Delete Track", "트랙 삭제"), L("Delete all %1 tracks in this clip?", "이 클립의 트랙 %1개를 모두 삭제할까요?").arg(loc.source->tracks.size())) != QMessageBox::Yes)
            return;
        const QStringList ids = [&] { QStringList l; for (const Track& t : loc.source->tracks) l << t.id; return l; }();
        for (const QString& id : ids) deleteTrack(id);
    });
    trackMenu->addSeparator();
    {
        QSettings s;
        m_trailTail = s.value("trail/tail", true).toBool();
        m_trailSeconds = s.value("trail/seconds", 5.0).toDouble();
    }
    auto* trailGroup = new QActionGroup(trackMenu);
    QAction* trailAll = trackMenu->addAction(L("Trail: Full Path", "커브: 전체 경로"));
    trailAll->setCheckable(true);
    trailAll->setChecked(!m_trailTail);
    trailGroup->addAction(trailAll);
    connect(trailAll, &QAction::triggered, this, [this] {
        m_trailTail = false;
        QSettings().setValue("trail/tail", false);
        refreshAnnotations();
    });
    QMenu* tailMenu = trackMenu->addMenu(L("Trail: Recent Path", "커브: 지나간 경로"));
    auto* secondsGroup = new QActionGroup(tailMenu);
    for (double sec : { 1.0, 2.0, 3.0, 5.0, 10.0 }) {
        QAction* a = tailMenu->addAction(L("%1 s", "%1초").arg(sec));
        a->setCheckable(true);
        a->setChecked(m_trailTail && std::abs(sec - m_trailSeconds) < 0.01);
        secondsGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, sec, trailAll] {
            m_trailTail = true;
            m_trailSeconds = sec;
            trailAll->setChecked(false);
            QSettings s;
            s.setValue("trail/tail", true);
            s.setValue("trail/seconds", sec);
            refreshAnnotations();
        });
    }
    connect(trailAll, &QAction::triggered, this, [secondsGroup] {
        for (QAction* a : secondsGroup->actions()) a->setChecked(false);
    });
    add(trackMenu, L("Toggle Trail Mode", "커브 표시 방식 바꾸기"), QKeySequence(Qt::SHIFT | Qt::Key_M), [this, trailAll, secondsGroup] {
        m_trailTail = !m_trailTail;
        trailAll->setChecked(!m_trailTail);
        for (QAction* a : secondsGroup->actions())
            a->setChecked(m_trailTail && a->text().startsWith(QString::number(m_trailSeconds)));
        QSettings().setValue("trail/tail", m_trailTail);
        refreshAnnotations();
        showToast(m_trailTail ? L("Trail: last %1 s", "커브: 지나간 %1초").arg(m_trailSeconds) : L("Trail: full path", "커브: 전체 경로"), 1600);
    });
    QAction* numbers = trackMenu->addAction(L("Frame Numbers", "프레임 번호"));
    numbers->setCheckable(true);
    connect(numbers, &QAction::toggled, this, [this](bool on) {
        m_trackNumbers = on;
        refreshAnnotations();
    });
    trackMenu->addAction(m_showTracksAction);

    QAction* settings = add(edit, L("Settings...", "설정..."), QKeySequence(Qt::CTRL | Qt::Key_Comma), [this] { showSettingsDialog(); });
    settings->setIcon(Icons::icon("settings"));

    QMenu* toolsMenu = menuBar()->addMenu(L("Tools", "도구"));
    add(toolsMenu, L("Console", "콘솔"), QKeySequence(Qt::CTRL | Qt::Key_QuoteLeft), [this] {
        m_console->setVisible(!m_console->isVisible());
    });
#ifndef CHARONOS_LITE
    QMenu* ai = toolsMenu->addMenu(Icons::icon("ai"), L("AI Assistant (CHARONOS MCP)", "AI 어시스턴트 (CHARONOS MCP)"));
    ai->addAction(L("Copy MCP Setup Command (Any Agent)", "MCP 설정 명령 복사 (모든 에이전트)"), this, [this] {
        QApplication::clipboard()->setText(McpServer::setupCommand());
        showToast(L("Copied · use it as the stdio server command in any MCP client",
                    "복사됨 · 모든 MCP 클라이언트의 stdio 서버 명령으로 사용하세요"));
    });
    ai->addAction(L("Copy MCP Config (JSON)", "MCP 설정 복사 (JSON)"), this, [this] {
        QApplication::clipboard()->setText(McpServer::configJson());
        showToast(L("Copied MCP server config", "MCP 서버 설정을 복사했습니다"));
    });
    ai->addAction(L("About AI Integration...", "AI 연동 안내..."), this, [this] {
        QMessageBox box(this);
        box.setWindowTitle(L("AI Assistant (CHARONOS MCP)", "AI 어시스턴트 (CHARONOS MCP)"));
        box.setTextFormat(Qt::RichText);
        box.setText(McpServer::aboutHtml(m_mcp && m_mcp->isListening()));
        box.exec();
    });
#endif
    toolsMenu->addSeparator();
    toolsMenu->addAction(L("Clear Cache", "캐시 비우기"), this, [this] {
        m_media.clearCache();
        m_shownKey.clear();
        goToFrame(m_current);
        showToast(L("Cache cleared", "캐시를 비웠습니다"));
    });

    if (!Platform::isAndroid()) {
        m_mayaMenu = menuBar()->addMenu(L("Maya", "Maya"));
        m_mayaMenu->setObjectName(QStringLiteral("Menu/Maya"));

        m_mayaReceiveAction = m_mayaMenu->addAction(L("Maya Playblast Receive (127.0.0.1:47285)",
                                                      "Maya Playblast 수신 (127.0.0.1:47285)"));
        m_mayaReceiveAction->setObjectName(QStringLiteral("Maya/PlayblastReceive"));
        m_mayaReceiveAction->setCheckable(true);
        m_mayaReceiveAction->setChecked(isMayaReceiveEnabled());
        connect(m_mayaReceiveAction, &QAction::triggered, this, [this](bool on) {
            setMayaReceiveEnabled(on, true);
        });
        // The Maya side ships next to CHARONOS (tools/maya): a plug-in for Maya's Plug-in Manager
        // that adds CHARONOS > Send to CHARONOS (USD) (one click: export, then open it in the 3D view).
        m_mayaMenu->addAction(L("Open Maya Plug-in Folder", "Maya 플러그인 폴더 열기"), this, [] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(mayaToolsDir()));
        })->setObjectName(QStringLiteral("Maya/OpenPluginFolder"));
        m_mayaMenu->addAction(L("Copy Maya Plug-in Setup Script", "Maya 플러그인 설치 스크립트 복사"), this, [this] {
            QApplication::clipboard()->setText(mayaSetupSnippet());
            showToast(L("Copied · paste it into Maya's Script Editor (Python tab) and run it once",
                        "복사됨 · Maya Script Editor(Python 탭)에 붙여 넣고 한 번 실행하세요"), 4000);
        })->setObjectName(QStringLiteral("Maya/CopySetupScript"));

        // Hidden until the official Maya plugin (org.charonos.maya) is enabled in Edit -> Plugins.
        m_mayaMenu->menuAction()->setVisible(false);
    }

    buildWindowMenu();

    QMenu* help = menuBar()->addMenu(L("Help", "도움말"));
    add(help, L("Keyboard Shortcuts", "단축키"), QKeySequence(Qt::Key_F1), [this] { showShortcuts(); })->setIcon(Icons::icon("keyboard"));
    help->addAction(Icons::icon("help"), L("User Guide (English)", "사용 설명서 (영문)"), this, [this] { openUserGuide(); });
    help->addSeparator();
    help->addAction(L("Check for Updates...", "업데이트 확인..."), this, [this] { m_updates->check(true); })->setObjectName("CheckForUpdates");
    QAction* downloadCharonos = help->addAction(L("Download CHARONOS", "CHARONOS 다운로드"), this, [] {
        Platform::openExternal(Edition::downloadPage());
    });
    downloadCharonos->setObjectName(QStringLiteral("DownloadCharonos"));
    downloadCharonos->setData(Edition::downloadPage());
    for (QAction* a : menuBar()->actions())
        if (a->menu()) m_topMenus << a->menu();
    help->addSeparator();
    help->addAction(L("About %1", "%1 정보").arg(Edition::productName()), this, [this] {
        const bool nvdec = VideoDecoder::hardwareAvailable();
        QString ai = Edition::lite ? QStringLiteral("Lite edition (no timeline editor / motion graph / AI)") : QString();
#ifndef CHARONOS_LITE
        ai = QStringLiteral("AI: CHARONOS MCP server %1").arg(m_mcp && m_mcp->isListening() ? QStringLiteral("on") : QStringLiteral("off"));
#endif
        QMessageBox::about(this, Edition::productName(),
            QStringLiteral("<b>%5 %1</b><br>Reference review and analysis for animators.<br><br>"
                           "C++ · Qt %2 · FFmpeg · OpenGL<br>Decoding: %3<br>Viewer: GPU Y'CbCr → RGB<br>%4<br>"
                           "Memory: frame cache up to %6, now %7")
                .arg(QStringLiteral(FRAMEREVIEW_VERSION), QString::fromLatin1(qVersion()),
                     nvdec ? QStringLiteral("NVDEC + CPU") : QStringLiteral("CPU"), ai, Edition::productName(),
                     formatBytes(m_media.cacheBudget()), formatBytes(m_media.cacheUsed())));
    });
}

void MainWindow::showToast(const QString& text, int ms)
{
    qInfo().noquote() << text;
    m_toast->setText(text);
    m_toast->setWordWrap(false);
    m_toast->adjustSize();
    // A narrow viewer (portrait clip, view mode): wrap instead of running past its edges.
    if (const int room = std::max(160, m_view->width() - 24); m_toast->width() > room) {
        m_toast->setWordWrap(true);
        m_toast->resize(room, m_toast->heightForWidth(room));
    }
    // Simple status messages (e.g. "CHARONOS MCP server on") always sit in the center
    // of the viewer so they are noticed regardless of where the pointer is.
    m_toast->move((m_view->width() - m_toast->width()) / 2, (m_view->height() - m_toast->height()) / 2);
    m_toast->show();
    m_toast->raise();
    m_toastTimer.start(ms);
}

// ================================================================== analysis grids

void MainWindow::persistGrid()
{
    if (m_grid) m_grid->save();
    if (m_view) m_view->update();
}

void MainWindow::buildGridMenu()
{
    QMenu* grid = menuBar()->addMenu(L("Grid", "그리드"));
    grid->setObjectName(QStringLiteral("GridMenu"));
    struct Entry { GridOverlay::Overlay id; const char* label; };
    const Entry entries[] = {
        {GridOverlay::Thirds,      QT_TRANSLATE_NOOP("MainWindow", "Rule of Thirds")},
        {GridOverlay::CenterCross, QT_TRANSLATE_NOOP("MainWindow", "Center Crosshair")},
        {GridOverlay::Uniform,     QT_TRANSLATE_NOOP("MainWindow", "Uniform Grid")},
        {GridOverlay::Diagonal,    QT_TRANSLATE_NOOP("MainWindow", "Diagonal Grid")},
        {GridOverlay::Golden,      QT_TRANSLATE_NOOP("MainWindow", "Golden Ratio")},
        {GridOverlay::SafeArea,    QT_TRANSLATE_NOOP("MainWindow", "Safe Area")},
        {GridOverlay::Perspective, QT_TRANSLATE_NOOP("MainWindow", "Perspective Grid")},
        {GridOverlay::Horizon,     QT_TRANSLATE_NOOP("MainWindow", "Horizon Line")},
    };
    for (const Entry& e : entries) {
        QAction* a = grid->addAction(tr(e.label));
        a->setObjectName(QStringLiteral("GridOverlay%1").arg(int(e.id)));
        a->setCheckable(true);
        a->setChecked(m_grid->isActive(e.id));
        connect(a, &QAction::toggled, this, [this, e](bool on) {
            m_grid->setActive(e.id, on);
            persistGrid();
        });
    }
    grid->addSeparator();
    grid->addAction(L("Grid Settings...", "그리드 설정..."), this, [this] { gridSettingsDialog(); });
}

void MainWindow::gridSettingsDialog()
{
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("GridSettingsDialog"));
    dlg.setWindowTitle(L("Grid Settings", "그리드 설정"));
    auto* form = new QFormLayout(&dlg);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(10);

    // Opacity (0-100%).
    auto* opacity = new QSlider(Qt::Horizontal);
    opacity->setRange(0, 100);
    opacity->setValue(int(std::lround(m_grid->opacity() * 100)));
    opacity->setFixedWidth(220);
    auto* opacityValue = new QLabel(QStringLiteral("%1%").arg(opacity->value()));
    opacityValue->setObjectName(QStringLiteral("Muted"));
    auto* opacityRow = new QHBoxLayout;
    opacityRow->setContentsMargins(0, 0, 0, 0);
    opacityRow->setSpacing(8);
    opacityRow->addWidget(opacity, 1);
    opacityRow->addWidget(opacityValue);
    form->addRow(L("Opacity", "불투명도"), opacityRow);
    connect(opacity, &QSlider::valueChanged, &dlg, [this, opacityValue](int v) {
        opacityValue->setText(QStringLiteral("%1%").arg(v));
        m_grid->setOpacity(v / 100.0);
        persistGrid();
    });

    // Grid color: hex field + native picker.
    auto* colorEdit = new QLineEdit(m_grid->color().name());
    colorEdit->setObjectName(QStringLiteral("GridColorHex"));
    colorEdit->setMaxLength(7);
    auto* colorPick = new QPushButton(L("Pick...", "선택..."));
    auto* colorPreview = new QLabel;
    colorPreview->setFixedSize(18, 18);
    auto setPreview = [colorPreview](const QColor& c) {
        colorPreview->setStyleSheet(QStringLiteral("background:%1; border:1px solid #555; border-radius:3px;").arg(c.name()));
    };
    setPreview(m_grid->color());
    auto* colorRow = new QHBoxLayout;
    colorRow->setContentsMargins(0, 0, 0, 0);
    colorRow->setSpacing(6);
    colorRow->addWidget(colorPreview);
    colorRow->addWidget(colorEdit, 1);
    colorRow->addWidget(colorPick);
    form->addRow(L("Grid color", "그리드 색상"), colorRow);
    connect(colorPick, &QPushButton::clicked, &dlg, [this, colorEdit, setPreview, &dlg] {
        QColorDialog picker(m_grid->color(), &dlg);
        if (picker.exec() != QDialog::Accepted) return;
        const QColor c = picker.selectedColor();
        if (!c.isValid()) return;
        colorEdit->setText(c.name());
        setPreview(c);
        m_grid->setColor(c);
        persistGrid();
    });
    connect(colorEdit, &QLineEdit::textChanged, &dlg, [this, colorEdit, setPreview](const QString& text) {
        QColor c(text);
        if (!c.isValid() && text.startsWith(QLatin1Char('#')) && text.size() == 7) return;  // partial hex typing
        if (!c.isValid()) return;
        setPreview(c);
        m_grid->setColor(c);
        persistGrid();
    });

    // Line thickness (1.0-4.0 px).
    auto* thickness = new QDoubleSpinBox;
    thickness->setRange(1.0, 4.0);
    thickness->setDecimals(1);
    thickness->setSingleStep(0.5);
    thickness->setSuffix(QStringLiteral(" px"));
    thickness->setValue(m_grid->thickness());
    form->addRow(L("Line thickness", "선 두께"), thickness);
    connect(thickness, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [this](double v) {
        m_grid->setThickness(v);
        persistGrid();
    });

    // Horizon line position, shown when the horizon overlay is active.
    auto* horizon = new QDoubleSpinBox;
    horizon->setRange(0.0, 100.0);
    horizon->setDecimals(1);
    horizon->setSuffix(QStringLiteral(" %"));
    horizon->setValue(m_grid->horizonPosition() * 100.0);
    form->addRow(L("Horizon position", "지평선 위치"), horizon);
    connect(horizon, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [this](double v) {
        m_grid->setHorizonPosition(v / 100.0);
        persistGrid();
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    dlg.exec();
    // Non-modal preview: every change was applied live through persistGrid().
}

// ================================================================== media / project

void MainWindow::importFolderDialog()
{
    const QString folder = QFileDialog::getExistingDirectory(this, L("Import Folder", "폴더 가져오기"), QSettings().value("import/dir").toString());
    if (!folder.isEmpty()) { QSettings().setValue("import/dir", folder); importPaths({folder}); }
}

void MainWindow::addFolder()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, L("New Folder", "새 폴더"), L("Folder name", "폴더 이름"), QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (!m_project.folders.contains(name)) m_project.folders << name;
    for (QTreeWidgetItem* item : m_tree->selectedItems())
        if (auto* source = m_project.find(item->data(0, RoleId).toString())) source->folder = name;
    setDirty(true); refreshProjectTree(); refreshClipList();
}

bool MainWindow::createCanvas(QString name, QSize size, int count, double fps, QColor bg)
{
    stopPlayback();
    Source source;
    source.id = Project::newSourceId();
    source.media.kind = MediaRef::Kind::Canvas;
    source.media.fileName = name.trimmed().isEmpty() ? L("2D Animation", "2D 애니메이션") : name.trimmed();
    source.media.width = size.width(); source.media.height = size.height();
    source.media.canvasColor = bg.isValid() ? bg : Qt::white;
    source.frameCount = count; source.fps = fps;
    if (!openServerFor(source)) return false;
    m_project.sources.append(source);
    appendToTimeline({ source.id });
    refreshProjectTree(); refreshClipList(); setSolo(source.id);
    // setSolo() opens the 2D animation workspace (Easy 2D Animation + Layers); the timeline is
    // left closed and remains available from the Window menu.
    setDirty(true);
    showToast(L("2D animation ready · draw a new key on any frame", "2D 애니메이션 준비 완료 · 원하는 프레임에 새 키를 그리세요"));
    return true;
}

void MainWindow::newCanvasDialog()
{
    showNewProjectDialog(true);
}

// ---------------------------------------------------------------------------- images (2D animation)
//
// Imported pictures are ordinary image annotations: they live in Source::annotations like every
// other object, so Hold/Explicit Only exposure, layers, thumbnails and export all keep working.

QStringList MainWindow::imageNameFilters()
{
    QStringList exts;
    for (const QByteArray& fmt : QImageReader::supportedImageFormats()) {
        const QString suffix = QString::fromLatin1(fmt).trimmed().toLower();
        if (!suffix.isEmpty()) exts << QStringLiteral("*.") + suffix;
    }
    exts.removeDuplicates();
    if (exts.isEmpty()) return { QStringLiteral("Images (*.png *.jpg *.jpeg)") };
    return { L("Images (%1)", "이미지 (%1)").arg(exts.join(QLatin1Char(' '))) };
}

bool MainWindow::isSupportedImage(const QString& path)
{
    // Content check: Qt can read the header and knows a decoder for it.
    QImageReader reader(path);
    if (!reader.canRead()) return false;
    const QSize size = reader.size();
    return size.isValid() && !size.isEmpty();
}

static QString imageToDataUrl(const QImage& img)
{
    // Embedded as a lossless PNG data URL: the project is self-contained, so an imported picture
    // survives the original file being moved, renamed or deleted.
    QByteArray png;
    QBuffer buffer(&png);
    if (!buffer.open(QIODevice::WriteOnly)) return {};
    if (!img.save(&buffer, "PNG")) return {};
    return QString::fromLatin1("data:image/png;base64,") + QString::fromLatin1(png.toBase64());
}

void MainWindow::importImage()
{
    if (m_soloId.isEmpty()) {
        showToast(L("Open a 2D animation canvas first", "먼저 2D 애니메이션 캔버스를 여세요"));
        return;
    }
    const Source* src = m_project.find(m_soloId);
    if (!src || src->media.kind != MediaRef::Kind::Canvas) {
        showToast(L("Images can only be imported in 2D Animation mode", "이미지는 2D 애니메이션 모드에서만 가져올 수 있습니다"));
        return;
    }
    const QString path = QFileDialog::getOpenFileName(this, L("Import Image", "이미지 가져오기"),
                                                     QSettings().value("import/dir").toString(),
                                                     imageNameFilters().join(QStringLiteral(";;")));
    if (path.isEmpty()) return;
    QSettings().setValue("import/dir", QFileInfo(path).absolutePath());
    insertImageFile(path);
}

void MainWindow::insertImageFile(const QString& path)
{
    const EditTarget t = editTarget();
    if (!t) return;
    if (activeLayerLocked()) {
        showToast(L("The active layer is locked — unlock it to insert an image",
                    "현재 레이어가 잠겨 있습니다 — 잠금을 해제하세요"));
        return;
    }
    // The real decode is the validation: extension filters are only a convenience.
    QImageReader reader(path);
    const QImage img = reader.read();
    if (img.isNull()) {
        showToast(L("This file is not a supported image", "지원되지 않는 이미지 파일입니다"));
        return;
    }
    const QSizeF media(t.size);
    if (media.isEmpty()) return;

    // Fit inside the canvas preserving the aspect ratio; never upscale a small source.
    const double k = std::min({1.0, media.width() / img.width(), media.height() / img.height()});
    const double w = img.width() * k, h = img.height() * k;

    const QString lid = activeLayerId();
    if (lid.isEmpty() || !layers::visible(layerSession(), lid) || layers::locked(layerSession(), lid)) {
        showToast(L("The active layer is hidden or locked — select a visible, unlocked layer", "현재 레이어가 숨겨져 있거나 잠겼습니다 — 보이는 잠금 해제 레이어를 선택하세요"));
        return;
    }
    Annotation a;
    a.id = Annotation::newId();
    a.type = QStringLiteral("image");
    a.layerId = lid;
    a.src = imageToDataUrl(img);
    if (a.src.isEmpty()) {
        showToast(L("Could not encode the image", "이미지를 인코딩할 수 없습니다"));
        return;
    }
    a.w = w / media.width();
    a.h = h / media.height();
    a.x = (1.0 - a.w) / 2.0;  // centred inside the canvas
    a.y = (1.0 - a.h) / 2.0;

    const int f = t.frame;
    beginEdit(t.source->id, f);
    t.source->editable(f, m_drawingMode).append(a);
    commitEdit();

    // Select it and show the transform gizmo: the user can move and resize before doing anything
    // else. Escape cancels the insertion (Edit > Escape).
    m_justInsertedImageId = a.id;
    setTool(Tool::Select);
    m_view->setSelection({ a.id });
    showToast(L("Image inserted · drag the handles to resize, Enter to confirm",
                "이미지를 넣었습니다 · 핸들을 드래그해 크기 조절, Enter로 확정"));
}

bool MainWindow::isCanvasSolo() const
{
    if (m_soloId.isEmpty()) return false;
    const Source* s = m_project.find(m_soloId);
    return s && s->media.kind == MediaRef::Kind::Canvas;
}

void MainWindow::confirmImageInsert()
{
    // Enter / Return (or simply doing something else) finishes the placement.
    m_justInsertedImageId.clear();
}

bool MainWindow::cancelImageInsert()
{
    if (m_justInsertedImageId.isEmpty()) return false;
    const QString id = m_justInsertedImageId;
    m_justInsertedImageId.clear();
    const EditTarget t = editTarget();
    if (!t) return false;
    // Remove only the image, leaving every other annotation and the sparse key layout untouched.
    beginEdit(t.source->id, t.frame);
    for (auto it = t.source->annotations.begin(); it != t.source->annotations.end(); ++it)
        it->second.removeIf([&](const Annotation& a) { return a.id == id; });
    commitEdit();
    m_view->clearSelection();
    showToast(L("Image insertion cancelled", "이미지 삽입을 취소했습니다"));
    return true;
}

void MainWindow::scrubRelative(int frames)
{
    if (m_seq.total <= 0) return;
    stopPlayback();
    int64_t target = m_current + frames;
    if (m_endlessScrubbing) {
        const auto [first, last] = playRange();
        const int64_t length = last - first + 1;
        if (length > 0) target = first + ((target - first) % length + length) % length;
    }
    goToFrame(target); scrubSound();
}

void MainWindow::runConsoleCommand(const QString& command)
{
    const QStringList words = command.split(' ', Qt::SkipEmptyParts);
    if (words.isEmpty()) return;
    const QString verb = words.first().toLower();
    if (verb == "help") m_console->append("help | status | frame <0-based number> | play | pause | tool <select,pencil,pen,highlighter,line,arrow,rect,circle,text,eraser> | clear cache");
    else if (verb == "status") {
        m_console->append(QString("CHARONOS %1 | %2 sources | frame %3 / %4 | %5 fps | %6 | cache %7")
            .arg(FRAMEREVIEW_VERSION).arg(m_project.sources.size()).arg(m_current).arg(m_seq.total).arg(viewFps()).arg(m_playing ? "playing" : "paused").arg(formatBytes(m_media.cacheUsed())));
    } else if (verb == "frame" && words.size() == 2) {
        bool ok; const qint64 frame = words[1].toLongLong(&ok);
        if (ok && frame >= 0 && frame < m_seq.total) { stopPlayback(); goToFrame(frame); }
        else m_console->append("Frame is outside the current sequence.");
    } else if (verb == "play") { if (!m_playing) togglePlay(); }
    else if (verb == "pause") stopPlayback();
    else if (verb == "clear" && words.value(1) == "cache") { m_media.clearCache(); m_shownKey.clear(); goToFrame(m_current); }
    else if (verb == "tool" && words.size() == 2) {
        const QMap<QString, Tool> tools{{"select",Tool::Select},{"pencil",Tool::Pencil},{"pen",Tool::Pen},{"highlighter",Tool::Highlighter},{"line",Tool::Line},{"arrow",Tool::Arrow},{"rect",Tool::Rect},{"circle",Tool::Circle},{"text",Tool::Text},{"eraser",Tool::Eraser}};
        if (tools.contains(words[1].toLower())) setTool(tools[words[1].toLower()]); else m_console->append("Unknown tool.");
    } else m_console->append("Unknown command. Type help.");
}

void MainWindow::importDialog()
{
#ifdef Q_OS_ANDROID
    // The phone's own file browser (SAF) instead of Qt's dialog; the helper hands back plain paths.
    Platform::pickMediaFiles([this](const QStringList& files) {
        if (files.isEmpty()) return;
        importPaths(files);
    });
#else
    QSettings s;
    const QStringList files = QFileDialog::getOpenFileNames(this, L("Import Media", "미디어 가져오기"),
                                                            s.value("lastMediaDir").toString(), mediaFilter(m_viewport3dPluginEnabled));
    if (files.isEmpty()) return;
    s.setValue("lastMediaDir", QFileInfo(files.first()).absolutePath());
    importPaths(files);
#endif
}

void MainWindow::openPaths(const QStringList& paths)
{
    if (paths.isEmpty()) return;
    const QString suffix = QFileInfo(paths.first()).suffix().toLower();
    if (suffix == Project::kExtension || suffix == "frvm" || suffix == "json") {
        loadProject(paths.first());
        return;
    }
    importPaths(paths);
}

AdjustStack MainWindow::fxAt(const TimelineClip* clip, const QString& sourceId, int64_t local) const
{
    const Source* s = m_project.find(sourceId);
    return adjust::at(adjust::combined(s ? s->adjust : AdjustStack{}, clip ? clip->adjust : AdjustStack{}), local);
}

QString MainWindow::registerModel3DSource(const QString& path)
{
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile() || !Mesh3D::isSupportedExtension(path)) return {};
    const QString absPath = fi.absoluteFilePath();
    for (const Source& existing : m_project.sources) {
        if (existing.media.isModel3D() &&
            QFileInfo(existing.media.path).absoluteFilePath().compare(absPath, Qt::CaseInsensitive) == 0) {
            return existing.id;
        }
    }
    Source s;
    s.id = Project::newSourceId();
    s.media.kind = MediaRef::Kind::Model3D;
    s.media.path = absPath;
    s.media.fileName = fi.fileName();
    s.fps = m_project.timeline.fps > 0 ? m_project.timeline.fps : 24.0;
    m_project.sources.append(s);
    setDirty(true);
    refreshProjectTree();
    return s.id;
}

void MainWindow::openModel3DPath(const QString& path)
{
    if (path.isEmpty()) return;
    if (!m_viewport3dPluginEnabled && m_plugins) {
        QString err;
        if (!m_plugins->setEnabled(QStringLiteral("org.charonos.viewport3d"), true, &err) && !err.isEmpty())
            showToast(err, 4200);
        syncOfficialPlugins(true);
    }
    const QString id = registerModel3DSource(path);
    if (id.isEmpty()) {
        showToast(L("Not a 3D model CHARONOS can open: %1", "CHARONOS에서 열 수 없는 3D 모델입니다: %1").arg(QFileInfo(path).fileName()), 4200);
        return;
    }
    openModel3DSource(id);
    if (isMinimized()) showNormal();
    raise();
    activateWindow();
}

void MainWindow::openModel3DSource(const QString& sourceId)
{
    const Source* s = m_project.find(sourceId);
    if (!s || !s->media.isModel3D()) return;
    if (!m_viewport3dPluginEnabled || !m_viewport3d) {
        showToast(L("Enable the 3D Viewport official plugin in Edit → Plugins to view 3D models",
                    "3D 모델을 보려면 편집 → 플러그인에서 3D 뷰포트 공식 플러그인을 활성화하세요"), 3600);
        return;
    }
    m_activeModel3dId = s->id;
    setViewport3dActive(true);
    QString err;
    if (!m_viewport3d->loadModelFile(s->media.path, &err, false) && !err.isEmpty())
        showToast(err, 4200);
    sync3DTimelineRange();
    refreshProjectTree();
    refreshAnnotations();
}

Source* MainWindow::ensureActive3DSource()
{
    if (!m_activeModel3dId.isEmpty()) {
        if (Source* s = m_project.find(m_activeModel3dId); s && s->media.isModel3D()) return s;
    }
    for (Source& s : m_project.sources) {
        if (s.media.isModel3D()) {
            m_activeModel3dId = s.id;
            return &s;
        }
    }
    // Create an in-session 3D scene source so annotations drawn on sample primitives persist & undo cleanly.
    Source s;
    s.id = Project::newSourceId();
    s.media.kind = MediaRef::Kind::Model3D;
    s.media.fileName = (m_viewport3d && m_viewport3d->canvas() && !m_viewport3d->canvas()->mesh().name.isEmpty())
                           ? m_viewport3d->canvas()->mesh().name
                           : L("3D Scene", "3D 씬");
    s.fps = m_project.timeline.fps > 0 ? m_project.timeline.fps : 24.0;
    s.frameCount = std::max(1, m_total3dFrames);
    m_project.sources.append(s);
    m_activeModel3dId = s.id;
    refreshProjectTree();
    return m_project.find(m_activeModel3dId);
}

void MainWindow::sync3DTimelineRange()
{
    int frames = 240;
    if (m_viewport3d && m_viewport3d->canvas()) {
        const Mesh3D& mesh = m_viewport3d->canvas()->mesh();
        if (mesh.isAnimated()) {
            frames = mesh.animationFrameCount();
            if (mesh.animationFps > 1.0 && mesh.animationFps <= 240.0)
                m_project.timeline.fps = mesh.animationFps;
        }
    }
    if (Source* s = m_project.find(m_activeModel3dId); s && s->media.isModel3D()) {
        if (m_viewport3d && m_viewport3d->canvas() && m_viewport3d->canvas()->mesh().isAnimated())
            s->frameCount = frames;
        else if (s->frameCount > 0)
            frames = s->frameCount;
        else
            s->frameCount = frames;
    }
    m_total3dFrames = std::max(1, frames);
    m_current3dFrame = std::clamp(m_current3dFrame, 0, m_total3dFrames - 1);
    m_current = m_current3dFrame;
    if (m_timeline) {
        m_timeline->setFrameCount(m_total3dFrames);
        m_timeline->setCurrent(m_current3dFrame);
        updateReadout();
        m_timeline->setRates(viewFps(), 0);
    }
}

QStringList MainWindow::importPaths(const QStringList& paths, bool toTimeline)
{
    QStringList images, videos, models3d;
    const int firstNew = int(m_project.sources.size());
    for (const QString& p : paths) {
        if (QFileInfo(p).isDir()) {
            const QString folder = QFileInfo(p).fileName();
            if (!m_project.folders.contains(folder)) m_project.folders << folder;
            QStringList childFiles, childDirs;
            for (const QFileInfo& child : QDir(p).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                if (child.isDir() && !child.isSymLink()) childDirs << child.absoluteFilePath();
                else if (ImageSequenceSource::isImageFile(child.filePath())
                         || QStringList{"mp4","mov","m4v","mkv","avi","webm","mxf","wmv","mpg","mpeg","gif"}.contains(child.suffix().toLower())
                         || (m_viewport3dPluginEnabled && Mesh3D::isSupportedExtension(child.filePath())))
                    childFiles << child.absoluteFilePath();
            }
            const int before = m_project.sources.size();
            QSet<QString> imported;
            for (const QString& file : childFiles) {
                if (imported.contains(file)) continue;
                if (ImageSequenceSource::isImageFile(file)) {
                    const QStringList sequence = ImageSequenceSource::expandSequence(file);
                    for (const QString& member : sequence) imported.insert(member);
                }
                importPaths({file}, toTimeline);
            }
            for (int i = before; i < m_project.sources.size(); ++i) m_project.sources[i].folder = folder;
            for (const auto& dir : childDirs) importPaths({dir}, toTimeline);
            setDirty(true); refreshProjectTree();
        } else if (Mesh3D::isSupportedExtension(p)) {
            models3d << QFileInfo(p).absoluteFilePath();
        } else {
            (ImageSequenceSource::isImageFile(p) ? images : videos) << QFileInfo(p).absoluteFilePath();
        }
    }

    QString firstModel3dId;
    for (const QString& m3d : models3d) {
        const QString id = registerModel3DSource(m3d);
        if (firstModel3dId.isEmpty() && !id.isEmpty()) firstModel3dId = id;
    }

    const int before = m_project.sources.size();
    for (const QString& v : videos) {
        MediaRef ref;
        ref.kind = MediaRef::Kind::Video;
        ref.path = v;
        addSource(ref, 0, toTimeline);
    }
    if (!images.isEmpty()) {
        MediaRef ref;
        ref.kind = MediaRef::Kind::ImageSequence;
        ref.frames = images.size() == 1 ? ImageSequenceSource::expandSequence(images.first())
                                        : ImageSequenceSource::naturalSorted(images);
        addSource(ref, m_project.timeline.clips.isEmpty() ? 24.0 : m_project.timeline.fps, toTimeline);
    }
    QStringList added;
    for (int i = firstNew; i < m_project.sources.size(); ++i) added << m_project.sources[i].id;

    if (!firstModel3dId.isEmpty() && videos.isEmpty() && images.isEmpty()) {
        openModel3DSource(firstModel3dId);
        return added;
    }
    if (m_project.sources.size() == before) return added;

    setDirty(true);
    refreshProjectTree();
    refreshClipList();
    rebuildSequence();
    // jump to the first newly imported clip
    const QString first = m_project.sources[before].id;
    if (!toTimeline) return added;
    if (m_soloId.isEmpty()) {
        const int64_t g = m_seq.globalFor(first, 0);
        if (g >= 0) goToFrame(g);
    } else {
        setSolo(first);
    }
    return added;
}

bool MainWindow::addSource(MediaRef ref, double fps, bool toTimeline)
{
    Source s;
    s.id = Project::newSourceId();
    s.media = ref;
    s.fps = fps > 0 ? fps : 24.0;
    if (!openServerFor(s)) return false;
    if (fps <= 0) s.fps = m_media.server(s.id)->info().fps;
    m_project.sources.append(s);
    if (toTimeline) appendToTimeline({ s.id });
    return true;
}

bool MainWindow::openServerFor(Source& s)
{
    if (s.media.isModel3D()) return true;
    m_timingInfo.remove(s.id);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    showToast(L("Analyzing: %1", "분석 중: %1").arg(QFileInfo(s.media.firstFile()).fileName()), 60000);
    QApplication::processEvents();
    QString error;
    std::unique_ptr<FrameSource> source;
    if (s.media.kind == MediaRef::Kind::Canvas)
        source = std::make_unique<CanvasSource>(QSize(s.media.width, s.media.height), s.frameCount, s.fps, s.media.canvasColor);
    else source = MediaLibrary::openSource(s.media.isSequence(), s.media.path, s.media.frames, s.fps, &error);
    QApplication::restoreOverrideCursor();
    m_toast->hide();
    if (!source) {
        QMessageBox::warning(this, L("Can't Open", "열 수 없음"),
                             QStringLiteral("%1\n\n%2").arg(QDir::toNativeSeparators(s.media.firstFile()), error));
        return false;
    }
    const MediaInfo& info = source->info();
    s.media.width = info.width;
    s.media.height = info.height;
    s.frameCount = int(info.frameCount);
    if (s.media.fileName.isEmpty()) {
        s.media.fileName = QFileInfo(s.media.firstFile()).fileName();
        if (s.media.isSequence()) {
            static const QRegularExpression digits(QStringLiteral("[._-]?\\d+(\\.[^.]+)$"));
            s.media.fileName = QFileInfo(s.media.firstFile()).fileName().replace(digits, QStringLiteral(" [%1]\\1").arg(s.media.frames.size()));
        }
    }
    m_media.add(s.id, std::move(source));
    startAudioDecode(s);
    return true;
}

void MainWindow::removeSource(const QString& id)
{
    const Source* s = m_project.find(id);
    if (!s) return;
    if (!s->annotations.empty() &&
        QMessageBox::question(this, L("Remove Source", "소스 제거"),
                              L("%1 has annotations. Remove it from the project?", "%1에 주석이 있습니다. 프로젝트에서 제거할까요?").arg(s->displayName())) != QMessageBox::Yes)
        return;
    stopPlayback();
    m_view->commitEdits();
    if (m_pending) commitEdit();
    m_project.timeline.clips.removeIf([&](const TimelineClip& c) { return c.sourceId == id; });
    m_project.sources.erase(std::remove_if(m_project.sources.begin(), m_project.sources.end(),
                                           [&](const Source& x) { return x.id == id; }),
                            m_project.sources.end());
    m_media.remove(id);
    m_timingInfo.remove(id);
    m_audioClips.erase(id);
    m_peaks.erase(id);
    m_plates.remove(id);
    m_otsu.remove(id);
    invalidateMix();
    if (m_soloId == id) m_soloId.clear();
    if (m_compareId == id) setCompareMode(CompareMode::Off), m_compareId.clear();
    for (QString& extra : m_compareExtra)
        if (extra == id) extra.clear();
    m_undo.erase(std::remove_if(m_undo.begin(), m_undo.end(), [&](const Edit& e) { return e.sourceId == id; }), m_undo.end());
    m_redo.erase(std::remove_if(m_redo.begin(), m_redo.end(), [&](const Edit& e) { return e.sourceId == id; }), m_redo.end());
    setDirty(true);
    refreshProjectTree();
    refreshClipList();
    rebuildSequence();
}

void MainWindow::openProjectDialog()
{
    QSettings s;
    const QString file = QFileDialog::getOpenFileName(this, L("Open Project", "프로젝트 열기"),
                                                      s.value("lastProjectDir").toString(), projectFilter());
    if (file.isEmpty()) return;
    s.setValue("lastProjectDir", QFileInfo(file).absolutePath());
    loadProject(file);
}

bool MainWindow::loadProject(const QString& path)
{
    if (!maybeSave()) return false;
    Project p;
    QString error;
    if (!p.load(path, &error)) {
        QMessageBox::warning(this, L("Couldn't Open Project", "프로젝트 열기 실패"), error);
        return false;
    }
    stopPlayback();
    if (m_trackJob) m_trackJob->cancel = true;  // it belongs to the project being closed
    m_media.clear();
    m_audioClips.clear();
    m_timingInfo.clear();
    m_peaks.clear();
    m_plates.clear();
    m_otsu.clear();
    m_layersKey.clear();
    m_undo.clear();
    m_redo.clear();
    m_soloId.clear();
    m_activeModel3dId.clear();
    m_compareId.clear();
    setCompareMode(CompareMode::Off);
    // The frame strip is 2D-animation-only: opening any other project must not leave it visible.
    if (m_animDock) m_animDock->hide();
    m_project = p;
    {
        Session& ls = m_project.session();
        if (ls.activeLayerId.isEmpty() || !layers::visible(ls, ls.activeLayerId)) {
            const QString next = layers::firstVisibleId(ls, ls.activeLayerId);
            if (!next.isEmpty()) ls.activeLayerId = next;
        }
    }
    m_layerFocusId = m_project.session().effectiveActiveId();
    invalidateLayerThumbs();
    m_noteSource.clear();
    m_noteFrame = -1;
    m_noteDirty = false;
    m_graphSignature.clear();
    m_onionVideoFrames.clear();
    if (m_editor) m_editor->clearThumbnails();

    bool relinked = false;
    for (Source& s : m_project.sources) {
        if (!s.media.exists()) {
            const QString hint = s.media.fileName.isEmpty() ? L("(unnamed)", "(이름 없음)") : s.media.fileName;
            if (QMessageBox::question(this, L("Locate Media", "미디어 찾기"),
                                      L("Original media not found.\n%1\n\nLocate it now?", "원본 미디어를 찾을 수 없습니다.\n%1\n\n직접 찾아서 연결할까요?").arg(hint))
                == QMessageBox::Yes) {
                const QStringList files = QFileDialog::getOpenFileNames(this, L("Locate: %1", "원본 찾기: %1").arg(hint),
                                                                        QFileInfo(path).absolutePath(), mediaFilter());
                if (!files.isEmpty()) {
                    if (Mesh3D::isSupportedExtension(files.first())) {
                        s.media.kind = MediaRef::Kind::Model3D;
                        s.media.path = files.first();
                    } else if (ImageSequenceSource::isImageFile(files.first())) {
                        s.media.kind = MediaRef::Kind::ImageSequence;
                        s.media.frames = files.size() == 1 ? ImageSequenceSource::expandSequence(files.first())
                                                           : ImageSequenceSource::naturalSorted(files);
                    } else {
                        s.media.kind = MediaRef::Kind::Video;
                        s.media.path = files.first();
                    }
                    relinked = true;
                }
            }
        }
        if (s.media.exists()) openServerFor(s);
    }
    // 1.0 files: clips back to back on V1, their sound becomes linked clips on A1.
    tl::normalize(m_project.timeline, lengthFn());
    if (m_project.timeline.linkAudioOnOpen) linkLegacyAudio();
    ++m_annotationRev;
    invalidateMix();

    const bool legacy = QFileInfo(path).suffix().toLower() != Project::kExtension;
    m_projectPath = legacy ? QString() : path;
    m_timelineTitle->setText(m_project.timeline.name);
    refreshProjectTree();
    refreshClipList();
    rebuildSequence();
    goToFrame(0);
    updateResolutionMenu(currentSourceMediaSize());
    setDirty(legacy || relinked);
    refreshAllPanels();
    showToast(L("Opened: %1", "열림: %1").arg(QFileInfo(path).fileName()));
    return true;
}

bool MainWindow::saveProject(bool saveAs)
{
    flushFxEdit();
    m_view->commitEdits();
    commitNoteEditor();
    if (m_pending) commitEdit();
    // An empty active session is still a valid project (other sessions may hold the work):
    // never refuse to save just because the current session has no sources.
    // The compare canvas lives outside the project until the mode is switched; flush it so
    // annotations drawn in compare view are not silently lost on save.
    if (m_compareMode != CompareMode::Off && m_project.hasSessions()) {
        const int idx = static_cast<int>(m_compareMode) - 1;
        if (idx >= 0 && idx < 5) m_project.session().compareCanvases[idx] = m_compareSource.annotations;
    }
    QString path = m_projectPath;
    if (saveAs || path.isEmpty()) {
        QSettings s;
        QString base = QStringLiteral("project");
        QString dir = s.value("lastProjectDir", Platform::documentsDir()).toString();
        if (!m_project.sources.isEmpty()) {
            const QString name = QFileInfo(m_project.sources.first().media.fileName).completeBaseName();
            if (!name.isEmpty()) base = name;
            const QString first = m_project.sources.first().media.firstFile();
            if (!first.isEmpty()) dir = QFileInfo(first).absolutePath();
        }
        path = QFileDialog::getSaveFileName(this, L("Save Project", "프로젝트 저장"),
                                            dir + "/" + base + "." + Project::kExtension,
                                            projectFilter());
        if (path.isEmpty()) return false;
        if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".") + Project::kExtension;
        s.setValue("lastProjectDir", QFileInfo(path).absolutePath());
    }
    QString error;
    if (!m_project.save(path, &error)) {
        QMessageBox::warning(this, L("Save Failed", "저장 실패"), error);
        return false;
    }
    m_projectPath = path;
    setDirty(false);
    showToast(L("Saved · %1", "저장됨 · %1").arg(QFileInfo(path).fileName()));
    return true;
}

bool MainWindow::maybeSave()
{
    m_view->commitEdits();
    commitNoteEditor();
    if (m_pending) commitEdit();
    if (!m_dirty) return true;
    const auto r = QMessageBox::question(this, L("Unsaved Changes", "저장하지 않은 변경 사항"),
                                         L("Save your changes?", "변경 사항을 저장할까요?"),
                                         QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (r == QMessageBox::Save) return saveProject(false);
    return r == QMessageBox::Discard;
}

void MainWindow::newProject()
{
    showNewProjectDialog(false);
}

void MainWindow::showNewProjectDialog(bool animation)
{
    QDialog dialog(this);
    dialog.setObjectName("NewProjectDialog");
    dialog.setWindowTitle(L("New Project", "새 프로젝트"));
    dialog.setWindowFlag(Qt::MSWindowsFixedSizeDialogHint);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->setSizeConstraint(QLayout::SetDefaultConstraint);

    auto ytDlpPath = []() -> QString {
#ifdef Q_OS_WIN
        const QString bundled = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("yt-dlp.exe"));
        if (QFileInfo::exists(bundled)) return bundled;
        return QStandardPaths::findExecutable(QStringLiteral("yt-dlp.exe"));
#else
        return QStandardPaths::findExecutable(QStringLiteral("yt-dlp"));
#endif
    };
    const bool haveDownloader = !ytDlpPath().isEmpty();

    auto makeDivider = [] {
        auto* d = new QFrame;
        d->setObjectName("NPDivider");
        d->setFrameShape(QFrame::HLine);
        d->setFixedHeight(1);
        return d;
    };
    auto makeHeading = [](const QString& text) {
        auto* lab = new QLabel(text);
        lab->setObjectName("SectionHeading");
        return lab;
    };
    auto makeCard = [](const QString& heading = QString()) {
        auto* card = new QFrame;
        card->setObjectName("SettingsCard");
        auto* v = new QVBoxLayout(card);
        v->setContentsMargins(14, 12, 14, 12);
        v->setSpacing(10);
        if (!heading.isEmpty()) {
            auto* h = new QLabel(heading, card);
            h->setObjectName("SectionHeading");
            v->addWidget(h);
        }
        return std::pair{ card, v };
    };

    auto* body = new QWidget;
    auto* bodyRow = new QHBoxLayout(body);
    bodyRow->setContentsMargins(0, 0, 0, 0);
    bodyRow->setSpacing(0);

    auto* sidebar = new QWidget;
    sidebar->setObjectName("TypeSidebar");
    sidebar->setAttribute(Qt::WA_StyledBackground);
    sidebar->setFixedWidth(188);
    auto* sv = new QVBoxLayout(sidebar);
    sv->setContentsMargins(14, 18, 14, 16);
    sv->setSpacing(8);

    auto* sideCaption = new QLabel(L("PROJECT TYPE", "프로젝트 유형"), sidebar);
    sideCaption->setObjectName("SidebarSectionLabel");
    sv->addWidget(sideCaption);

    auto makeTypeButton = [](const QString& text, const QString& sub, const QString& icon) {
        auto* b = new QPushButton;
        b->setObjectName("TypeCard");
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedSize(160, 88);
        auto* v = new QVBoxLayout(b);
        v->setContentsMargins(10, 10, 10, 9);
        v->setSpacing(4);
        auto* ico = new QLabel;
        ico->setAttribute(Qt::WA_TransparentForMouseEvents);
        ico->setPixmap(Icons::icon(icon).pixmap(30, 30));
        ico->setAlignment(Qt::AlignCenter);
        v->addWidget(ico);
        auto* lab = new QLabel(text);
        lab->setAttribute(Qt::WA_TransparentForMouseEvents);
        lab->setAlignment(Qt::AlignCenter);
        lab->setObjectName("TypeCardLabel");
        v->addWidget(lab);
        auto* subLab = new QLabel(sub);
        subLab->setAttribute(Qt::WA_TransparentForMouseEvents);
        subLab->setAlignment(Qt::AlignCenter);
        subLab->setObjectName("TypeCardSub");
        v->addWidget(subLab);
        return b;
    };
    auto* videoTypeBtn = makeTypeButton(L("Video", "동영상"), L("Review & annotate", "리뷰 · 주석"), QStringLiteral("project-video"));
    auto* animTypeBtn = makeTypeButton(L("2D Animation", "2D 애니메이션"), L("Frame-by-frame canvas", "프레임 드로잉 캔버스"), QStringLiteral("brush"));
    auto* anim3dTypeBtn = makeTypeButton(L("3D Animation", "3D 애니메이션"), L("FBX · OBJ · USD · ABC", "FBX · OBJ · USD · ABC"), QStringLiteral("box"));
    anim3dTypeBtn->setProperty("projectType", QStringLiteral("3d"));
    anim3dTypeBtn->setVisible(m_viewport3dPluginEnabled);

    auto* typeGroup = new QButtonGroup(&dialog);
    typeGroup->setExclusive(true);
    typeGroup->addButton(videoTypeBtn, 0);
    typeGroup->addButton(animTypeBtn, 1);
    typeGroup->addButton(anim3dTypeBtn, 2);
    sv->addWidget(videoTypeBtn);
    sv->addWidget(animTypeBtn);
    sv->addWidget(anim3dTypeBtn);
    sv->addStretch(1);
    bodyRow->addWidget(sidebar);

    auto* right = new QWidget;
    right->setObjectName("CustomizePanel");
    right->setAttribute(Qt::WA_StyledBackground);
    auto* rv = new QVBoxLayout(right);
    rv->setContentsMargins(24, 18, 24, 16);
    rv->setSpacing(12);

    auto* headerRow = new QHBoxLayout;
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(10);
    auto* titleIcon = new QLabel;
    titleIcon->setFixedSize(28, 28);
    titleIcon->setAlignment(Qt::AlignCenter);
    headerRow->addWidget(titleIcon, 0, Qt::AlignVCenter);
    auto* titleCol = new QVBoxLayout;
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(2);
    auto* titleLabel = new QLabel;
    titleLabel->setObjectName("DialogTitle");
    auto* subtitleLabel = new QLabel;
    subtitleLabel->setObjectName("DialogSubtitle");
    titleCol->addWidget(titleLabel);
    titleCol->addWidget(subtitleLabel);
    headerRow->addLayout(titleCol, 1);
    rv->addLayout(headerRow);
    rv->addWidget(makeDivider());

    auto [nameCard, nameCardLayout] = makeCard();
    auto* name = new QLineEdit(animation ? L("Canvas 1", "캔버스 1") : L("Session 1", "세션 1"));
    name->setObjectName("ProjectName");
    name->setFixedHeight(Ui::controlMd);
    auto* nameRow = new QHBoxLayout;
    nameRow->setContentsMargins(0, 0, 0, 0);
    nameRow->setSpacing(10);
    auto* nameIcon = new QLabel;
    nameIcon->setPixmap(Icons::icon("project-name").pixmap(18, 18));
    nameIcon->setFixedWidth(20);
    nameRow->addWidget(nameIcon);
    auto* nameLabel = new QLabel(L("Project Name", "프로젝트 이름"));
    nameLabel->setObjectName("FormKey");
    nameLabel->setFixedWidth(104);
    nameRow->addWidget(nameLabel);
    nameRow->addWidget(name, 1);
    nameCardLayout->addLayout(nameRow);
    rv->addWidget(nameCard);

    auto* stack = new QStackedWidget;
    rv->addWidget(stack, 1);
    bodyRow->addWidget(right, 1);
    layout->addWidget(body, 1);

    auto* footer = new QWidget;
    footer->setObjectName("DialogFooter");
    footer->setAttribute(Qt::WA_StyledBackground);
    footer->setFixedHeight(58);
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(20, 0, 24, 0);
    auto* footerHint = new QLabel(L("Unsaved work in the current session will prompt before replacing.", "현재 세션에 저장되지 않은 변경 사항이 있으면 교체 전에 확인합니다."), footer);
    footerHint->setObjectName("FooterHint");
    footerLayout->addWidget(footerHint);
    footerLayout->addStretch(1);
    layout->addWidget(footer);

    int typeValue = animation ? 1 : 0;

    // ---- Page 1: 2D Animation Canvas ----
    auto* canvas = new QWidget;
    canvas->setObjectName("CanvasOptions");
    canvas->setAttribute(Qt::WA_StyledBackground);
    auto* cv = new QVBoxLayout(canvas);
    cv->setContentsMargins(0, 0, 0, 0);
    cv->setSpacing(10);

    auto [presetCard, presetCardLayout] = makeCard(L("Resolution Presets", "해상도 프리셋"));

    struct Preset {
        const char* label;
        const char* icon;
        int w, h;
    };
    const QVector<Preset> kPresets = {
        {"HD", "monitor", 1280, 720},
        {"Full HD", "monitor", 1920, 1080},
        {"2K", "monitor", 2560, 1440},
        {"4K", "monitor", 3840, 2160},
        {"Square", "aspect-square", 1080, 1080},
        {"Portrait", "aspect-portrait", 1080, 1920},
    };
    auto* presetRow = new QHBoxLayout;
    presetRow->setContentsMargins(0, 0, 0, 0);
    presetRow->setSpacing(8);
    QVector<QPushButton*> presetButtons;
    for (int i = 0; i < kPresets.size(); ++i) {
        const Preset& p = kPresets.at(i);
        auto* b = new QPushButton;
        b->setObjectName("PresetCard");
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedSize(110, 82);
        b->setProperty("presetIndex", i);
        auto* v = new QVBoxLayout(b);
        v->setContentsMargins(4, 8, 4, 6);
        v->setSpacing(3);
        auto* ico = new QLabel;
        ico->setAttribute(Qt::WA_TransparentForMouseEvents);
        ico->setPixmap(Icons::icon(QString::fromLatin1(p.icon)).pixmap(22, 22));
        ico->setAlignment(Qt::AlignCenter);
        v->addWidget(ico);
        auto* nm = new QLabel(tr(p.label));
        nm->setAttribute(Qt::WA_TransparentForMouseEvents);
        nm->setAlignment(Qt::AlignCenter);
        nm->setObjectName("PresetName");
        v->addWidget(nm);
        auto* rs = new QLabel(QStringLiteral("%1 × %2").arg(p.w).arg(p.h));
        rs->setAttribute(Qt::WA_TransparentForMouseEvents);
        rs->setAlignment(Qt::AlignCenter);
        rs->setObjectName("PresetSize");
        v->addWidget(rs);
        b->setLayout(v);
        presetRow->addWidget(b);
        presetButtons.append(b);
    }
    presetRow->addStretch(1);
    presetCardLayout->addLayout(presetRow);
    cv->addWidget(presetCard);

    auto [customCard, customCardLayout] = makeCard(L("Canvas & Timing", "캔버스 및 타이밍"));

    auto makeField = [](const QString& label, QWidget* field, int width) {
        auto* box = new QWidget;
        auto* v = new QVBoxLayout(box);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(4);
        auto* lab = new QLabel(label);
        lab->setObjectName("FormKey");
        v->addWidget(lab);
        field->setFixedSize(width, Ui::controlMd);
        v->addWidget(field);
        return box;
    };

    auto* width = new QSpinBox;
    width->setObjectName("CanvasWidth");
    width->setRange(16, 8192);
    width->setValue(1280);
    width->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto* height = new QSpinBox;
    height->setObjectName("CanvasHeight");
    height->setRange(16, 8192);
    height->setValue(720);
    height->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto* frames = new QSpinBox;
    frames->setObjectName("CanvasFrames");
    frames->setRange(1, 240);
    frames->setValue(24);
    frames->setSuffix(L(" fps", " fps"));
    frames->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    frames->setToolTip(L("Frame rate (frames per second)", "초당 프레임 수"));
    auto* videoLength = new QSpinBox;
    videoLength->setObjectName("VideoLengthFrames");
    videoLength->setRange(1, 1000000);
    videoLength->setValue(240);
    videoLength->setSuffix(L(" frames", " 프레임"));
    videoLength->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    videoLength->setToolTip(L("Video length in frames", "프레임 단위 영상 길이"));

    double aspect = 1280.0 / 720.0;
    auto* customGroup = new QWidget;
    auto* cg = new QHBoxLayout(customGroup);
    cg->setContentsMargins(0, 0, 0, 0);
    cg->setSpacing(10);
    cg->addWidget(makeField(L("Width", "너비"), width, 118));
    auto* lockBtn = new QToolButton;
    lockBtn->setObjectName("AspectLock");
    lockBtn->setIcon(Icons::icon("unlock"));
    lockBtn->setIconSize(QSize(Ui::iconMd, Ui::iconMd));
    lockBtn->setCheckable(true);
    lockBtn->setFixedSize(Ui::controlMd, Ui::controlMd);
    lockBtn->setCursor(Qt::PointingHandCursor);
    lockBtn->setToolTip(L("Lock aspect ratio", "종횡비 고정"));
    auto* lockHolder = new QWidget;
    auto* lv = new QVBoxLayout(lockHolder);
    lv->setContentsMargins(0, 0, 0, 0);
    lv->setSpacing(0);
    lv->addSpacing(20);
    lv->addWidget(lockBtn);
    cg->addWidget(lockHolder);
    cg->addWidget(makeField(L("Height", "높이"), height, 118));
    auto* vsep = new QFrame;
    vsep->setObjectName("NPVerticalDivider");
    vsep->setFrameShape(QFrame::VLine);
    vsep->setFixedWidth(1);
    vsep->setFixedHeight(44);
    cg->addWidget(vsep, 0, Qt::AlignVCenter);
    cg->addWidget(makeField(L("Frame rate", "프레임 레이트"), frames, 118));
    cg->addWidget(makeField(L("Video Length", "영상 길이"), videoLength, 134));
    cg->addStretch(1);
    customCardLayout->addWidget(customGroup);

    auto* canvasColor = new QToolButton;
    canvasColor->setObjectName("CanvasColor");
    canvasColor->setFixedSize(78, 30);
    canvasColor->setCursor(Qt::PointingHandCursor);
    QColor canvasColorValue = Qt::white;
    auto setColorIcon = [canvasColor](const QColor& c) {
        QPixmap pm(44, 16);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(120, 120, 120, 180), 1));
        p.setBrush(c);
        p.drawRoundedRect(QRectF(0.5, 0.5, 43, 15), 3, 3);
        p.end();
        canvasColor->setIcon(QIcon(pm));
        canvasColor->setIconSize(QSize(44, 16));
    };
    setColorIcon(Qt::white);
    auto* bgIcon = new QLabel;
    bgIcon->setPixmap(Icons::icon("image").pixmap(18, 18));
    auto* bgRow = new QHBoxLayout;
    bgRow->setContentsMargins(0, 2, 0, 0);
    bgRow->setSpacing(8);
    bgRow->addWidget(bgIcon);
    auto* bgLabel = new QLabel(L("Background", "배경"));
    bgLabel->setObjectName("FormKey");
    bgLabel->setFixedWidth(88);
    bgRow->addWidget(bgLabel);
    bgRow->addWidget(canvasColor);
    bgRow->addStretch(1);
    customCardLayout->addLayout(bgRow);

    cv->addWidget(customCard);
    cv->addStretch(1);

    connect(canvasColor, &QToolButton::clicked, this, [canvasColor, setColorIcon, &canvasColorValue] {
        QColorDialog dlg(canvasColorValue, canvasColor);
        dlg.setWindowTitle(L("Canvas Color", "캔버스 색상"));
        dlg.setStyleSheet(QStringLiteral("QColorDialog { background: palette(base); }"
                                         "QColorDialog QLabel, QColorDialog QCheckBox { background: transparent; }"));
        if (dlg.exec() != QDialog::Accepted) return;
        const QColor c = dlg.selectedColor();
        if (!c.isValid()) return;
        canvasColorValue = c;
        setColorIcon(c);
    });

    auto syncResolution = [width, height, presetButtons, kPresets] {
        for (auto* b : presetButtons) {
            const int i = b->property("presetIndex").toInt();
            const bool on = b->isChecked() && width->value() == kPresets[i].w && height->value() == kPresets[i].h;
            QSignalBlocker block(b);
            b->setChecked(on);
        }
    };
    for (auto* b : presetButtons) {
        connect(b, &QPushButton::clicked, this, [b, width, height, presetButtons, syncResolution, &aspect, kPresets] {
            const int i = b->property("presetIndex").toInt();
            if (i < 0 || i >= kPresets.size()) return;
            const QSignalBlocker bw(width);
            const QSignalBlocker bh(height);
            width->setValue(kPresets[i].w);
            height->setValue(kPresets[i].h);
            aspect = double(kPresets[i].w) / double(kPresets[i].h);
            for (auto* other : presetButtons) other->setChecked(other == b);
            syncResolution();
        });
    }
    connect(width, QOverload<int>::of(&QSpinBox::valueChanged), this, [&](int v) {
        if (lockBtn->isChecked()) {
            const QSignalBlocker bh(height);
            height->setValue(qMax(16, int(v / aspect + 0.5)));
        }
        syncResolution();
    });
    connect(height, QOverload<int>::of(&QSpinBox::valueChanged), this, [&](int) { syncResolution(); });
    connect(lockBtn, &QToolButton::toggled, this, [lockBtn](bool on) {
        lockBtn->setIcon(Icons::icon(on ? "lock" : "unlock"));
    });
    presetButtons.first()->setChecked(true);
    syncResolution();

    // ---- Page 2: 3D Animation Scene (Official 3D Viewport plugin) ----
    auto* scene3d = new QWidget;
    scene3d->setObjectName("Scene3DOptions");
    scene3d->setAttribute(Qt::WA_StyledBackground);
    auto* s3v = new QVBoxLayout(scene3d);
    s3v->setContentsMargins(0, 0, 0, 0);
    s3v->setSpacing(10);

    auto [modelCard, modelCardLayout] = makeCard(L("3D Scene / Model File (Optional)", "3D 씬 / 모델 파일 (선택 사항)"));
    auto* modelPathEdit = new QLineEdit;
    modelPathEdit->setObjectName("Scene3DPath");
    modelPathEdit->setPlaceholderText(L("Select a .fbx, .obj, .usd/.usda/.usdz, .abc, or .stl file (or start with a sample primitive)",
                                        ".fbx, .obj, .usd/.usda/.usdz, .abc, .stl 파일 선택 (비워두면 기본 샘플 메시로 시작)"));
    modelPathEdit->setFixedHeight(Ui::controlMd);
    auto* browse3dBtn = new QPushButton(L("Browse…", "찾아보기…"));
    browse3dBtn->setObjectName("Scene3DBrowse");
    browse3dBtn->setIcon(Icons::icon("folder"));
    browse3dBtn->setFixedHeight(Ui::controlMd);
    browse3dBtn->setCursor(Qt::PointingHandCursor);
    auto* pathRow = new QHBoxLayout;
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->setSpacing(8);
    pathRow->addWidget(modelPathEdit, 1);
    pathRow->addWidget(browse3dBtn);
    modelCardLayout->addLayout(pathRow);

    auto* pillRow = new QHBoxLayout;
    pillRow->setContentsMargins(0, 0, 0, 0);
    pillRow->setSpacing(6);
    auto* fmtCaption = new QLabel(L("Supported:", "지원 포맷:"));
    fmtCaption->setObjectName("Muted");
    pillRow->addWidget(fmtCaption);
    for (const char* fmt : { "FBX", "OBJ", "USD / USDA / USDZ", "ABC (Ogawa)", "STL" }) {
        auto* pill = new QLabel(QString::fromLatin1(fmt));
        pill->setObjectName("FormatPill");
        pillRow->addWidget(pill);
    }
    pillRow->addStretch(1);
    modelCardLayout->addLayout(pillRow);
    s3v->addWidget(modelCard);


    auto [vpCard, vpCardLayout] = makeCard(L("Viewport & Scene Settings", "뷰포트 및 씬 설정"));
    auto* shadingCombo = new QComboBox;
    shadingCombo->setObjectName("Scene3DShading");
    shadingCombo->addItem(L("Smooth Shaded (5)", "부드러운 쉐이딩 (5)"));
    shadingCombo->addItem(L("Wireframe on Shaded (6)", "와이어프레임 + 쉐이딩 (6)"));
    shadingCombo->addItem(L("Wireframe (4)", "와이어프레임 (4)"));
    auto* sampleCombo = new QComboBox;
    sampleCombo->setObjectName("Scene3DSample");
    sampleCombo->addItem(L("Studio Cube", "스튜디오 큐브"));
    sampleCombo->addItem(L("Studio Sphere", "스튜디오 구"));
    sampleCombo->addItem(L("Studio Torus", "스튜디오 토러스"));
    auto* fps3d = new QSpinBox;
    fps3d->setObjectName("Scene3DFps");
    fps3d->setRange(1, 240);
    fps3d->setValue(24);
    fps3d->setSuffix(L(" fps", " fps"));
    auto* grid3dCheck = new QCheckBox(L("Show ground reference grid", "바닥 참조 그리드 표시"));
    grid3dCheck->setObjectName("Scene3DGrid");
    grid3dCheck->setChecked(true);

    auto* vpRow = new QHBoxLayout;
    vpRow->setContentsMargins(0, 0, 0, 0);
    vpRow->setSpacing(12);
    vpRow->addWidget(makeField(L("Default Shading", "기본 쉐이딩"), shadingCombo, 210));
    vpRow->addWidget(makeField(L("Starter Primitive", "기본 샘플 메시"), sampleCombo, 175));
    vpRow->addWidget(makeField(L("Frame rate", "프레임 레이트"), fps3d, 118));
    vpRow->addStretch(1);
    vpCardLayout->addLayout(vpRow);
    vpCardLayout->addWidget(grid3dCheck);
    s3v->addWidget(vpCard);

    auto* mayaHint = new QLabel(L(
        "Maya-compatible Viewport Navigation:  Alt + LMB Drag (Tumble/Orbit)  ·  Alt + MMB Drag (Track/Pan)  ·  Alt + RMB Drag / Wheel (Dolly/Zoom)  ·  F (Frame)",
        "Maya 동일 뷰포트 조작:  Alt + 좌클릭 드래그 (회전)  ·  Alt + 중클릭 드래그 (이동)  ·  Alt + 우클릭 / 휠 (줌)  ·  F (포커스)"));
    mayaHint->setObjectName("MayaNavHint");
    mayaHint->setWordWrap(true);
    s3v->addWidget(mayaHint);
    s3v->addStretch(1);

    auto updateDialogTitle = [titleLabel, subtitleLabel, titleIcon](int type) {
        if (type == 2) {
            titleIcon->setPixmap(Icons::icon(QStringLiteral("box")).pixmap(24, 24));
            titleLabel->setText(L("3D Animation Scene", "3D 애니메이션 씬"));
            subtitleLabel->setText(L("Inspect and review 3D models (FBX, OBJ, USD, Alembic) with Maya viewport navigation.",
                                     "Maya 조작 방식의 3D 뷰포트에서 FBX, OBJ, USD, Alembic 3D 모델을 불러와 검토합니다."));
        } else if (type == 1) {
            titleIcon->setPixmap(Icons::icon(QStringLiteral("brush")).pixmap(24, 24));
            titleLabel->setText(L("2D Animation Canvas", "2D 애니메이션 캔버스"));
            subtitleLabel->setText(L("Create a blank frame-by-frame drawing canvas with custom resolution and FPS.",
                                     "사용자 지정 해상도와 FPS로 프레임 단위 2D 드로잉 캔버스를 만듭니다."));
        } else {
            titleIcon->setPixmap(Icons::icon(QStringLiteral("project-video")).pixmap(24, 24));
            titleLabel->setText(L("Video Review", "비디오 리뷰"));
            subtitleLabel->setText(L("Start a clean review session for local videos, image sequences, or downloaded clips.",
                                     "로컬 영상, 이미지 시퀀스 또는 다운로드 클립을 검토할 새 세션을 시작합니다."));
        }
    };
    updateDialogTitle(typeValue);

    // ---- Page 0: Video Review (yt-dlp link optional + clean blank session info) ----
    QProcess infoProc(&dialog);
    QProcess dlProc(&dialog);
    QNetworkAccessManager net(&dialog);
    QPointer<QNetworkReply> thumbReply;  // the reply deletes itself when it finishes
    QTimer infoDebounce(&dialog);
    infoDebounce.setSingleShot(true);
    infoDebounce.setInterval(500);
    QByteArray dlBuffer;
    QString videoFile;
    bool downloading = false;
    bool downloadCancelled = false;

    auto* videoPage = new QWidget;
    auto* videoPageLayout = new QVBoxLayout(videoPage);
    videoPageLayout->setContentsMargins(0, 0, 0, 0);
    videoPageLayout->setSpacing(10);

    auto* videoSection = new QWidget;
    videoSection->setObjectName("SettingsCard");
    videoSection->setAttribute(Qt::WA_StyledBackground);
    auto* vl = new QVBoxLayout(videoSection);
    vl->setContentsMargins(14, 12, 14, 12);
    vl->setSpacing(10);
    auto* videoHeading = new QHBoxLayout;
    videoHeading->setContentsMargins(0, 0, 0, 0);
    videoHeading->setSpacing(6);
    auto* viIcon = new QLabel;
    viIcon->setPixmap(Icons::icon("link").pixmap(Ui::iconSm, Ui::iconSm));
    videoHeading->addWidget(viIcon);
    auto* viTitle = new QLabel(L("Import from Video Link (Optional)", "영상 링크에서 가져오기 (선택 사항)"));
    viTitle->setObjectName("SectionHeading");
    videoHeading->addWidget(viTitle);
    videoHeading->addStretch(1);
    vl->addLayout(videoHeading);

    auto* urlEdit = new QLineEdit;
    urlEdit->setObjectName("DownloaderUrl");
    urlEdit->setPlaceholderText(L("YouTube, bilibili, or another yt-dlp link (optional)", "YouTube, bilibili 또는 yt-dlp 지원 링크 (선택 사항)"));
    urlEdit->setFixedHeight(Ui::controlMd);
    urlEdit->addAction(Icons::icon("link"), QLineEdit::LeadingPosition);
    auto* refreshInfo = new QToolButton;
    refreshInfo->setObjectName("RefreshInfo");
    refreshInfo->setIcon(Icons::icon("refresh"));
    refreshInfo->setIconSize(QSize(Ui::iconMd, Ui::iconMd));
    refreshInfo->setToolTip(L("Refresh video information", "영상 정보 새로고침"));
    refreshInfo->setFixedSize(Ui::controlMd, Ui::controlMd);
    auto* urlRow = new QHBoxLayout;
    urlRow->setContentsMargins(0, 0, 0, 0);
    urlRow->setSpacing(6);
    urlRow->addWidget(urlEdit, 1);
    urlRow->addWidget(refreshInfo);
    vl->addLayout(urlRow);

    auto* thumb = new QLabel;
    thumb->setObjectName("ExportPreview");
    thumb->setFixedSize(112, 63);
    thumb->setAlignment(Qt::AlignCenter);
    thumb->setPixmap(Icons::icon("thumbnail").pixmap(32, 32));
    auto* videoTitle = new QLabel(L("Paste a link to inspect the video", "링크를 붙여넣으면 영상 정보를 표시합니다"));
    videoTitle->setObjectName("VideoTitle");
    videoTitle->setWordWrap(true);
    auto* videoDetails = new QLabel;
    videoDetails->setObjectName("Muted");
    videoDetails->setWordWrap(true);
    auto* previewText = new QVBoxLayout;
    previewText->setContentsMargins(0, 0, 0, 0);
    previewText->setSpacing(4);
    previewText->addWidget(videoTitle);
    previewText->addWidget(videoDetails);
    previewText->addStretch(1);
    auto* previewRow = new QHBoxLayout;
    previewRow->setContentsMargins(0, 0, 0, 0);
    previewRow->setSpacing(12);
    previewRow->addWidget(thumb, 0, Qt::AlignTop);
    previewRow->addLayout(previewText, 1);
    vl->addLayout(previewRow);

    auto* videoStatusIcon = new QLabel;
    videoStatusIcon->setPixmap(Icons::icon("download-progress").pixmap(16, 16));
    auto* videoStatus = new QLabel(L("Ready", "준비됨"));
    videoStatus->setObjectName("Muted");
    videoStatus->setWordWrap(true);
    auto setVideoStatus = [videoStatusIcon, videoStatus](const QString& icon, const QString& text) {
        videoStatusIcon->setPixmap(Icons::icon(icon).pixmap(16, 16));
        videoStatus->setText(text);
    };
    auto* downloadBtn = new QPushButton(L("Download", "다운로드"));
    downloadBtn->setObjectName("Primary");
    downloadBtn->setIcon(QIcon(Icons::pixmap("download", Pal::window, Ui::iconMd)));
    downloadBtn->setIconSize(QSize(Ui::iconMd, Ui::iconMd));
    downloadBtn->setMinimumSize(120, Ui::controlMd);
    auto* videoStatusRow = new QHBoxLayout;
    videoStatusRow->setContentsMargins(0, 0, 0, 0);
    videoStatusRow->setSpacing(6);
    videoStatusRow->addWidget(videoStatusIcon);
    videoStatusRow->addWidget(videoStatus, 1);
    videoStatusRow->addWidget(downloadBtn);
    vl->addLayout(videoStatusRow);

    videoSection->setVisible(haveDownloader);
    videoPageLayout->addWidget(videoSection);

    auto [blankHintCard, blankHintLayout] = makeCard(L("Quick Start", "빠른 시작"));
    auto* blankHint = new QLabel(L(
        "Click Create to open an empty video review session, then drag and drop local video files (MP4, MOV, MKV, AVI, WebM) or image sequences directly into the viewport.",
        "만들기를 클릭해 빈 비디오 리뷰 세션을 연 뒤, 로컬 동영상(MP4, MOV, MKV, AVI, WebM)이나 이미지 시퀀스를 뷰포트로 드래그해 바로 시작할 수 있습니다."));
    blankHint->setObjectName("Muted");
    blankHint->setWordWrap(true);
    blankHintLayout->addWidget(blankHint);
    videoPageLayout->addWidget(blankHintCard);
    videoPageLayout->addStretch(1);

    stack->addWidget(videoPage);  // index 0
    stack->addWidget(canvas);     // index 1
    stack->addWidget(scene3d);    // index 2
    stack->setCurrentIndex(typeValue);
    if (auto* initial = typeGroup->button(typeValue)) initial->setChecked(true);

    // Naming follows the project type until the user types their own.
    bool nameTouched = false;
    connect(name, &QLineEdit::textEdited, this, [&nameTouched] { nameTouched = true; });
    browse3dBtn->disconnect();
    connect(browse3dBtn, &QPushButton::clicked, &dialog, [&dialog, modelPathEdit, name, &nameTouched] {
        const QString file = QFileDialog::getOpenFileName(&dialog, L("Select 3D Model", "3D 모델 선택"), QString(), Mesh3D::fileDialogFilter());
        if (file.isEmpty()) return;
        modelPathEdit->setText(file);
        if (!nameTouched) name->setText(QFileInfo(file).completeBaseName());
    });
    connect(typeGroup, QOverload<QAbstractButton*>::of(&QButtonGroup::buttonClicked), this, [&](QAbstractButton* b) {
        typeValue = typeGroup->id(b);
        stack->setCurrentIndex(typeValue);
        updateDialogTitle(typeValue);
        if (!nameTouched) {
            if (typeValue == 2) name->setText(L("3D Scene 1", "3D 씬 1"));
            else if (typeValue == 1) name->setText(L("Canvas 1", "캔버스 1"));
            else name->setText(L("Session 1", "세션 1"));
        }
    });

    // Info lookup: yt-dlp --dump-single-json.
    auto runInfoLookup = [&] {
        const QString url = urlEdit->text().trimmed();
        videoTitle->setText(L("Paste a link to inspect the video", "링크를 붙여넣으면 영상 정보를 표시합니다"));
        videoDetails->clear();
        thumb->setPixmap(Icons::icon("thumbnail").pixmap(32, 32));
        if (!SecurityHelpers::isSafeDownloadUrl(url)) {
            setVideoStatus("download-progress", L("Ready", "준비됨"));
            return;
        }
        if (infoProc.state() != QProcess::NotRunning) infoProc.kill();
        setVideoStatus("download-progress", L("Checking video link…", "영상 링크 확인 중…"));
        QStringList args{QStringLiteral("--ignore-config"), QStringLiteral("--no-warnings"), QStringLiteral("--no-colors"),
                         QStringLiteral("--no-playlist"), QStringLiteral("--skip-download"), QStringLiteral("--dump-single-json")};
        args << url;
        infoProc.setProgram(ytDlpPath());
        infoProc.setArguments(args);
        infoProc.start();
    };
    connect(refreshInfo, &QToolButton::clicked, this, [runInfoLookup] { runInfoLookup(); });
    connect(urlEdit, &QLineEdit::textEdited, this, [&, runInfoLookup] {
        videoFile.clear();  // a new link invalidates any downloaded file
        downloadBtn->setEnabled(true);
        infoDebounce.start();
    });
    connect(&infoDebounce, &QTimer::timeout, this, [runInfoLookup] { runInfoLookup(); });

    connect(&infoProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), &dialog,
            [&, runInfoLookup](int code, QProcess::ExitStatus status) {
        if (status != QProcess::NormalExit || code != 0) {
            setVideoStatus("error", L("Video information unavailable", "영상 정보를 불러올 수 없음"));
            return;
        }
        const QByteArray json = infoProc.readAllStandardOutput();
        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
            setVideoStatus("error", L("Video information unavailable", "영상 정보를 불러올 수 없음"));
            return;
        }
        const QJsonObject video = doc.object();
        const QString title = video.value(QStringLiteral("title")).toString();
        videoTitle->setText(title.isEmpty() ? L("Video information", "영상 정보") : title);
        QStringList details;
        const int w = video.value(QStringLiteral("width")).toInt();
        const int h = video.value(QStringLiteral("height")).toInt();
        if (w > 0 && h > 0) details << QStringLiteral("%1 × %2").arg(w).arg(h);
        const double videoFps = video.value(QStringLiteral("fps")).toDouble();
        if (videoFps > 0) details << L("%1 FPS", "%1 FPS").arg(QString::number(videoFps, 'f', videoFps == int(videoFps) ? 0 : 2));
        const QString duration = video.value(QStringLiteral("duration_string")).toString();
        if (!duration.isEmpty()) details << duration;
        const QString uploader = video.value(QStringLiteral("uploader")).toString();
        if (!uploader.isEmpty()) details << uploader;
        videoDetails->setText(details.join(QStringLiteral("  ·  ")));
        setVideoStatus("download-progress", L("Ready", "준비됨"));
        if (!nameTouched && !title.isEmpty()) name->setText(title);
        // Thumbnail: prefer the poster image.
        QString thumbUrl = video.value(QStringLiteral("thumbnail")).toString();
        if (thumbUrl.isEmpty()) {
            for (const QJsonValue& value : video.value(QStringLiteral("thumbnails")).toArray()) {
                const QString candidate = value.toObject().value(QStringLiteral("url")).toString();
                if (!candidate.isEmpty()) thumbUrl = candidate;
            }
        }
        if (thumbReply) {
            thumbReply->abort();
            thumbReply = nullptr;
        }
        // The thumbnail URL comes from the video's metadata: untrusted (EX-1 / SSRF). getUntrusted
        // refuses private/loopback/metadata targets, also after redirects, and caps the size.
        QNetworkReply* reply = thumbUrl.isEmpty()
            ? nullptr
            : SecurityHelpers::getUntrusted(net, thumbUrl, SecurityHelpers::kMaxUntrustedImageBytes);
        if (reply) {
            thumbReply = reply;
            connect(reply, &QNetworkReply::finished, &dialog, [reply, thumb] {
                const QByteArray data = reply->readAll();
                const bool ok = reply->error() == QNetworkReply::NoError && data.size() <= SecurityHelpers::kMaxUntrustedImageBytes;
                reply->deleteLater();
                QPixmap pm;
                if (ok && pm.loadFromData(data)) {
                    thumb->setText(QString());
                    thumb->setPixmap(pm.scaled(thumb->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
                }
            });
        }
        Q_UNUSED(runInfoLookup);
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->setObjectName("DialogButtons");
    auto* okBtn = buttons->button(QDialogButtonBox::Ok);
    okBtn->setText(L("Create", "만들기"));
    okBtn->setObjectName("CreateButton");
    okBtn->setFixedSize(120, 36);
    auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel);
    cancelBtn->setText(L("Cancel", "취소"));
    cancelBtn->setObjectName("CancelButton");
    cancelBtn->setFixedSize(96, 36);
    footerLayout->addWidget(buttons);

    // Download: yt-dlp with progress; when thenAccept is true the dialog accepts afterwards.
    auto runDownload = [&](bool thenAccept) {
        const QString rawUrl = urlEdit->text().trimmed();
        if (!SecurityHelpers::isSafeDownloadUrl(rawUrl)) {
            downloading = false;
            okBtn->setEnabled(true);
            downloadBtn->setEnabled(true);
            setVideoStatus("error", L("Enter a valid http or https video link.", "올바른 http 또는 https 영상 링크를 입력하세요."));
            return;
        }
        downloading = true;
        downloadCancelled = false;
        okBtn->setEnabled(false);
        downloadBtn->setEnabled(false);
        dlBuffer.clear();
        setVideoStatus("download-progress", L("Downloading…", "다운로드 중…"));
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        QDir().mkpath(dir);
        QStringList args{QStringLiteral("--ignore-config"), QStringLiteral("--encoding"), QStringLiteral("UTF-8"),
                         QStringLiteral("--newline"), QStringLiteral("--no-playlist"), QStringLiteral("--progress"),
                         QStringLiteral("--progress-delta"), QStringLiteral("1"), QStringLiteral("--progress-template"),
                         QStringLiteral("download:CHARONOS_PROGRESS:%(progress._percent_str)s|%(progress._speed_str)s|%(progress._eta_str)s"),
                         QStringLiteral("-f"), QStringLiteral("bv*+ba/best"), QStringLiteral("--merge-output-format"),
                         QStringLiteral("mp4/mkv"), QStringLiteral("--print"),
                         QStringLiteral("after_move:CHARONOS_FILE:%(filepath)s"), QStringLiteral("-o"),
                         QDir(dir).filePath(QStringLiteral("%(title).200B [%(id)s].%(ext)s"))};
        const QString appFfmpeg = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ffmpeg.exe"));
        if (QFileInfo::exists(appFfmpeg)) {
            args << QStringLiteral("--ffmpeg-location") << appFfmpeg;
        } else {
            const QString systemFfmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
            if (!systemFfmpeg.isEmpty()) args << QStringLiteral("--ffmpeg-location") << systemFfmpeg;
        }
        args << rawUrl;
        dlProc.setProgram(ytDlpPath());
        dlProc.setArguments(args);
        dlProc.setWorkingDirectory(dir);
        QEventLoop loop(&dialog);
        connect(&dlProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), &loop, [&](int code, QProcess::ExitStatus status) {
            dlBuffer += dlProc.readAllStandardOutput();
            for (const QByteArray& line : dlBuffer.split('\n')) {
                const QByteArray trimmed = line.trimmed();
                if (trimmed.startsWith("CHARONOS_FILE:"))
                    videoFile = QString::fromUtf8(trimmed.mid(14)).trimmed();
            }
            dlBuffer.clear();
            const bool ok = status == QProcess::NormalExit && code == 0 && !videoFile.isEmpty() && QFileInfo::exists(videoFile);
            downloading = false;
            okBtn->setEnabled(true);
            downloadBtn->setEnabled(true);
            if (downloadCancelled) {
                setVideoStatus("download-progress", L("Ready", "준비됨"));
            } else if (ok) {
                setVideoStatus("check", L("Download complete: %1", "다운로드 완료: %1").arg(QFileInfo(videoFile).fileName()));
            } else {
                videoFile.clear();
                setVideoStatus("error", L("Download failed. Check that the link is accessible.", "다운로드에 실패했습니다. 링크에 접근할 수 있는지 확인하세요."));
            }
            loop.quit();
        });
        dlProc.start();
        if (!dlProc.waitForStarted(3000)) {
            downloading = false;
            okBtn->setEnabled(true);
            downloadBtn->setEnabled(true);
            setVideoStatus("error", L("Could not start yt-dlp: %1", "yt-dlp를 실행하지 못했습니다: %1").arg(dlProc.errorString()));
            return;
        }
        loop.exec();
        if (thenAccept && !downloadCancelled && !videoFile.isEmpty()) dialog.accept();
    };
    connect(&dlProc, &QProcess::readyReadStandardOutput, this, [&] {
        dlBuffer += dlProc.readAllStandardOutput();
        while (true) {
            const int end = dlBuffer.indexOf('\n');
            if (end < 0) break;
            const QByteArray line = dlBuffer.left(end).trimmed();
            dlBuffer.remove(0, end + 1);
            if (line.startsWith("CHARONOS_FILE:")) {
                videoFile = QString::fromUtf8(line.mid(14)).trimmed();
                continue;
            }
            if (!line.startsWith("CHARONOS_PROGRESS:")) continue;
            const QList<QByteArray> parts = line.mid(18).split('|');
            QString text = L("Downloading", "다운로드 중");
            if (!parts.isEmpty() && !parts[0].isEmpty()) text += QStringLiteral(" · %1").arg(QString::fromUtf8(parts[0]));
            if (parts.size() > 1 && !parts[1].isEmpty()) text += QStringLiteral(" · %1").arg(QString::fromUtf8(parts[1]));
            if (parts.size() > 2 && !parts[2].isEmpty()) text += QStringLiteral(" · ETA %1").arg(QString::fromUtf8(parts[2]));
            setVideoStatus("download-progress", text);
        }
    });
    connect(downloadBtn, &QPushButton::clicked, this, [&] { runDownload(false); });
    connect(okBtn, &QPushButton::clicked, &dialog, [&] {
        if (downloading) return;
        const bool hasUrl = typeValue == 0 && SecurityHelpers::isSafeDownloadUrl(urlEdit->text().trimmed());
        if (hasUrl && videoFile.isEmpty() && haveDownloader) runDownload(true);
        else dialog.accept();
    });
    connect(cancelBtn, &QPushButton::clicked, &dialog, [&] {
        if (downloading) {
            downloadCancelled = true;
            dlProc.kill();
        } else {
            dialog.reject();
        }
    });

    dialog.setFixedSize(980, 620);
    if (animation) animTypeBtn->setFocus();
    // Cancellation leaves the current project and playback untouched.
    if (dialog.exec() != QDialog::Accepted) return;
    if (!maybeSave()) return;
    stopPlayback();
    if (m_trackJob) m_trackJob->cancel = true;
    setCompareMode(CompareMode::Off);  // flush the outgoing project's canvas before replacing it
    m_media.clear();
    m_audioClips.clear();
    m_timingInfo.clear();
    m_project = Project();
    m_project.timeline.name = name->text().trimmed().isEmpty()
                                  ? (typeValue == 2 ? L("3D Scene 1", "3D 씬 1")
                                     : typeValue == 1 ? L("Canvas 1", "캔버스 1")
                                                      : L("Session 1", "세션 1"))
                                  : name->text().trimmed();
    m_project.ensureSession();  // wrap into a session so Project View shows SESSIONS
    m_layerFocusId = m_project.session().effectiveActiveId();
    invalidateLayerThumbs();
    m_projectPath.clear();
    m_soloId.clear();
    m_activeModel3dId.clear();
    m_compareId.clear();
    m_pending.reset();
    m_shownKey.clear();
    m_shownCompareKey.clear();
    m_lastSourceId.clear();
    m_current = 0;
    m_selectedTrackId.clear();
    m_compareAutoSolo = false;
    m_noteSource.clear();
    m_noteFrame = -1;
    m_noteDirty = false;
    m_graphSignature.clear();
    m_onionVideoFrames.clear();
    if (m_editor) m_editor->clearThumbnails();
    m_undo.clear();
    m_redo.clear();
    m_view->clearFrame();
    m_view->setAnnotations({});
    m_timelineTitle->setText(m_project.timeline.name);
    refreshProjectTree();
    refreshClipList();
    rebuildSequence();
    setDirty(false);
    // A new project starts outside 2D animation mode: the frame strip is only for a soloed Canvas.
    // setSolo() re-opens it below when the new project really is a 2D animation.
    if (m_animDock && !isCanvasSolo()) m_animDock->hide();
    if (typeValue == 2 && m_viewport3dPluginEnabled && m_viewport3d) {
        m_project.timeline.fps = fps3d->value();
        setViewport3dActive(true);
        if (auto* c3d = m_viewport3d->canvas()) {
            c3d->setShowGrid(grid3dCheck->isChecked());
            const int sm = shadingCombo->currentIndex();
            c3d->setShadingMode(sm == 2 ? Viewport3DCanvas::ShadingMode::Wireframe
                              : sm == 1 ? Viewport3DCanvas::ShadingMode::ShadedWireframe
                                        : Viewport3DCanvas::ShadingMode::Shaded);
        }
        const QString scenePath = modelPathEdit->text().trimmed();
        if (!scenePath.isEmpty()) {
            const QString sid = registerModel3DSource(scenePath);
            if (!sid.isEmpty()) {
                openModel3DSource(sid);
            } else {
                QString err;
                if (!m_viewport3d->loadModelFile(scenePath, &err, false) && !err.isEmpty())
                    showToast(err, 4200);
            }
        } else {
            m_viewport3d->loadSamplePrimitive(sampleCombo->currentIndex());
        }
    } else {
        setViewport3dActive(false);
        if (typeValue == 1)
            createCanvas(m_project.timeline.name, QSize(width->value(), height->value()), videoLength->value(), frames->value(), canvasColorValue);
        // A video downloaded here becomes the first source (on the timeline for video review projects).
        if (!videoFile.isEmpty()) importPaths({videoFile}, typeValue == 0);
    }
    // Rebuild every panel from the freshly created project last: createCanvas()/importPaths() may
    // have re-shown docks, and an already-visible Layers/Animation panel would otherwise keep the
    // previous project's rows.
    refreshAllPanels();
    updateResolutionMenu(currentSourceMediaSize());
}

void MainWindow::showSettingsDialog()
{
    QSettings settings;
    QDialog dialog(this);
    dialog.setObjectName("SettingsDialog");
    dialog.setWindowTitle(L("Settings", "설정"));
    dialog.setWindowFlag(Qt::MSWindowsFixedSizeDialogHint);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto makeDivider = [] {
        auto* line = new QFrame;
        line->setObjectName("SettingsDivider");
        line->setFixedHeight(1);
        return line;
    };
    auto makeCard = [](const QString& headingText) {
        auto* card = new QFrame;
        card->setObjectName("SettingsCard");
        auto* v = new QVBoxLayout(card);
        v->setContentsMargins(Ui::space4, Ui::space3 + 2, Ui::space4, Ui::space3 + 2);
        v->setSpacing(Ui::space2 + 2);
        if (!headingText.isEmpty()) {
            auto* lab = new QLabel(headingText, card);
            lab->setObjectName("SectionHeading");
            v->addWidget(lab);
        }
        return std::pair{ card, v };
    };
    auto makeToggle = [](const QString& text, bool checked, const QString& name) {
        auto* c = new QCheckBox(text);
        c->setObjectName(name);
        c->setChecked(checked);
        return c;
    };
    auto makeActionButton = [](const QString& text, const QString& name, const QString& icon, bool danger = false) {
        auto* b = new QPushButton(text);
        b->setObjectName(name);
        b->setFixedHeight(Ui::controlMd);
        b->setMinimumWidth(168);
        b->setCursor(Qt::PointingHandCursor);
        if (danger) b->setProperty("danger", true);
        if (!icon.isEmpty()) {
            b->setIcon(Icons::icon(icon));
            b->setIconSize(QSize(Ui::iconMd, Ui::iconMd));
        }
        return b;
    };
    auto makeActionRow = [&](const QString& titleText, const QString& hintText, const QString& buttonText,
                             const QString& buttonName, const QString& icon, bool danger = false) {
        auto* holder = new QWidget;
        auto* row = new QHBoxLayout(holder);
        row->setContentsMargins(0, 2, 0, 2);
        row->setSpacing(Ui::space4);
        auto* textCol = new QVBoxLayout;
        textCol->setContentsMargins(0, 0, 0, 0);
        textCol->setSpacing(2);
        auto* title = new QLabel(titleText, holder);
        title->setObjectName("PluginRowTitle");
        textCol->addWidget(title);
        if (!hintText.isEmpty()) {
            auto* hint = new QLabel(hintText, holder);
            hint->setObjectName("SettingsHint");
            hint->setWordWrap(true);
            textCol->addWidget(hint);
        }
        auto* button = makeActionButton(buttonText, buttonName, icon, danger);
        row->addLayout(textCol, 1);
        row->addWidget(button, 0, Qt::AlignVCenter);
        return std::pair{ holder, button };
    };
    auto makeRow = [](const QString& keyText, QWidget* field, QWidget* trailing = nullptr) {
        auto* row = new QHBoxLayout;
        row->setContentsMargins(0, 2, 0, 2);
        row->setSpacing(Ui::space3);
        auto* key = new QLabel(keyText);
        key->setObjectName("FormKey");
        key->setFixedWidth(136);
        row->addWidget(key, 0, Qt::AlignVCenter);
        row->addWidget(field, 0, Qt::AlignVCenter);
        if (trailing) row->addWidget(trailing, 0, Qt::AlignVCenter);
        row->addStretch(1);
        auto* holder = new QWidget;
        holder->setLayout(row);
        return holder;
    };
    auto makePage = [] {
        auto* scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto* page = new QWidget;
        auto* v = new QVBoxLayout(page);
        v->setContentsMargins(0, 0, Ui::space2, Ui::space2);
        v->setSpacing(Ui::space3);
        scroll->setWidget(page);
        return std::pair{ scroll, v };
    };

    auto* body = new QWidget;
    auto* bodyRow = new QHBoxLayout(body);
    bodyRow->setContentsMargins(0, 0, 0, 0);
    bodyRow->setSpacing(0);

    auto* sidebar = new QWidget;
    sidebar->setObjectName("TypeSidebar");
    sidebar->setAttribute(Qt::WA_StyledBackground);
    sidebar->setFixedWidth(176);
    auto* navLayout = new QVBoxLayout(sidebar);
    navLayout->setContentsMargins(Ui::space3, Ui::space4, Ui::space3, Ui::space4);
    navLayout->setSpacing(Ui::space1);
    auto* navGroup = new QButtonGroup(&dialog);
    navGroup->setExclusive(true);
    auto makeNav = [&](const QString& text, const QString& icon, int id) {
        auto* b = new QPushButton;
        b->setObjectName("SettingsNav");
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(40);
        auto* row = new QHBoxLayout(b);
        row->setContentsMargins(Ui::space3, 0, Ui::space3, 0);
        row->setSpacing(Ui::space2 + 2);
        auto* ico = new QLabel;
        ico->setAttribute(Qt::WA_TransparentForMouseEvents);
        ico->setPixmap(Icons::icon(icon).pixmap(18, 18));
        row->addWidget(ico);
        auto* lab = new QLabel(text);
        lab->setAttribute(Qt::WA_TransparentForMouseEvents);
        lab->setObjectName("SettingsNavLabel");
        row->addWidget(lab);
        row->addStretch(1);
        navGroup->addButton(b, id);
        return b;
    };
    auto* generalNav = makeNav(L("General", "일반"), "settings", 0);
    auto* appearanceNav = makeNav(L("Appearance", "모양"), "palette", 1);
    auto* playbackNav = makeNav(L("Playback", "재생"), "video", 2);
    auto* advancedNav = makeNav(L("Advanced", "고급"), "graph", 3);
    auto* shortcutsNav = makeNav(L("Shortcuts", "단축키"), "keyboard", 4);
    navLayout->addWidget(generalNav);
    navLayout->addWidget(appearanceNav);
    navLayout->addWidget(playbackNav);
    navLayout->addWidget(advancedNav);
    navLayout->addWidget(shortcutsNav);
    navLayout->addStretch(1);
    bodyRow->addWidget(sidebar);

    auto* right = new QWidget;
    right->setObjectName("CustomizePanel");
    right->setAttribute(Qt::WA_StyledBackground);
    auto* rv = new QVBoxLayout(right);
    rv->setContentsMargins(Ui::dialogMargin + 4, Ui::space4 + 2, Ui::dialogMargin, Ui::space3);
    rv->setSpacing(Ui::space3);

    auto* headerCol = new QVBoxLayout;
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(2);
    auto* titleLabel = new QLabel(L("General", "일반"));
    titleLabel->setObjectName("DialogTitle");
    auto* subtitleLabel = new QLabel(L("Language, startup behavior and default preferences.", "언어, 시작 동작 및 기본 환경설정을 관리합니다."));
    subtitleLabel->setObjectName("SettingsSubtitle");
    headerCol->addWidget(titleLabel);
    headerCol->addWidget(subtitleLabel);
    rv->addLayout(headerCol);
    rv->addWidget(makeDivider());

    auto* stack = new QStackedWidget;
    rv->addWidget(stack, 1);
    bodyRow->addWidget(right, 1);
    layout->addWidget(body, 1);

    auto* footer = new QWidget;
    footer->setObjectName("DialogFooter");
    footer->setAttribute(Qt::WA_StyledBackground);
    footer->setFixedHeight(Ui::dialogFooterHeight);
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(Ui::dialogMargin, 0, Ui::dialogMargin, 0);
    auto* footerHint = new QLabel(L("Changes are saved automatically.", "변경 사항은 자동으로 저장됩니다."));
    footerHint->setObjectName("Muted");
    footerLayout->addWidget(footerHint);
    footerLayout->addStretch(1);
    auto* done = new QPushButton(L("Done", "완료"));
    done->setObjectName("CreateButton");
    done->setFixedSize(112, 34);
    done->setCursor(Qt::PointingHandCursor);
    connect(done, &QPushButton::clicked, &dialog, &QDialog::accept);
    footerLayout->addWidget(done);
    layout->addWidget(footer);

    const QString pageTitles[] = { L("General", "일반"), L("Appearance", "모양"), L("Playback", "재생"), L("Advanced", "고급"), L("Shortcuts", "단축키") };
    const QString pageSubtitles[] = {
        L("Language, startup behavior and default preferences.", "언어, 시작 동작 및 기본 환경설정을 관리합니다."),
        L("Viewer overlays, onion skin and analysis grid options.", "뷰어 오버레이, 어니언 스킨 및 분석 그리드 옵션을 설정합니다."),
        L("Scrubbing, audio playback and export encoding preferences.", "스크러빙, 오디오 재생 및 내보내기 인코딩 설정을 조정합니다."),
        L("Drawing exposure, hardware decoding, cache budget and AI bridge.", "드로잉 모드, 하드웨어 디코딩, 캐시 메모리 및 AI 연동을 설정합니다."),
        L("Search, customize and review keyboard shortcuts.", "단축키를 검색하고 원하는 키로 다시 지정합니다.")
    };
    connect(navGroup, &QButtonGroup::idClicked, &dialog, [&](int id) {
        stack->setCurrentIndex(id);
        titleLabel->setText(pageTitles[id]);
        subtitleLabel->setText(pageSubtitles[id]);
    });
    generalNav->setChecked(true);

    // ---- General ----
    auto [general, gv] = makePage();
    {
        auto [langCard, lv] = makeCard(L("Language", "언어"));
        auto* language = new QComboBox;
        language->setObjectName("SettingsLanguage");
        language->addItem(QStringLiteral("English"), QStringLiteral("en"));
        language->addItem(QStringLiteral("한국어"), QStringLiteral("ko"));
        language->addItem(QStringLiteral("日本語"), QStringLiteral("ja"));
        language->addItem(QStringLiteral("简体中文"), QStringLiteral("zh"));
        language->setFixedSize(260, Ui::controlMd);
        language->setCurrentIndex(std::max(0, language->findData(Lang::code(Lang::current()))));
        lv->addWidget(makeRow(L("Display language", "표시 언어"), language));
        auto* languageHint = new QLabel(L("Changing the language requires a restart.", "언어를 바꾸려면 다시 시작해야 합니다."));
        languageHint->setObjectName("SettingsHint");
        lv->addWidget(languageHint);
        connect(language, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [this, &dialog, language](int) {
            const QString c = language->currentData().toString();
            if (c == Lang::code(Lang::current())) return;
            QSettings().setValue("ui/language", c);
            const Lang::Language target = Lang::fromCode(c);
            QString title = QStringLiteral("Language");
            QString msg = QStringLiteral("CHARONOS will switch to English after a restart. Restart now?");
            if (target == Lang::Korean) {
                title = QStringLiteral("언어");
                msg = QStringLiteral("다시 시작하면 한국어로 바뀝니다. 지금 다시 시작할까요?");
            } else if (target == Lang::Japanese) {
                title = QStringLiteral("言語");
                msg = QStringLiteral("再起動後に日本語へ切り替わります。今すぐ再起動しますか？");
            } else if (target == Lang::Chinese) {
                title = QStringLiteral("语言");
                msg = QStringLiteral("重启后将切换为简体中文。是否立即重启？");
            }
            if (QMessageBox::question(this, title, msg) != QMessageBox::Yes) return;
            if (!maybeSave()) return;
            setDirty(false);
            dialog.accept();
            if (Platform::isAndroid()) { close(); return; }
            QStringList args;
            if (!m_projectPath.isEmpty()) args << m_projectPath;
            QProcess::startDetached(QApplication::applicationFilePath(), args);
            close();
        });
        gv->addWidget(langCard);
    }
    {
        auto [startupCard, sv] = makeCard(L("Startup", "시작"));
        auto* autoUpdate = makeToggle(L("Check for updates at startup", "시작할 때 업데이트 확인"), settings.value("update/autoCheck", true).toBool(), "SettingsAutoUpdate");
        sv->addWidget(autoUpdate);
        connect(autoUpdate, &QCheckBox::toggled, &dialog, [](bool on) { QSettings().setValue("update/autoCheck", on); });
        gv->addWidget(startupCard);
    }
    {
        auto [resetCard, rsv] = makeCard(L("Reset", "초기화"));
        auto [resetRow, reset] = makeActionRow(
            L("Factory reset", "초기 상태로 복원"),
            L("Clear saved preferences and return to first-run defaults. Project files are not deleted.",
              "저장된 환경설정을 지우고 최초 설정으로 되돌립니다. 프로젝트 파일은 삭제되지 않습니다."),
            L("Restore default settings...", "기본 설정으로 복원..."),
            "SettingsFactoryReset", "refresh", true);
        rsv->addWidget(resetRow);
        connect(reset, &QPushButton::clicked, &dialog, [this, &dialog] {
            const QString title = L("Factory Reset", "공장 초기화");
            const QString message = L("This clears CHARONOS preferences and restores first-run setup. Project files are not deleted. Continue?",
                                      "CHARONOS 환경설정을 지우고 최초 설정 상태로 되돌립니다. 프로젝트 파일은 삭제되지 않습니다. 계속할까요?");
            if (QMessageBox::warning(this, title, message, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            if (!maybeSave()) return;
            if (Platform::isAndroid()) {
                QSettings().clear();
                QSettings().sync();
                setDirty(false);
                QApplication::quit();
                return;
            }
            QStringList args;
            if (!m_projectPath.isEmpty()) args << m_projectPath;
            QSettings().clear();
            QSettings().sync();
            setDirty(false);
            if (!QProcess::startDetached(QApplication::applicationFilePath(), args)) {
                QMessageBox::warning(this, title, L("Settings were reset, but CHARONOS could not restart. Please start it again manually.",
                                                    "설정을 초기화했지만 CHARONOS를 다시 시작하지 못했습니다. 직접 다시 실행하세요."));
                return;
            }
            dialog.accept();
            QApplication::quit();
        });
        gv->addWidget(resetCard);
    }
    gv->addStretch(1);

    // ---- Appearance ----
    auto [appearance, av] = makePage();
    {
        auto [viewerCard, vv] = makeCard(L("Viewer", "뷰어"));
        auto* hud = makeToggle(L("Show frame counter overlay (HUD)", "프레임 카운터 표시"), settings.value("view/hud", false).toBool(), "SettingsHud");
        vv->addWidget(hud);
        connect(hud, &QCheckBox::toggled, &dialog, [this](bool on) {
            m_view->setShowHud(on);
            QSettings().setValue("view/hud", on);
            if (m_hudAction) m_hudAction->setChecked(on);
            updateHud();
        });
        auto* onion = makeToggle(L("Show onion skin", "어니언 스킨 표시"), settings.value("onion/on", false).toBool(), "SettingsOnion");
        vv->addWidget(onion);
        connect(onion, &QCheckBox::toggled, &dialog, [this](bool on) { setOnion(on); });
        av->addWidget(viewerCard);
    }
    {
        auto [gridCard, grv] = makeCard(L("Analysis grid", "분석 그리드"));
        auto [gridRow, grid] = makeActionRow(
            L("Composition & guide overlays", "구도 및 가이드 오버레이"),
            L("Configure rule-of-thirds, safe frames, aspect guides and overlay opacity.",
              "삼분할, 세이프 프레임, 비율 가이드 및 오버레이 투명도를 설정합니다."),
            L("Grid settings...", "그리드 설정..."),
            "SettingsGrid", "grid");
        grv->addWidget(gridRow);
        connect(grid, &QPushButton::clicked, &dialog, [this] { gridSettingsDialog(); });
        av->addWidget(gridCard);
    }
    av->addStretch(1);

    // ---- Playback ----
    auto [playback, pv] = makePage();
    {
        auto [videoCard, vv] = makeCard(L("Video", "비디오"));
        auto* endless = makeToggle(L("Endless scrubbing", "무한 스크러빙"), settings.value("endlessScrubbing", true).toBool(), "SettingsEndlessScrubbing");
        vv->addWidget(endless);
        connect(endless, &QCheckBox::toggled, &dialog, [this](bool on) {
            m_endlessScrubbing = on;
            m_view->setEndlessScrubbing(on);
            m_timeline->setEndlessScrubbing(on);
            QSettings().setValue("endlessScrubbing", on);
        });
        auto* skip = makeToggle(L("Skip frames to keep up", "재생 속도 유지 위해 프레임 건너뛰기"), settings.value("realtimePlayback", false).toBool(), "SettingsSkipFrames");
        vv->addWidget(skip);
        connect(skip, &QCheckBox::toggled, &dialog, [this](bool on) {
            m_realtime = on;
            QSettings().setValue("realtimePlayback", on);
            if (m_realtimeAction) m_realtimeAction->setChecked(on);
        });
        pv->addWidget(videoCard);
    }
    {
        auto [audioCard, auv] = makeCard(L("Audio", "오디오"));
        auto* volume = new QSlider(Qt::Horizontal);
        volume->setObjectName("SettingsVolume");
        volume->setRange(0, 100);
        const int volPct = int(std::round(m_volume * 100));
        volume->setValue(volPct);
        volume->setFixedWidth(220);
        auto* volumeValue = new QLabel(QStringLiteral("%1%").arg(volPct));
        volumeValue->setObjectName("SettingsValue");
        volumeValue->setFixedWidth(44);
        volumeValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auv->addWidget(makeRow(L("Volume", "볼륨"), volume, volumeValue));
        connect(volume, &QSlider::valueChanged, &dialog, [this, volumeValue](int v) {
            volumeValue->setText(QStringLiteral("%1%").arg(v));
            setVolume(v / 100.0);
        });
        auto* scrub = makeToggle(L("Scrub audio while stepping", "프레임 이동 시 오디오 재생"), settings.value("audio/scrub", true).toBool(), "SettingsAudioScrub");
        auv->addWidget(scrub);
        connect(scrub, &QCheckBox::toggled, &dialog, [this](bool on) {
            m_scrubAudio = on;
            QSettings().setValue("audio/scrub", on);
        });
        pv->addWidget(audioCard);
    }
    {
        auto [exportCard, exv] = makeCard(L("Export encoding", "내보내기 인코딩"));
        auto* exportCodec = new QComboBox;
        exportCodec->setObjectName("SettingsExportCodec");
        exportCodec->addItem(L("Auto (best for this GPU)", "자동 (이 GPU에 최적)"), QStringLiteral("auto"));
        exportCodec->addItem(QStringLiteral("H.264"), QStringLiteral("h264"));
        exportCodec->addItem(QStringLiteral("H.265 / HEVC"), QStringLiteral("hevc"));
        exportCodec->addItem(QStringLiteral("AV1"), QStringLiteral("av1"));
        exportCodec->setFixedSize(260, Ui::controlMd);
        exportCodec->setCurrentIndex(std::max(0, exportCodec->findData(settings.value("export/codec", "auto").toString())));
        exv->addWidget(makeRow(L("Codec", "코덱"), exportCodec));
        connect(exportCodec, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [exportCodec](int) {
            QSettings().setValue("export/codec", exportCodec->currentData().toString());
        });
        auto* exportHw = makeToggle(L("Prefer hardware encoding (NVENC / QSV / AMF)", "하드웨어 인코딩 우선 (NVENC / QSV / AMF)"),
                                    settings.value("export/hw", true).toBool(), "SettingsExportHardware");
        exv->addWidget(exportHw);
        connect(exportHw, &QCheckBox::toggled, &dialog, [](bool on) { QSettings().setValue("export/hw", on); });
        auto* encodingHint = new QLabel(L("Auto tries AV1 → HEVC → H.264, hardware first, then software. The Export window defaults to this choice.",
                                          "자동은 AV1 → HEVC → H.264 순서로 하드웨어를 먼저, 없으면 소프트웨어를 사용합니다. 내보내기 창의 기본값도 이 설정을 따릅니다."));
        encodingHint->setObjectName("SettingsHint");
        encodingHint->setWordWrap(true);
        exv->addWidget(encodingHint);
        pv->addWidget(exportCard);
    }
    pv->addStretch(1);

    // ---- Advanced ----
    auto [advanced, adv] = makePage();
    {
        auto [editCard, edv] = makeCard(L("Editing", "편집"));
        auto* drawingMode = makeToggle(L("Drawing mode (one-frame exposure)", "드로잉 모드 (한 프레임 노출)"), settings.value("drawing/mode", false).toBool(), "SettingsDrawingMode");
        edv->addWidget(drawingMode);
        connect(drawingMode, &QCheckBox::toggled, &dialog, [this](bool on) {
            m_drawingMode = on;
            QSettings().setValue("drawing/mode", on);
            refreshAnnotations();
            refreshMarks();
        });
        auto* annoAa = makeToggle(L("Smooth annotation edges (anti-aliasing)", "주석 가장자리 부드럽게 (안티에일리어싱)"),
                                  AnnotationPainter::antialiasing(), "SettingsAnnotationAntialiasing");
        annoAa->setToolTip(L("Draws strokes, shapes and text without jagged, stair-step edges. Also applies to exported frames.",
                             "선·도형·글자를 계단 현상 없이 매끄럽게 그립니다. 내보내는 프레임에도 적용됩니다."));
        edv->addWidget(annoAa);
        connect(annoAa, &QCheckBox::toggled, &dialog, [this](bool on) {
            AnnotationPainter::setAntialiasing(on);
            QSettings().setValue(QStringLiteral("annotations/antialiasing"), on);
            m_view->update();
        });
        auto* penOnly = makeToggle(L("Draw with pen only (fingers pan / zoom)", "펜으로만 그리기 (손가락은 이동 / 확대)"), settings.value("touch/penOnly", true).toBool(), "SettingsPenOnly");
        penOnly->setVisible(Platform::isAndroid());
        edv->addWidget(penOnly);
        connect(penOnly, &QCheckBox::toggled, &dialog, [this](bool on) {
            m_view->setPenOnlyDrawing(on);
            QSettings().setValue("touch/penOnly", on);
        });
        adv->addWidget(editCard);
    }
    {
        auto [perfCard, pfv] = makeCard(L("Decoding & Memory", "디코딩 및 메모리"));
        auto* hardware = makeToggle(L("Hardware decoding (NVDEC)", "하드웨어 디코딩 (NVDEC)"), VideoDecoder::hardwareDecodingEnabled(), "SettingsHardwareDecode");
        hardware->setVisible(!Platform::isAndroid());
        pfv->addWidget(hardware);
        connect(hardware, &QCheckBox::toggled, &dialog, [this](bool on) {
            VideoDecoder::setHardwareDecodingEnabled(on);
            QSettings().setValue("decode/hardware", on);
            if (!m_project.sources.isEmpty() &&
                QMessageBox::question(this, L("Hardware Decoding", "하드웨어 디코딩"),
                                      L("Reopen the project's media now with the new setting?", "현재 프로젝트의 미디어를 새 설정으로 다시 열까요?")) == QMessageBox::Yes)
                reloadMedia();
        });
        if (!Platform::isAndroid()) pfv->addWidget(makeDivider());
        auto [cacheRow, cache] = makeActionRow(
            L("Frame cache memory", "프레임 캐시 메모리"),
            L("Adjust the RAM budget used for decoded video frames.", "디코딩된 비디오 프레임에 사용할 RAM 용량을 조정합니다."),
            L("Cache memory...", "캐시 메모리..."),
            "SettingsCache", "graph");
        pfv->addWidget(cacheRow);
        connect(cache, &QPushButton::clicked, &dialog, [this] { changeCacheBudget(); });
        adv->addWidget(perfCard);
    }
#ifndef CHARONOS_LITE
    {
        auto [aiCard, aiv] = makeCard(L("AI assistant", "AI 어시스턴트"));
        auto* mcp = makeToggle(L("Allow AI assistants to connect", "AI 어시스턴트 연결 허용"), settings.value("ai/mcpEnabled", false).toBool(), "SettingsMcp");
        aiv->addWidget(mcp);
        auto* mcpHint = new QLabel(L("Enables the local CHARONOS MCP bridge for external AI tools.", "외부 AI 도구를 위한 로컬 CHARONOS MCP 브리지를 활성화합니다."));
        mcpHint->setObjectName("SettingsHint");
        mcpHint->setWordWrap(true);
        aiv->addWidget(mcpHint);
        connect(mcp, &QCheckBox::toggled, &dialog, [this](bool on) {
            QSettings().setValue("ai/mcpEnabled", on);
            if (on) QSettings().setValue("ai/mcpConsent", true);
            if (!m_mcp) return;
            if (on) m_mcp->start(); else m_mcp->stop();
            showToast(m_mcp->isListening() ? L("CHARONOS MCP server on", "CHARONOS MCP 서버 켜짐") : L("CHARONOS MCP server off", "CHARONOS MCP 서버 꺼짐"));
        });
        adv->addWidget(aiCard);
    }
#endif
    adv->addStretch(1);

    // ---- Shortcuts ----
    auto [shortcuts, shv] = makePage();
    {
        auto [keysCard, kv] = makeCard(L("Keyboard shortcuts", "단축키"));
        auto [hotkeysRow, hotkeys] = makeActionRow(
            L("Customize key bindings", "단축키 편집"),
            L("Search, rebind and reset shortcuts without editing files.", "파일을 수정하지 않고 단축키를 검색하고 다시 지정할 수 있습니다."),
            L("Hotkey manager...", "단축키 관리자..."),
            "SettingsHotkeys", "keyboard");
        kv->addWidget(hotkeysRow);
        connect(hotkeys, &QPushButton::clicked, &dialog, [this] {
            HotkeyManager manager(m_hotkeys, this);
            manager.exec();
        });
        kv->addWidget(makeDivider());
        auto [keysRow, keys] = makeActionRow(
            L("Shortcut reference", "단축키 전체 보기"),
            L("Open the quick reference cheat sheet for all commands.", "모든 명령의 단축키 빠른 참조 목록을 엽니다."),
            L("Keyboard shortcuts", "단축키 목록"),
            "SettingsShortcuts", "help");
        kv->addWidget(keysRow);
        connect(keys, &QPushButton::clicked, &dialog, [this] { showShortcuts(); });
        shv->addWidget(keysCard);
    }
    shv->addStretch(1);


    stack->addWidget(general);
    stack->addWidget(appearance);
    stack->addWidget(playback);
    stack->addWidget(advanced);
    stack->addWidget(shortcuts);
    dialog.setFixedSize(920, 600);
    dialog.exec();
}

void MainWindow::exportDialog()
{
    if (m_seq.total <= 0) return;
    stopPlayback();
    const Loc loc = locate(m_current);
    ExportDialog::Ranges r;
    r.total = m_seq.total;
    r.hasLoop = loopEnabled();
    std::tie(r.loopIn, r.loopOut) = playRange();
    if (loc) {
        r.clipStart = loc.segment->start;
        r.clipEnd = loc.segment->start + loc.segment->count - 1;
        r.clipName = loc.source->displayName();
    }
    r.fps = viewFps();
    r.comparing = m_compareMode != CompareMode::Off && m_media.server(m_compareId) && m_seq.segments.size() == 1;
    r.size = m_soloId.isEmpty() ? canvasSize() : (loc ? QSize(loc.server->info().width, loc.server->info().height) : QSize());
    if (r.comparing && r.size.isValid()) {
        if (m_compareMode == CompareMode::SideBySide || m_compareMode == CompareMode::Grid) r.size.setWidth(r.size.width() * 2);
        if (m_compareMode == CompareMode::TopBottom) r.size.setHeight(r.size.height() * 2);
    }
    r.hasAudio = m_soloId.isEmpty() ? !m_project.timeline.clips.isEmpty() && std::any_of(m_project.timeline.clips.begin(), m_project.timeline.clips.end(), [](const TimelineClip& c) { return c.isAudio(); })
                                    : (loc && loc.server->info().hasAudio) || r.comparing;
    // Preview: show the frame fitted to the preview area (not the raw widget with black bars)
    if (loc) {
        QImage preview;
        if (m_compareMode != CompareMode::Off) {
            // Compose the comparison image (same as export)
            FrameServer* bs = m_media.server(m_compareId);
            const FrameCache::Ptr aCached = loc.server->frame(loc.local);
            const FrameCache::Ptr bCached = bs ? bs->frame(compareFrameFor(loc.rawLocal)) : nullptr;
            if (aCached && bCached) {
                const QImage aImg = aCached->toImage();
                const QImage bImg = bCached->toImage();
                if (!aImg.isNull() && !bImg.isNull()) {
                    switch (m_compareMode) {
                    case CompareMode::Grid:  // exported as A | B
                    case CompareMode::SideBySide: {
                        const int w = aImg.width() + bImg.width(), h = std::max(aImg.height(), bImg.height());
                        preview = QImage(w, h, QImage::Format_ARGB32);
                        preview.fill(Qt::transparent);
                        QPainter p(&preview);
                        p.drawImage(0, 0, aImg);
                        p.drawImage(aImg.width(), 0, bImg);
                        break;
                    }
                    case CompareMode::TopBottom: {
                        const int w = std::max(aImg.width(), bImg.width()), h = aImg.height() + bImg.height();
                        preview = QImage(w, h, QImage::Format_ARGB32);
                        preview.fill(Qt::transparent);
                        QPainter p(&preview);
                        p.drawImage(0, 0, aImg);
                        p.drawImage(0, aImg.height(), bImg);
                        break;
                    }
                    case CompareMode::Blend: {
                        preview = aImg.copy();
                        QPainter p(&preview);
                        p.setOpacity(0.5);
                        p.drawImage(0, 0, bImg);
                        break;
                    }
                    case CompareMode::Wipe:
                    default: {
                        preview = aImg.copy();
                        QPainter p(&preview);
                        const int split = int(preview.width() * m_view->wipe());
                        if (split > 0 && split < preview.width())
                            p.drawImage(QRect(split, 0, preview.width() - split, preview.height()), bImg,
                                        QRect(split, 0, preview.width() - split, preview.height()));
                        break;
                    }
                    }
                    // Draw compare canvas annotations on the preview
                    if (!preview.isNull()) {
                        QPainter p(&preview);
                        p.setRenderHint(QPainter::Antialiasing);
                        const QSizeF aSize(aImg.width(), aImg.height());
                        for (const Source::Entry& e : m_compareSource.renderable(int(loc.rawLocal), m_drawingMode))
                            AnnotationPainter::paint(p, m_compareSource.evaluated(*e.annotation, int(loc.rawLocal)), aSize, 1.0, false);
                    }
                }
            }
        } else {
            const FrameCache::Ptr cached = loc.server->frame(loc.local);
            if (cached) {
                preview = cached->toImage();
                // Draw source annotations on the preview
                if (!preview.isNull()) {
                    QPainter p(&preview);
                    p.setRenderHint(QPainter::Antialiasing);
                    for (const Source::Entry& e : loc.source->renderable(int(loc.rawLocal), m_drawingMode))
                        AnnotationPainter::paint(p, loc.source->evaluated(*e.annotation, int(loc.rawLocal)), preview.size(), 1.0, false);
                }
            }
        }
        if (!preview.isNull())
            r.preview = preview.scaled(QSize(480, 270), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (m_filter.enabled()) r.filterName = AnalysisFilter::name(m_filter.mode);
    r.suggestedName = m_soloId.isEmpty()
                          ? (m_projectPath.isEmpty() ? QStringLiteral("timeline") : QFileInfo(m_projectPath).completeBaseName())
                          : QFileInfo(loc.source->displayName()).completeBaseName();
    ExportDialog dlg(r, this);
    if (dlg.exec() != QDialog::Accepted) return;

    ExportJob job;
    job.format = dlg.format();
    job.output = dlg.output();
    job.hardware = QSettings().value("export/hw", true).toBool();
    job.project = m_project;
    job.sequence = m_seq;
    std::tie(job.first, job.last) = dlg.range();
    job.fps = dlg.fps();
    job.scale = dlg.scale();
    job.margin = dlg.margin();
    if (dlg.includeOutside() && job.notes) {
        // Calculate the tightest margin that contains every annotation overflowing the video.
        // Avoids wasting space on a fixed margin while ensuring no annotation is clipped.
        double maxOverflow = 0.0;
        for (const Source& s : m_project.sources) {
            FrameServer* srv = m_media.server(s.id);
            if (!srv) continue;
            const QSizeF vs(srv->info().width, srv->info().height);
            if (vs.isEmpty()) continue;
            for (const auto& [key, list] : s.annotations) {
                for (const Annotation& a : list) {
                    const QRectF box = AnnotationPainter::outline(s.evaluated(a, key), vs).boundingRect();
                    if (box.isEmpty()) continue;
                    maxOverflow = std::max({maxOverflow,
                        std::max(0.0, -box.left() / vs.width()),
                        std::max(0.0, (box.right() - vs.width()) / vs.width()),
                        std::max(0.0, -box.top() / vs.height()),
                        std::max(0.0, (box.bottom() - vs.height()) / vs.height())});
                }
            }
        }
        job.margin = std::max(job.margin, maxOverflow);
    }
    job.notes = dlg.notes();
    job.includeOutside = dlg.includeOutside();
    job.explicitNotesOnly = m_drawingMode;
    job.caption = dlg.caption();
    job.tracks = dlg.tracks();
    job.trackRange = trailFrames();
    job.audio = dlg.audio();
    job.audioClips = m_audioClips;
    if (dlg.filter()) {
        job.filter = m_filter;
        job.filterThreshold = effectiveThreshold();
        for (auto it = m_plates.begin(); it != m_plates.end(); ++it)
            if (it.value()) job.plates[it.key()] = it.value()->toImage();
    }
    if (m_soloId.isEmpty() && !dlg.comparison()) {
        // The multi-track timeline as the viewer shows it: layers per frame, the sound mix.
        job.timeline = true;
        job.canvas = canvasSize();
        job.timelineFps = std::max(1.0, m_project.timeline.fps);
        job.mix = timelineMix();
        job.layers.reserve(size_t(job.frameCount()));
        for (int64_t g = job.first; g <= job.last; ++g) {
            const Sequence::Segment* seg = m_seq.at(g);
            std::vector<ExportJob::Layer> frame;
            for (const PlacedLayer& p : visibleLayers(g)) {
                ExportJob::Layer l;
                l.sourceId = p.clip->sourceId;
                l.local = p.local;
                // Stretch to fill the canvas — no letterboxing regardless of source aspect ratio.
                const QSize canvas = canvasSize();
                const QSizeF media(p.server->info().width, p.server->info().height);
                if (!media.isEmpty() && canvas.isValid()) {
                    const double sx = canvas.width() / media.width();
                    const double sy = canvas.height() / media.height();
                    const QSizeF size(canvas.width() * p.clip->scale, canvas.height() * p.clip->scale);
                    const QPointF centre(canvas.width() / 2.0 + p.clip->posX * canvas.width(),
                                         canvas.height() / 2.0 + p.clip->posY * canvas.height());
                    l.rect = QRectF(centre - QPointF(size.width() / 2, size.height() / 2), size);
                } else {
                    l.rect = p.rect;
                }
                l.adjust = fxAt(p.clip, p.clip->sourceId, p.local);
                l.opacity = p.clip->opacity * adjust::opacityFactor(l.adjust);
                l.blend = p.clip->blend;
                l.primary = seg && p.clip->uid == seg->clipId;
                frame.push_back(l);
            }
            job.layers.push_back(std::move(frame));
        }
        // Annotation lanes switched off stay out of the export too.
        bool hidden = false;
        for (const TrackState& t : m_project.timeline.noteTracks) hidden = hidden || !t.visible;
        if (hidden)
            for (const Source& s : m_project.sources) {
                const QHash<QString, int> lanes = noteLanes(s);
                for (auto it = lanes.begin(); it != lanes.end(); ++it)
                    if (!m_project.timeline.noteTracks.value(it.value()).visible) job.hiddenNotes[s.id].insert(it.key());
            }
    }
    if (dlg.comparison()) {
        using Layout = ExportJob::Compare::Layout;
        auto& c = job.compare;
        c.layout = m_compareMode == CompareMode::Wipe         ? Layout::Wipe
                   : m_compareMode == CompareMode::SideBySide || m_compareMode == CompareMode::Grid ? Layout::SideBySide
                   : m_compareMode == CompareMode::TopBottom  ? Layout::TopBottom
                                                              : Layout::Blend;
        c.sourceId = m_compareId;
        c.wipe = m_view->wipe();
        c.audioFromB = compareAudioFromB();
        c.audioBoth = compareAudioBoth();
        const MediaInfo& bi = m_media.server(m_compareId)->info();
        const int64_t count = m_seq.segments.front().count;
        for (int64_t i = 0; i <= count; ++i) {
            if (i < count) c.bFrame.push_back(compareFrameFor(i));
            c.bTime.push_back(compareClockFor(i));
        }
    }
    if (!job.isSequence() && QFileInfo::exists(job.output) &&
        QMessageBox::question(this, L("Overwrite", "덮어쓰기"), L("%1 already exists. Overwrite?", "%1 파일이 이미 있습니다. 덮어쓸까요?").arg(QFileInfo(job.output).fileName())) != QMessageBox::Yes)
        return;
    // Only remove a file this run created: never delete a pre-existing output, and never delete
    // a source movie when the output path happens to be one (the guard in runExport rejects it).
    const bool outputExisted = QFileInfo::exists(job.output);

    std::atomic<int64_t> done{ 0 };
    std::atomic<bool> cancel{ false };
    QString error;
    QString usedCodec;
    bool usedFallback = false;
    bool ok = false;
    QThread* worker = QThread::create([&] {
        // An exception escaping a QThread ends the process; turn it into an export error instead.
        try {
            ok = runExport(job, done, cancel, &error, &usedCodec, &usedFallback);
        } catch (const std::exception& e) {
            ok = false;
            error = L("Export stopped: %1 (try a smaller size or shorter range)", "내보내기 중단: %1 (크기나 범위를 줄여 보세요)").arg(QString::fromLocal8Bit(e.what()));
        }
    });

    QProgressDialog progress(L("Exporting...", "내보내는 중..."), L("Cancel", "취소"), 0, int(job.frameCount()), this);
    progress.setWindowTitle(L("Export", "내보내기"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setMinimumWidth(380);
    QElapsedTimer clock;
    clock.start();
    QTimer poll;
    connect(&poll, &QTimer::timeout, &progress, [&] {
        const int64_t n = done.load();
        progress.setValue(int(n));
        const double secs = clock.elapsed() / 1000.0;
        const double rate = secs > 0 ? n / secs : 0;
        const int remain = rate > 0 ? int((job.frameCount() - n) / rate) : 0;
        progress.setLabelText(L("%1 / %2 frames   ·   %3 fps   ·   %4 s left", "%1 / %2 프레임   ·   %3 fps   ·   남은 시간 %4초")
                                  .arg(n).arg(job.frameCount()).arg(rate, 0, 'f', 1).arg(remain));
    });
    connect(&progress, &QProgressDialog::canceled, &progress, [&] { cancel = true; });
    connect(worker, &QThread::finished, &progress, &QProgressDialog::reset);
    worker->start();
    poll.start(100);
    progress.exec();
    worker->wait();
    delete worker;
    poll.stop();
    progress.hide();
    QApplication::processEvents();

    if (!ok && !job.isSequence() && !outputExisted) QFile::remove(job.output);  // don't leave a truncated new movie behind
    if (ok) {
        const QString codec = usedCodec.isEmpty() ? QString() : QStringLiteral(" · %1").arg(usedCodec);
        if (usedFallback)
            showToast(L("Preferred codec unavailable; exported with %1", "선호 코덱을 사용할 수 없어 %1로 내보냈습니다").arg(usedCodec), 4000);
        else
            showToast(L("Export done · %1 frames · %2 s%3", "내보내기 완료 · %1프레임 · %2초%3")
                          .arg(job.frameCount()).arg(clock.elapsed() / 1000.0, 0, 'f', 1).arg(codec), 4000);
        const QString folder = QFileInfo(job.output).absolutePath();
        if (Platform::isAndroid())
            QMessageBox::information(this, L("Export Done", "내보내기 완료"), QDir::toNativeSeparators(job.output));
        else if (QMessageBox::question(this, L("Export Done", "내보내기 완료"), L("Open the folder?\n%1", "폴더를 열까요?\n%1").arg(QDir::toNativeSeparators(job.output))) == QMessageBox::Yes)
            QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
    } else if (!cancel) {
        qWarning().noquote() << "Export failed:" << error;
        QMessageBox::warning(this, L("Export Failed", "내보내기 실패"), error);
    }
}

void MainWindow::exportCurrentFrame()
{
    stopPlayback();
    m_view->commitEdits();
    const Loc loc = locate(m_current);
    if (!loc) return;

    QImage still;
    Source dialogSource;
    int64_t notesFrame = loc.rawLocal;

    if (m_compareMode != CompareMode::Off) {
        // Compare mode: compose the A+B comparison image (what's shown on screen)
        FrameServer* bs = m_media.server(m_compareId);
        if (!bs) return;
        const FrameCache::Ptr aCached = loc.server->frame(loc.local);
        const int64_t bLocal = compareFrameFor(loc.rawLocal);
        const FrameCache::Ptr bCached = bs->frame(bLocal);
        if (!aCached || !bCached) {
            showToast(L("Decoding frame…", "프레임을 디코딩하는 중입니다"));
            return;
        }
        const QImage aImg = aCached->toImage();
        const QImage bImg = bCached->toImage();
        if (aImg.isNull() || bImg.isNull()) return;

        // Compose based on compare mode
        switch (m_compareMode) {
        case CompareMode::Grid:  // exported as A | B
        case CompareMode::SideBySide: {
            const int w = aImg.width() + bImg.width(), h = std::max(aImg.height(), bImg.height());
            still = QImage(w, h, QImage::Format_ARGB32);
            still.fill(Qt::transparent);
            QPainter p(&still);
            p.drawImage(0, 0, aImg);
            p.drawImage(aImg.width(), 0, bImg);
            break;
        }
        case CompareMode::TopBottom: {
            const int w = std::max(aImg.width(), bImg.width()), h = aImg.height() + bImg.height();
            still = QImage(w, h, QImage::Format_ARGB32);
            still.fill(Qt::transparent);
            QPainter p(&still);
            p.drawImage(0, 0, aImg);
            p.drawImage(0, aImg.height(), bImg);
            break;
        }
        case CompareMode::Blend: {
            still = aImg.copy();
            QPainter p(&still);
            p.setOpacity(0.5);
            p.drawImage(0, 0, bImg);
            break;
        }
        case CompareMode::Wipe:
        default: {
            still = aImg.copy();
            QPainter p(&still);
            const int split = int(still.width() * m_view->wipe());
            if (split > 0 && split < still.width())
                p.drawImage(QRect(split, 0, still.width() - split, still.height()), bImg,
                            QRect(split, 0, still.width() - split, still.height()));
            break;
        }
        }

        // Apply compare canvas annotations to the composed image (A's coordinate space),
        // respecting layer visibility and opacity.
        if (!still.isNull()) {
            QPainter p(&still);
            p.setRenderHint(QPainter::Antialiasing);
            const Session& cls = layerSession();
            for (const Source::Entry& e : m_compareSource.renderable(int(notesFrame), m_drawingMode)) {
                const QString lid = e.annotation->layerId;
                if (!layers::visible(cls, lid)) continue;
                Annotation a = m_compareSource.evaluated(*e.annotation, int(notesFrame));
                a.opacity *= layers::opacity(cls, lid);
                AnnotationPainter::paint(p, a, aImg.size(), 1, false);
            }
        }

        // Use an empty source for the dialog — annotations are already on the image
        dialogSource.id = QStringLiteral("__compare__");
        dialogSource.media.fileName = L("Compare View", "비교 보기");
        dialogSource.fps = loc.source->fps;
        dialogSource.frameCount = loc.server->frameCount();
    } else {
        // Normal mode: export the single source frame
        FrameCache::Ptr cached = loc.server->frame(loc.local);
        if (!cached) {
            showToast(L("Decoding frame…", "프레임을 디코딩하는 중입니다"));
            return;
        }
        still = cached->toImage();
        dialogSource = *loc.source;
        // Layer-aware export: drop hidden layers and fold each layer's opacity into its
        // annotations, so the saved frame matches what the canvas shows.
        dialogSource.annotations.clear();
        const Session& ls = layerSession();
        for (const Source::Entry& e : loc.source->renderable(int(notesFrame), m_drawingMode)) {
            const QString lid = e.annotation->layerId;
            if (!layers::visible(ls, lid)) continue;
            Annotation a = *e.annotation;
            a.opacity *= layers::opacity(ls, lid);
            dialogSource.annotations[int(notesFrame)].append(a);
        }
    }

    if (still.isNull()) {
        showToast(L("Can't convert this frame.", "이 프레임을 변환할 수 없습니다."));
        return;
    }
    const QImage* frame = &still;
    FrameExportDialog dialog(*frame, dialogSource, int(notesFrame), this, trailFrames());
    if (dialog.exec() != QDialog::Accepted) return;
    auto options = dialog.options(); options.trackRange = trailFrames(); options.explicitNotesOnly = m_drawingMode;
    QSettings s;
    const QString base = QFileInfo(dialogSource.displayName()).completeBaseName();
    const QString suffix = QString::fromLatin1(dialog.format());
    QString path = QFileDialog::getSaveFileName(
        this, L("Export Frame", "현재 프레임 저장"),
        QDir(s.value("lastExportDir", QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).toString())
            .filePath(QStringLiteral("%1_%2.%3").arg(base).arg(notesFrame, 4, 10, QChar('0')).arg(suffix)),
        QStringLiteral("%1 (*.%2)").arg(QString::fromLatin1(dialog.format()).toUpper(), suffix));
    if (path.isEmpty()) return;
    if (QFileInfo(path).suffix().isEmpty()) path += "." + suffix;
    // Compare mode: annotations already on the image; use empty source for composeStillFrame
    const Source composeSource = m_compareMode != CompareMode::Off ? Source() : dialogSource;
    const QImage out = composeStillFrame(*frame, composeSource, int(notesFrame), options);
    if (out.isNull()) {
        QMessageBox::warning(this, L("Export Failed", "내보내기 실패"), L("Cannot allocate output image. Reduce the scale or content extent.", "출력 이미지를 만들 수 없습니다. 배율이나 내용의 범위를 줄이세요."));
        return;
    }
    s.setValue("lastExportDir", QFileInfo(path).absolutePath());
    QImageWriter writer(path, dialog.format());
    writer.setQuality(dialog.quality());
    if (dialog.format() == "tif") writer.setCompression(1);
    if (!writer.write(out))
        QMessageBox::warning(this, L("Save Failed", "저장 실패"), writer.errorString());
    else {
        dialog.saveSettings();
        showToast(L("Saved · %1", "저장됨 · %1").arg(QFileInfo(path).fileName()));
    }
}

// ================================================================== view / navigation

void MainWindow::setSolo(const QString& sourceId)
{
    if (!sourceId.isEmpty()) {
        if (const Source* s = m_project.find(sourceId); s && s->media.isModel3D()) {
            openModel3DSource(sourceId);
            return;
        }
    }
    if (isViewport3dActive()) setViewport3dActive(false);
    if (sourceId == m_soloId && !m_seq.segments.isEmpty()) return;
    m_view->commitEdits();
    if (m_pending) commitEdit();
    stopPlayback();
    // keep the playhead on the same clip frame when switching views
    const Loc loc = locate(m_current);
    const QString keepId = loc ? loc.source->id : QString();
    const int64_t keepLocal = loc ? loc.local : 0;
    m_soloId = sourceId;
    m_soloLoop = false;
    // 2D animation workspace: a soloed Canvas opens the animation panels, not the timeline.
    // show()/hide() are idempotent, so an already-open panel keeps the position and size the user
    // chose, and no duplicate is ever created. Viewer-only mode keeps every dock hidden.
    if (!m_viewerOnly) {
        const bool canvasSolo = isCanvasSolo();
        if (canvasSolo) {
            if (m_animDock) m_animDock->show();
            if (m_layerDock) m_layerDock->show();
        } else if (m_animDock) {
            // Leaving 2D animation: the strip is mode-specific, so hide it (its frames are kept).
            m_animDock->hide();
        }
    }
    rebuildSequence();
    int64_t g = m_seq.globalFor(sourceId.isEmpty() ? keepId : sourceId, sourceId == keepId || sourceId.isEmpty() ? keepLocal : 0);
    goToFrame(std::max<int64_t>(0, g));
    refreshProjectTree();
    m_clipList->viewport()->update();
    refreshCompareBar();
}

void MainWindow::rebuildSequence()
{
    if (m_playing) stopPlayback();
    m_seq = Sequence();
    ++m_seqRev;
    if (!m_soloId.isEmpty() && !m_media.server(m_soloId)) m_soloId.clear();
    if (!m_soloId.isEmpty()) {
        // While comparing, run as long as the longer of A and B so B isn't cut off when A ends
        // (A then holds its last frame).
        int64_t count = m_media.server(m_soloId)->frameCount();
        if (m_compareMode != CompareMode::Off) count = std::max(count, compareSpan());
        m_seq.append(m_soloId, count);
    } else {
        m_seq = timelineSequence();
    }
    m_timeline->setFrameCount(m_seq.total);
    QVector<qint64> starts;
    for (const Sequence::Segment& s : m_seq.segments) starts << s.start;
    m_timeline->setSegments(starts);
    m_timeline->setRates(viewFps(), 0);
    refreshWaveform();
    m_shownKey.clear();

    if (m_seq.total <= 0) {
        m_view->clearFrame();
        m_view->setAnnotations({});
        m_view->setPlaceholder(L("Drop media or start File > New Project", "미디어를 놓거나 파일 > 새 프로젝트로 시작하세요"));
        m_clipBar->setClip(QString(), 0, 0);
        m_timeline->setMarks({}, {});
        m_reviewRanges.clear();
        m_reviewKeys.clear();
        m_clipBar->setReviewMarks({}, {});
        updateReadout();
        updateTitle();
        return;
    }
    m_current = std::clamp<int64_t>(m_current, 0, m_seq.total - 1);
    refreshMarks();
    updateLoopUi();
    goToFrame(m_current);
    refreshProperties();
    updateTitle();
    refreshTimelineEditor();
}

Sequence MainWindow::timelineSequence() const
{
    // The multi-track timeline as the viewer plays it: per frame the clip being edited (the top
    // visible one), gaps where no picture is. Offline clips keep their time (shown as gaps).
    return tl::primary(m_project.timeline, lengthFn(), onlineFn());
}

std::pair<int64_t, int64_t> MainWindow::segmentRange(const Sequence::Segment& s)
{
    return { s.sourceFrame(0), s.sourceFrame(s.count - 1) };
}

QVector<qint64> MainWindow::annotatedGlobals() const
{
    QVector<qint64> out;
    for (const Sequence::Segment& s : m_seq.segments)
        if (const Source* src = m_project.find(s.sourceId))
            for (int f : src->annotatedFrames())
                if (const int64_t g = Sequence::globalIn(s, f); g >= 0) out << g;
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

MainWindow::Loc MainWindow::locate(int64_t global)
{
    Loc loc;
    loc.segment = m_seq.at(global);
    if (!loc.segment) return loc;
    loc.source = m_project.find(loc.segment->sourceId);
    loc.server = m_media.server(loc.segment->sourceId);
    // rawLocal is the source frame (trim offset applied); compare mode may run past A's end.
    loc.rawLocal = loc.segment->sourceFrame(std::clamp<int64_t>(global - loc.segment->start, 0, loc.segment->count - 1));
    loc.local = loc.server ? std::clamp<int64_t>(loc.rawLocal, 0, std::max<int64_t>(0, loc.server->frameCount() - 1)) : loc.rawLocal;
    return loc;
}

double MainWindow::compareFps() const
{
    const Source* b = m_project.find(m_compareId);
    return b ? std::max(1.0, b->fps) : viewFps();
}

const MediaInfo* MainWindow::currentInfo() const
{
    const Sequence::Segment* seg = m_seq.at(m_current);
    FrameServer* srv = seg ? m_media.server(seg->sourceId) : nullptr;
    return srv ? &srv->info() : nullptr;
}

double MainWindow::compareTimeFor(int64_t aFrame) const
{
    // Seconds since A's first frame on the playback clock, then the same moment on B's clock.
    const MediaInfo* a = currentInfo();
    FrameServer* bs = m_media.server(m_compareId);
    if (!a || !bs) return 0.0;
    const double played = (a->timeOf(aFrame) - a->startTime()) * std::max(1.0, a->fps) / viewFps();
    return bs->info().startTime() + played + m_compareOffset / std::max(1.0, bs->info().fps);
}

double MainWindow::compareClockFor(int64_t aFrame) const
{
    if (m_compareByTime) return compareTimeFor(aFrame);
    FrameServer* bs = m_media.server(m_compareId);
    if (!bs) return 0.0;
    return bs->info().timeOf(std::max<int64_t>(0, aFrame + m_compareOffset));
}

int64_t MainWindow::compareFrameFor(int64_t aFrame) const
{
    FrameServer* bs = m_media.server(m_compareId);
    if (!bs) return 0;
    // By time: B shows what was on its screen at the same moment (works for different and variable fps).
    const int64_t f = m_compareByTime ? bs->info().frameAt(compareTimeFor(aFrame)) : aFrame + m_compareOffset;
    return std::clamp<int64_t>(f, 0, bs->frameCount() - 1);
}

int64_t MainWindow::compareSpan() const
{
    FrameServer* bs = m_media.server(m_compareId);
    if (!bs) return 0;
    if (!m_compareByTime) return std::max<int64_t>(1, bs->frameCount() - m_compareOffset);
    const MediaInfo& b = bs->info();
    const double bDuration = b.timeOf(b.frameCount) - b.startTime() - m_compareOffset / std::max(1.0, b.fps);
    return std::max<int64_t>(1, int64_t(std::ceil(bDuration * viewFps() - 1e-6)));
}

void MainWindow::goToFrame(int64_t global)
{
    m_justInsertedImageId.clear();  // a frame change ends any pending image placement
    if (isViewport3dActive()) {
        const int total = std::max(1, m_total3dFrames);
        const int f = std::clamp<int>(int(global), 0, total - 1);
        if (f != m_current3dFrame) {
            if (m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->commitEdits();
            if (m_pending) commitEdit();
        }
        m_current = f;
        m_current3dFrame = f;
        if (m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->setAnimationFrame(f);
        if (m_timeline) m_timeline->setCurrent(f);
        updateReadout();

        refreshAnnotations();
        return;
    }
    if (m_seq.total <= 0) return;
    global = std::clamp<int64_t>(global, 0, m_seq.total - 1);
    if (m_stepped && m_playing) {
        m_steppedFrames = playbackBookmarks();
        if (m_steppedFrames.isEmpty()) { stopPlayback(); return goToFrame(global); }
        global = steppedFrameFor(global);
        m_steppedPosition = global;
    }
    if (global != m_current) {
        m_view->commitEdits();
        if (m_pending) commitEdit();
    }
    m_current = global;
    const Loc loc = locate(global);
    if (!loc) {
        if (m_seq.at(global)) showGap(global);
        return;
    }
    const bool onTimeline = m_soloId.isEmpty();

    // Request this frame (and prefetch within the play range clipped to this clip), in source frames.
    const auto [a, b] = playRange();
    const int64_t segEnd = loc.segment->start + loc.segment->count - 1;
    const int64_t lo = loc.segment->sourceFrame(std::max(a, loc.segment->start) - loc.segment->start);
    const int64_t hi = loc.segment->sourceFrame(std::min(b, segEnd) - loc.segment->start);
    loc.server->request(loc.local, m_playing, lo, hi);

    QStringList active{ loc.source->id };
    // Near the end of a clip during playback, warm up the next one (gaps have no picture).
    const int idx = m_seq.indexAt(global);
    if (m_playing && idx + 1 < m_seq.segments.size() && !m_seq.segments[idx + 1].isGap() && segEnd - global < int64_t(viewFps() * 2)) {
        const Sequence::Segment& next = m_seq.segments[idx + 1];
        if (FrameServer* ns = m_media.server(next.sourceId)) {
            if (next.sourceId != loc.source->id)  // the same source split in two keeps one request
                ns->request(next.sourceFrame(0), true, next.sourceFrame(0), next.sourceFrame(std::min<int64_t>(next.count - 1, std::max<int64_t>(0, b - next.start))));
            active << next.sourceId;
        }
    }
    if (m_compareMode != CompareMode::Off) active << m_compareId;
    if (onTimeline)
        for (const QString& id : m_layerSources)
            if (!active.contains(id)) active << id;
    m_media.setActive(active);

    const QSize media(loc.server->info().width, loc.server->info().height);
    if (onTimeline) {
        // The canvas is the timeline's frame; the edited picture sits in it with its clip's transform.
        const QSize canvas = canvasSize();
        m_view->setMediaSize(canvas);
        if (const TimelineClip* clip = m_project.timeline.clip(loc.segment->clipId)) {
            m_view->setPrimaryPlacement(media, placementFor(*clip, media, canvas), float(clip->opacity), clip->blend);
            m_view->setPrimaryAdjust(fxAt(clip, clip->sourceId, loc.local));  // source + clip fx, keyed amounts at this frame
        } else {
            m_view->setPrimaryPlacement({}, {});
            m_view->setPrimaryAdjust({});
        }
    } else {
        // A source on its own (solo / compare): its own adjustments, not a clip's.
        m_view->setMediaSize(media);
        m_view->setPrimaryPlacement({}, {});
        m_view->setPrimaryAdjust(fxAt(nullptr, loc.source->id, loc.local));
    }
    const QString key = loc.source->id + ':' + QString::number(loc.local);
    if (key != m_shownKey) {
        if (FrameCache::Ptr img = loc.server->frame(loc.local)) {
            m_view->setFrame(img);
            m_shownKey = key;
        }
    }
    if (onTimeline) {
        updateLayers(loc);
    } else if (m_view->layerCount() > 0) {
        m_view->setLayers({}, {});
        m_layersKey.clear();
        m_layerSources.clear();
    }
    updateCompareFrame(m_playing);
    refreshAnnotations();
    refreshFilter();
    if (loc.source->id != m_lastSourceId) {  // moved onto another clip
        m_lastSourceId = loc.source->id;
        updateResolutionMenu(media);
        refreshProjectTree();
        m_clipList->viewport()->update();
        refreshProperties();
        updateTitle();
        refreshMotionGraph();
    }
    m_timeline->setCurrent(global);
    m_clipBar->setClip(loc.source->displayName(), loc.segment->count, global - loc.segment->start, loc.segment->start, loc.segment->offset);
    if (m_editor && m_editorDock && m_editorDock->isVisible()) m_editor->setCurrent(m_soloId.isEmpty() ? global : -1);
    updateReadout();
    if (m_graph && m_graphDock && m_graphDock->isVisible()) m_graph->setCurrentFrame(int(loc.rawLocal));
    if (m_notesDock && m_notesDock->isVisible()) syncNoteEditor();
    if (m_fxDock && m_fxDock->isVisible()) refreshFxPanel();
    // Sync Easy 2D Animation frame list selection. Signals are blocked so this never re-enters
    // currentRowChanged -> goToFrame.
    if (m_animList && m_animDock && !m_animDock->isHidden()) {
        const QSignalBlocker block(m_animList);
        for (int i = 0; i < m_animList->count(); ++i) {
            const QListWidgetItem* item = m_animList->item(i);
            if (!item || item->data(Qt::UserRole).typeId() == QMetaType::QString) continue;
            if (item->data(Qt::UserRole).toLongLong() == m_current) {
                if (m_animList->currentRow() != i) m_animList->setCurrentRow(i);
                break;
            }
        }
    }
    // Layer thumbnails show the current frame's content, so they follow the playhead.
    refreshLayerPanel();
}

void MainWindow::step(int delta)
{
    if (m_playing) stopPlayback();
    goToFrame(m_current + delta);
    scrubSound();
}

QVector<qint64> MainWindow::playbackBookmarks() const
{
    QVector<qint64> frames;
    const auto [first, last] = playRange();
    if (m_stepEvery > 1) {
        // "Play on Ns" holds every Nth frame of the play range (animation shot on twos / threes);
        // steppedFrameFor() computes the held frame, this only marks the start.
        frames.append(first);
        return frames;
    }
    for (const auto& seg : m_seq.segments)
        if (const Source* src = m_project.find(seg.sourceId))
            for (int f : src->bookmarkFrames()) {
                const qint64 global = Sequence::globalIn(seg, f);
                if (global >= 0 && global >= first && global <= last) frames.append(global);
            }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

int64_t MainWindow::steppedFrameFor(int64_t position) const
{
    if (m_stepEvery > 1) {
        const int64_t first = playRange().first;
        return first + ((std::max(first, position) - first) / m_stepEvery) * m_stepEvery;
    }
    if (m_steppedFrames.isEmpty()) return position;
    auto it = std::upper_bound(m_steppedFrames.begin(), m_steppedFrames.end(), position);
    return it == m_steppedFrames.begin() ? m_steppedFrames.front() : *std::prev(it);
}

void MainWindow::togglePlay(bool stepped)
{
    if (m_seq.total <= 0 && !(isViewport3dActive() && m_total3dFrames > 1)) return;
    if (m_shuttleTimer.isActive()) {  // Space stops J / L shuttling
        m_shuttleTimer.stop();
        m_shuttle = 0;
        return;
    }
    if (m_playing) {
        stopPlayback();
        return;
    }
    const auto [a, b] = playRange();
    if (m_current < a || m_current >= b) goToFrame(a);
    if (!stepped) m_stepEvery = 0;
    m_steppedFrames = stepped ? playbackBookmarks() : QVector<qint64>{};
    if (stepped && m_steppedFrames.isEmpty()) {
        showToast(L("Add a bookmark inside the playback range first (K).", "재생 범위 안에 북마크를 먼저 추가하세요 (K)."));
        return;
    }
    m_stepped = stepped;
    m_timeline->setStepped(stepped, m_stepEvery > 1 ? L("On %1s", "%1프레임씩").arg(m_stepEvery) : QString());
    if (stepped) { m_audio.stop(); m_audioPlayingId.clear(); }
    m_playing = true;
    m_playTimer.setInterval(std::clamp(int(250.0 / viewFps()), 1, 8));
    m_scrubSoundPending = false;
    m_playBtn->setIcon(Icons::icon("pause"));
    m_clock.start();
    m_nextDueNs = qint64(1e9 / viewFps());
    m_statClock.start();
    m_statFrames = 0;
    goToFrame(m_current);
    m_playTimer.start();
    syncAudio(true);
}

void MainWindow::stopPlayback()
{
    const bool wasPlaying = m_playing;
    m_playing = false;
    m_shuttle = 0;
    m_shuttleTimer.stop();
    m_stepped = false;
    m_stepEvery = 0;
    m_timeline->setStepped(false);
    m_playTimer.stop();
    m_audio.stop();
    m_audioPlayingId.clear();
    m_scrubSoundPending = false;
    if (!wasPlaying) return;
    m_playBtn->setIcon(Icons::icon("play"));
    m_measuredFps = 0;
    m_timeline->setRates(viewFps(), 0);
    goToFrame(m_current);
}

bool MainWindow::audioDrives()
{
    if (timelineAudio()) return m_audio.playingMix();
    if (compareAudioBoth()) return m_audio.playingMix();
    if (!m_audio.isPlaying() || m_audioPlayingId.isEmpty()) return false;
    if (compareAudioFromB()) return m_audioPlayingId == m_compareId;
    const Loc loc = locate(m_current);
    return loc && loc.source->id == m_audioPlayingId;
}

void MainWindow::countShownFrame()
{
    ++m_statFrames;
    const qint64 statNs = m_statClock.nsecsElapsed();
    if (statNs > 500'000'000) {
        m_measuredFps = m_statFrames * 1e9 / statNs;
        m_statFrames = 0;
        m_statClock.restart();
    }
}

void MainWindow::onPlayTick()
{
    if (!m_playing) return;
    if (isViewport3dActive()) {
        const qint64 now = m_clock.nsecsElapsed();
        if (now < m_nextDueNs) return;
        const qint64 frameNs = qint64(1e9 / std::max(1.0, viewFps()));
        const auto [a, b] = playRange();
        const int64_t next = (m_current3dFrame >= b || m_current3dFrame < a) ? a : (m_current3dFrame + 1);
        countShownFrame();
        goToFrame(next);
        m_nextDueNs += frameNs;
        if (now - m_nextDueNs > 3 * frameNs) m_nextDueNs = now + frameNs;
        return;
    }
    if (m_soloId.isEmpty() && !m_stepped) {
        timelineTick();
        return;
    }
    const auto [a, b] = playRange();
    const Loc current = locate(m_current);
    if (!current && !m_stepped) { stopPlayback(); return; }
    // At a loop/seek boundary the requested image may still be decoding. Do not
    // let the soundtrack run ahead while the old image is frozen on screen.
    if (current && m_shownKey != current.source->id + ':' + QString::number(current.local)) {
        m_audio.stop(); m_audioPlayingId.clear();
        current.server->request(current.local, true, current.segment->sourceFrame(0), current.segment->sourceFrame(current.segment->count - 1));
        m_clock.restart(); m_nextDueNs = qint64(1e9 / viewFps());
        return;
    }

    if (m_stepped) {
        const qint64 now = m_clock.nsecsElapsed();
        if (now < m_nextDueNs) return;
        const auto frames = m_stepEvery > 1 ? m_steppedFrames : playbackBookmarks();
        if (frames.isEmpty()) { stopPlayback(); return; }
        m_steppedFrames = frames;
        const qint64 frameNs = qint64(1e9 / viewFps());
        const qint64 steps = m_realtime ? 1 + (now - m_nextDueNs) / frameNs : 1;
        const qint64 first = m_steppedFrames.front();
        const qint64 length = b - first + 1;
        const qint64 position = first + ((std::max<qint64>(first, m_steppedPosition) - first + steps) % length);
        const qint64 shown = steppedFrameFor(position);
        const Loc target = locate(shown);
        if (target && !target.server->isCached(target.local)) { target.server->request(target.local, true, target.segment->sourceFrame(0), target.segment->sourceFrame(target.segment->count - 1)); return; }
        if (!target && !m_seq.at(shown)) return;
        if (shown != m_current) { goToFrame(shown); countShownFrame(); }
        m_steppedPosition = position;
        m_nextDueNs += steps * frameNs;
        if (now - m_nextDueNs > 3 * frameNs) m_nextDueNs = now + frameNs;
        return;
    }

    // With sound, the sound card is the clock: show the frame that is being heard right now.
    // Two independent clocks (timer + audio) drift apart and had to be re-aligned with audible jumps.
    if (audioDrives()) {
        const Loc loc = locate(m_current);
        const MediaInfo& ai = loc.server->info();
        const double nativeFps = std::max(1.0, ai.fps);
        int64_t heardLocal = 0;
        if (compareAudioBoth()) {
            // Both: the mix runs on the sequence clock, and A is the master. A's frames are the
            // sequence frames (compare soloes A with no trim), so the position is A's frame.
            // Bound by the sequence (not A): when B is longer, A holds its last frame. The upper
            // bound is one past the last frame so the Out/loop guard below (heard > limit) fires
            // exactly as the single-A path's MediaInfo::frameAt extrapolation does.
            const double pos = m_audio.position() - m_audioOffsetMs / 1000.0;
            heardLocal = std::clamp<int64_t>(int64_t(std::llround(pos * viewFps())), 0,
                                             std::max<int64_t>(0, m_seq.total));
        } else if (compareAudioFromB()) {
            // B's sound is playing: find the A frame whose B picture is being heard.
            const MediaInfo& bi = m_media.server(m_compareId)->info();
            if (m_compareByTime) {
                const double pos = m_audio.position() - m_audioOffsetMs / 1000.0;
                heardLocal = ai.frameAt(ai.startTime() + (pos - bi.startTime()) * viewFps() / nativeFps);
            } else {
                const double pos = m_audio.position() - m_audioOffsetMs / 1000.0 * (viewFps() / std::max(1.0, bi.fps));
                heardLocal = bi.frameAt(pos);
            }
        } else {
            // Picture = what is being heard, minus the user's output-latency offset (Audio > Audio Offset).
            heardLocal = ai.frameAt(m_audio.position() - m_audioOffsetMs / 1000.0 * (viewFps() / nativeFps));
        }
        const int64_t heard = loc.segment->timing.timed()
            ? loc.segment->start + int64_t(std::floor((ai.timeOf(heardLocal) - loc.segment->timeStart) * loc.segment->timing.fps + 1e-6))
            : loc.segment->start + heardLocal - loc.segment->offset;
        const int64_t segEnd = loc.segment->start + loc.segment->count - 1;
        const int64_t limit = std::min(b, segEnd);
        if (heard > limit && (m_realtime || m_current >= limit)) {
            // Past Out (wrap to In) or past this clip in a timeline (continue with the next one).
            goToFrame(segEnd < b ? segEnd + 1 : a);
            syncAudio(true);
            countShownFrame();
            return;
        }
        // Audio time can advance while the UI is busy. The user's no-skip mode
        // must also apply to the audio clock, including the very first tick.
        // An older/stale device position must never rewind a playing clip.
        if (heard > m_current && heard >= a) {
            const int64_t next = m_realtime ? heard : std::min(heard, m_current + 1);
            const bool catchingUp = next < heard;
            const Loc target = locate(next);
            if (target && target.server->isCached(target.local)) {
                goToFrame(next);
                if (catchingUp) syncAudio(false); // re-anchor only when outside normal jitter tolerance
                countShownFrame();
            } else if (target) {
                m_audio.stop(); m_audioPlayingId.clear();
                goToFrame(next);
                m_clock.restart(); m_nextDueNs = qint64(1e9 / viewFps());
            }
        }
        return;
    }

    const qint64 now = m_clock.nsecsElapsed();
    if (now < m_nextDueNs) return;

    const qint64 frameNs = qint64(1e9 / viewFps());
    const int64_t len = b - a + 1;
    const int64_t steps = m_realtime ? 1 + (now - m_nextDueNs) / frameNs : 1;
    const int64_t base = (m_current < a || m_current > b) ? a - 1 : m_current;
    const int64_t next = a + ((base - a + steps) % len + len) % len;

    const Loc loc = locate(next);
    if (!loc) return;
    if (!loc.server->isCached(loc.local)) {
        loc.server->request(loc.local, true, loc.segment->sourceFrame(0), loc.segment->sourceFrame(loc.segment->count - 1));
        return;
    }
    const bool wrapped = next < m_current;
    goToFrame(next);
    syncAudio(wrapped);  // starts the audio clock as soon as a clip with sound comes up
    m_nextDueNs += steps * frameNs;
    if (now - m_nextDueNs > 3 * frameNs) m_nextDueNs = now + frameNs;
    countShownFrame();
}

void MainWindow::onFrameReady(const QString& id, qint64 index)
{
    const Loc loc = locate(m_current);
    // Other tracks' pictures (and A's previous frame for motion highlight) arrive here too.
    if (loc && m_soloId.isEmpty() && (m_layerSources.contains(id) || (id == loc.source->id && m_layerExtra.contains(index)))) {
        m_layersKey.clear();
        updateLayers(loc);
    }
    if (loc && m_filter.mode == AnalysisFilter::Mode::MotionHighlight && id == loc.source->id && index == loc.local - 1) refreshFilter();
    if (loc && m_filter.usesAutoThreshold() && id == loc.source->id && index == loc.local && !m_otsu.contains(id)) refreshFilter();
    if (loc && loc.source->id == id && loc.local == index) {
        const QString key = id + ':' + QString::number(index);
        if (key != m_shownKey)
            if (FrameCache::Ptr img = loc.server->frame(index)) {
                m_view->setFrame(img);
                m_shownKey = key;
                playPendingScrubSound();
                if (m_playing && !m_stepped && !m_audio.isPlaying()) syncAudio(true);
            }
    }
    if (m_compareMode != CompareMode::Off && id == m_compareId && loc && index == compareFrameFor(loc.rawLocal))
        updateCompareFrame(m_playing);
    else if (m_compareMode == CompareMode::Grid && (id == m_compareExtra[0] || id == m_compareExtra[1]))
        updateCompareFrame(m_playing);
    const int ghostReach = std::max(m_onionVideoBefore, m_onionVideoAfter) * std::max(1, m_onionStep);
    if (m_onion && (!m_playing || m_onionWhilePlaying) && ghostReach > 0 && loc) {
        const bool nearA = id == loc.source->id && std::abs(index - loc.local) <= ghostReach;
        const bool nearB = m_compareMode != CompareMode::Off && id == m_compareId &&
                           std::abs(index - compareFrameFor(loc.rawLocal)) <= ghostReach;
        if (nearA || nearB) refreshAnnotations();
    }
}

std::pair<int64_t, int64_t> MainWindow::playRange() const
{
    const int64_t total = isViewport3dActive() ? int64_t(m_total3dFrames) : m_seq.total;
    const int64_t last = std::max<int64_t>(0, total - 1);
    int64_t in = 0, out = 0;
    if (m_soloId.isEmpty()) {
        in = m_project.timeline.loopIn;
        out = m_project.timeline.loopOut;
    } else {
        in = m_soloIn;
        out = m_soloOut;
    }
    if (loopEnabled() && out >= in) return { std::clamp<int64_t>(in, 0, last), std::clamp<int64_t>(out, 0, last) };
    return { 0, last };
}

bool MainWindow::loopEnabled() const
{
    return m_soloId.isEmpty() ? m_project.timeline.loopEnabled : m_soloLoop;
}

double MainWindow::viewFps() const
{
    if (!m_soloId.isEmpty())
        if (const Source* s = m_project.find(m_soloId)) return std::max(1.0, s->fps);
    return std::max(1.0, m_project.timeline.fps);
}

void MainWindow::setViewFps(double fps)
{
    if (!m_soloId.isEmpty()) {
        if (Source* s = m_project.find(m_soloId)) s->fps = fps;
    } else {
        const double ratio = fps / std::max(1.0, m_project.timeline.fps);
        m_current = std::llround(m_current * ratio);
        m_project.timeline.loopIn = int(std::llround(m_project.timeline.loopIn * ratio));
        m_project.timeline.loopOut = int(std::llround((m_project.timeline.loopOut + 1) * ratio)) - 1;
        editTimeline([&](TimelineDoc& doc) {
            for (TimelineClip& c : doc.clips) {
                if (c.start >= 0) c.start = std::llround(c.start * ratio);
                c.fadeIn = int(std::llround(c.fadeIn * ratio));
                c.fadeOut = int(std::llround(c.fadeOut * ratio));
            }
            doc.fps = fps;
            return true;
        }, L("Timeline Frame Rate", "타임라인 프레임 레이트"));
    }
    setDirty(true);
    m_timeline->setRates(fps, 0);
    if (m_compareMode != CompareMode::Off && !m_soloId.isEmpty()) rebuildSequence();
    invalidateMix();  // the mix is in timeline seconds
    if (m_playing) {
        m_playTimer.setInterval(std::clamp(int(250.0 / fps), 1, 8));
        m_clock.restart();
        m_nextDueNs = qint64(1e9 / fps);
        syncAudio(true);  // new speed
    }
    refreshProperties();
    updateReadout();
}

// ================================================================== compare

void MainWindow::setCompareSource(const QString& id)
{
    if (!m_media.server(id)) return;
    const Loc loc = locate(m_current);
    if (loc && loc.source->id == id) {
        showToast(L("That source is already A. Pick another one for B.", "이미 A인 소스입니다. 다른 소스를 B로 고르세요."));
        return;
    }
    m_view->commitEdits();
    if (m_pending) commitEdit();
    if (id != m_compareId) m_compareOffset = 0;  // a new B starts lined up
    m_compareId = id;
    setCompareMode(m_compareMode == CompareMode::Off ? m_lastCompareMode : m_compareMode);
}

void MainWindow::setCompareSlotSource(int slot, const QString& id)
{
    if (!m_media.server(id)) return;
    if (slot == 1) {
        setCompareSource(id);
        return;
    }
    if (slot < 2 || slot > 3) return;
    m_compareExtra[slot - 2] = id;
    if (m_compareMode != CompareMode::Grid) setCompareMode(CompareMode::Grid);
    updateCompareFrame(m_playing);
}

void MainWindow::showCompareAddMenu(int slot, const QPoint& globalPos)
{
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("CompareAddMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    if (slot == 0) {
        menu->addAction(Icons::icon("import"), L("Import Media...", "미디어 가져오기..."), this, [this] { importDialog(); });
    } else {
        // Videos of the project that are not on screen yet, then a file dialog for a new one.
        const Loc loc = locate(m_current);
        QSet<QString> shown{ m_compareId, m_compareExtra[0], m_compareExtra[1] };
        if (loc) shown.insert(loc.source->id);
        for (const Source& s : m_project.sources) {
            if (s.media.isModel3D() || shown.contains(s.id) || !m_media.server(s.id)) continue;
            const QString id = s.id;
            QAction* a = menu->addAction(Icons::icon(s.media.isSequence() ? "images" : "video"), s.displayName(), this,
                                         [this, slot, id] { setCompareSlotSource(slot, id); });
            a->setObjectName(QStringLiteral("CompareAdd/") + id);
        }
        if (!menu->actions().isEmpty()) menu->addSeparator();
        QAction* open = menu->addAction(Icons::icon("import"), L("Open Video...", "영상 열기..."), this, [this, slot] {
            QSettings s;
            const QStringList files = QFileDialog::getOpenFileNames(this, L("Open Video to Compare", "비교할 영상 열기"),
                                                                    s.value("lastMediaDir").toString(), mediaFilter(false));
            if (files.isEmpty()) return;
            s.setValue("lastMediaDir", QFileInfo(files.first()).absolutePath());
            const QStringList ids = importPaths(files, false);
            for (const QString& id : ids)
                if (m_media.server(id)) return setCompareSlotSource(slot, id);
        });
        open->setObjectName(QStringLiteral("CompareAdd/Open"));
    }
    menu->popup(globalPos);
}

void MainWindow::setCompareByTime(bool byTime)
{
    if (byTime == m_compareByTime) return;
    m_compareByTime = byTime;
    QSettings().setValue("compare/byTime", byTime);
    m_shownCompareKey.clear();
    if (m_compareMode != CompareMode::Off && !m_soloId.isEmpty()) rebuildSequence();
    refreshCompareBar();
    showToast(byTime ? L("B synced by time", "B를 시간으로 맞춤") : L("B synced by frame number", "B를 프레임 번호로 맞춤"));
}

void MainWindow::setCompareOffset(int frames)
{
    if (frames == m_compareOffset) return;
    m_compareOffset = frames;
    m_shownCompareKey.clear();
    if (m_compareMode != CompareMode::Off && !m_soloId.isEmpty()) {
        const int64_t keep = m_current;
        rebuildSequence();  // B's length in A frames changed
        goToFrame(std::min<int64_t>(keep, m_seq.total - 1));
    }
    updateCompareFrame(m_playing);
    refreshAnnotations();
    if (m_playing) syncAudio(true);
    refreshWaveform();
    refreshCompareBar();
}

void MainWindow::refreshCompareBar()
{
    if (!m_compareBar) return;
    const bool on = m_compareMode != CompareMode::Off;
    m_compareBar->setVisible(on);
    if (!on) return;
    QVector<CompareBar::SourceItem> items;
    for (const Source& s : m_project.sources)
        if (!s.media.isModel3D()) items.append({ s.id, s.displayName(), m_media.server(s.id) != nullptr });
    const Loc loc = locate(m_current);
    m_compareBar->setSources(items, loc ? loc.source->id : QString(), m_compareId);
    m_compareBar->setMode(m_compareMode);
    m_compareBar->setSyncByTime(m_compareByTime);
    m_compareBar->setOffset(m_compareOffset);
    m_compareBar->setAudioSource(m_compareAudio == CompareAudio::A ? 1 : m_compareAudio == CompareAudio::B ? 2
                                      : m_compareAudio == CompareAudio::Both ? 3 : 0);
}

void MainWindow::chooseA(const QString& id)
{
    if (m_compareMode != CompareMode::Off && id == m_compareId)
        swapCompare();
    else
        setSolo(id);
    refreshProjectTree();
    refreshClipList();
}

void MainWindow::chooseB(const QString& id)
{
    if (m_compareMode != CompareMode::Off && id == m_compareId)
        setCompareMode(CompareMode::Off);
    else
        setCompareSource(id);
}

void MainWindow::setCompareMode(CompareMode mode)
{
    m_view->commitEdits();
    if (m_pending) commitEdit();
    const Loc cur = locate(m_current);
    if (mode != CompareMode::Off && cur && m_compareId == cur.source->id) m_compareId.clear();  // A and B must differ
    if (mode != CompareMode::Off && !m_media.server(m_compareId)) {
        // Pick another clip automatically: the next one in the project.
        const Loc loc = locate(m_current);
        m_compareId.clear();
        for (const Source& s : m_project.sources)
            if (m_media.server(s.id) && (!loc || s.id != loc.source->id)) {
                m_compareId = s.id;
                break;
            }
        // Item #41 (9): compare also opens with one video (or none): the empty pane shows a "+"
        // that picks or opens the video to compare with.
        if (m_compareId.isEmpty() && m_compareMode == CompareMode::Off)
            showToast(L("Click + to add a video to compare", "+를 눌러 비교할 영상을 추가하세요"), 2500);
    }
    for (QString& extra : m_compareExtra)
        if (!extra.isEmpty() && !m_media.server(extra)) extra.clear();
    // Save current compare canvas to the old mode's storage before switching
    if (m_compareMode != CompareMode::Off && m_project.hasSessions()) {
        const int oldIdx = static_cast<int>(m_compareMode) - 1;
        if (oldIdx >= 0 && oldIdx < 5)
            m_project.session().compareCanvases[oldIdx] = m_compareSource.annotations;
    }
    m_compareMode = mode;
    if (mode == CompareMode::Off) m_compareSource = Source();  // clear compare canvas
    // Load the new mode's compare canvas into the temporary source
    if (mode != CompareMode::Off && m_project.hasSessions()) {
        const int newIdx = static_cast<int>(mode) - 1;
        if (newIdx >= 0 && newIdx < 5) {
            m_compareSource = Source();
            m_compareSource.id = QStringLiteral("__compare_canvas__");
            m_compareSource.media.fileName = L("Compare Canvas", "비교 캔버스");
            m_compareSource.annotations = m_project.session().compareCanvases[newIdx];
            const Loc loc = locate(m_current);
            if (loc) {
                m_compareSource.fps = loc.source->fps;
                m_compareSource.frameCount = loc.server->frameCount();
                m_compareSource.media.width = loc.server->info().width;
                m_compareSource.media.height = loc.server->info().height;
            }
        }
    }
    if (mode != CompareMode::Off) {
        m_lastCompareMode = mode;
        QSettings().setValue("compare/layout", int(mode));
    }
    m_view->setCompareMode(mode);
    if (m_compareBtn) m_compareBtn->setChecked(mode != CompareMode::Off);
    m_shownCompareKey.clear();

    // While comparing, A plays on its own. In timeline view playback would otherwise run on
    // into the next clip (often B itself), so A seemed to play once before B.
    if (mode != CompareMode::Off && m_soloId.isEmpty() && cur) {
        m_compareAutoSolo = true;
        setSolo(cur.source->id);
    } else if (mode == CompareMode::Off && m_compareAutoSolo) {
        m_compareAutoSolo = false;
        setSolo(QString());
    }
    if (!m_soloId.isEmpty()) rebuildSequence();  // length = longer of A and B
    updateCompareFrame(m_playing);
    refreshAnnotations();
    refreshMarks();
    if (m_playing) syncAudio(true);  // compare audio may switch between A and B
    refreshWaveform();
    refreshProjectTree();
    refreshClipList();
    refreshCompareBar();
}

void MainWindow::swapCompare()
{
    if (m_compareMode == CompareMode::Off || m_compareId.isEmpty()) return;
    const Loc loc = locate(m_current);
    if (!loc) return;
    const QString a = loc.source->id;
    const QString b = m_compareId;
    const int64_t local = loc.local;
    m_compareId = a;
    m_soloId.clear();
    stopPlayback();
    m_soloId = b;
    m_compareOffset = -m_compareOffset;  // the same moments stay side by side
    rebuildSequence();
    goToFrame(std::min<int64_t>(local, m_seq.total - 1));
    refreshProjectTree();
    refreshCompareBar();
}

void MainWindow::updateCompareFrame(bool playing)
{
    if (m_compareMode == CompareMode::Off) {
        m_view->setCompareFrame(nullptr, {});
        m_view->setCompareExtra(2, nullptr, {}, {});
        m_view->setCompareExtra(3, nullptr, {}, {});
        return;
    }
    const Loc loc = locate(m_current);
    FrameServer* bs = m_media.server(m_compareId);
    const Source* b = m_project.find(m_compareId);
    // Item #41 (10): C and D of the Grid follow A by time (or by frame number).
    for (int i = 0; i < 2; ++i) {
        FrameServer* cs = m_compareMode == CompareMode::Grid ? m_media.server(m_compareExtra[i]) : nullptr;
        const Source* c = cs ? m_project.find(m_compareExtra[i]) : nullptr;
        const MediaInfo* ai = currentInfo();
        if (!loc || !cs || !c || !ai || cs->frameCount() <= 0) {
            m_view->setCompareExtra(2 + i, nullptr, {}, {});
            continue;
        }
        const double played = (ai->timeOf(loc.rawLocal) - ai->startTime()) * std::max(1.0, ai->fps) / viewFps();
        const int64_t f = std::clamp<int64_t>(m_compareByTime ? cs->info().frameAt(cs->info().startTime() + played) : loc.rawLocal,
                                              0, cs->frameCount() - 1);
        cs->request(f, playing, 0, cs->frameCount() - 1);
        if (FrameCache::Ptr img = cs->frame(f)) m_view->setCompareExtra(2 + i, img, QSize(cs->info().width, cs->info().height), c->displayName());
    }
    if (!loc || !bs || !b) {
        // One video (or none): B stays empty and shows its "+" (Item #41 (9)).
        m_view->setCompareFrame(nullptr, {});
        m_shownCompareKey.clear();
        m_view->setCompareLabels(loc ? loc.source->displayName() : QString(), QString());
        return;
    }
    const int64_t bl = compareFrameFor(loc.rawLocal);
    bs->request(bl, playing, 0, bs->frameCount() - 1);
    m_view->setCompareAdjust(fxAt(nullptr, m_compareId, bl));  // B with its source's own fx
    const QString key = m_compareId + ':' + QString::number(bl);
    if (key != m_shownCompareKey)
        if (FrameCache::Ptr img = bs->frame(bl)) {
            m_view->setCompareFrame(img, QSize(bs->info().width, bs->info().height));
            m_shownCompareKey = key;
        }
    m_view->setCompareLabels(loc.source->displayName(), b->displayName());
}

// ================================================================== annotations

void MainWindow::refreshAnnotations()
{
    if (isViewport3dActive() && m_viewport3d && m_viewport3d->canvas()) {
        QVector<Annotation> items3d;
        if (const Source* s3d = m_project.find(m_activeModel3dId); s3d && s3d->media.isModel3D()) {
            const Session& ls3d = layerSession();
            for (const Source::Entry& e : s3d->renderable(m_current3dFrame, m_drawingMode)) {
                const QString lid = e.annotation->layerId;
                if (!layers::visible(ls3d, lid)) continue;
                Annotation a = s3d->evaluated(*e.annotation, m_current3dFrame);
                a.opacity *= layers::opacity(ls3d, lid);
                if (layers::locked(ls3d, lid)) a.locked = true;
                items3d.append(std::move(a));
            }
        }
        m_viewport3d->canvas()->setAnnotations(items3d);
    }
    QVector<Viewport::Item> items;
    QVector<Viewport::Ghost> ghosts;
    QVector<Viewport::FrameGhost> frameGhosts;
    const Loc loc = locate(m_current);
    if (!loc) {
        m_view->setAnnotations({});
        m_view->setCompareAnnotations({});
        m_view->setOnion({}, {});
        m_view->setTracks({}, 0, {}, 0, false);
        m_view->setPassiveTracks({}, 0);
        refreshTrackingManager();
        return;
    }
    const int local = int(loc.rawLocal);
    // Layer-aware annotation collection: hidden layers are skipped, layer opacity is folded into
    // Annotation::opacity, and a locked layer exports its annotations as locked so the viewport
    // refuses to drag / erase / restyle them.
    const Session& ls = layerSession();
    auto appendLayerAware = [&](const Source& src, QVector<Viewport::Item>& out) {
        for (const Source::Entry& e : src.renderable(local, m_drawingMode)) {
            const QString lid = e.annotation->layerId;
            if (!layers::visible(ls, lid)) continue;
            Annotation a = src.evaluated(*e.annotation, local);
            a.opacity *= layers::opacity(ls, lid);
            if (layers::locked(ls, lid)) a.locked = true;
            out.append({ a, e.inherited });
        }
    };
    // In compare mode, annotations come from the compare canvas (per-mode), not from source A.
    if (m_compareMode != CompareMode::Off)
        appendLayerAware(m_compareSource, items);
    else
        appendLayerAware(*loc.source, items);

    // Onion skin for one side, the way 2D animation packages do it:
    //  - drawings: the previous / next drawings (Keys mode) or whatever is drawn N frames away
    //    (Frames mode, every `step` frames), tinted warm before and cool after;
    //  - video: neighbouring frames before / after, every `step` frames (e.g. on twos), tinted
    //    the same way. Opacity falls off with distance from the nearest ghost.
    // Video ghosts are decoded on purpose (not just picked from the prefetch window).
    const bool showGhosts = m_onion && (!m_playing || m_onionWhilePlaying);
    auto falloff = [this](int n, int total) {
        // nearest = m_onionOpacity, farthest ~ a quarter of it
        if (total <= 1) return m_onionOpacity;
        return m_onionOpacity * (1.0 - 0.75 * double(n) / double(total - 1));
    };
    QVector<int64_t> wantA, wantB;
    // Annotation lanes switched off or locked in the timeline hide / freeze their clips.
    if (m_soloId.isEmpty()) {
        bool hidden = false, frozen = false;
        for (const TrackState& t : m_project.timeline.noteTracks) {
            hidden = hidden || !t.visible;
            frozen = frozen || t.locked;
        }
        if (hidden || frozen) {
            const QHash<QString, int> lanes = noteLanes(*loc.source);
            QVector<Viewport::Item> kept;
            for (Viewport::Item& it : items) {
                const TrackState st = m_project.timeline.noteTracks.value(lanes.value(it.annotation.id, std::max(0, it.annotation.lane)));
                if (!st.visible) continue;
                if (st.locked) it.annotation.locked = true;
                kept << it;
            }
            items = kept;
        }
    }
    if (m_filter.mode == AnalysisFilter::Mode::MotionHighlight && local > 0) wantA << local - 1;
    // Lanes switched off in the timeline hide their ghosts too (same rule as the drawings above).
    QSet<int> hiddenLanes;
    QHash<QString, int> laneOf;
    if (m_soloId.isEmpty()) {
        for (int i = 0; i < m_project.timeline.noteTracks.size(); ++i)
            if (!m_project.timeline.noteTracks[i].visible) hiddenLanes.insert(i);
        if (!hiddenLanes.isEmpty()) laneOf = noteLanes(*loc.source);
    }
    // `notes` is the canvas whose drawings are ghosted (source A, or the compare canvas while
    // comparing, since that is where the user draws); `srv` provides the video ghosts.
    // Before 1.2.9 the ghosts were taken from source A even while comparing, and drawing mode
    // (one-frame exposure) skipped drawing ghosts altogether, so drawn notes never showed as
    // onion skin there.
    auto onion = [&](const Source* notes, FrameServer* srv, int at, int64_t count, int side) {
        const int step = std::max(1, m_onionStep);
        const QColor before = m_onionTint ? m_onionBeforeColor : QColor();
        const QColor after = m_onionTint ? m_onionAfterColor : QColor();
        auto addDrawing = [&](int key, int evalFrame, const QColor& tint, double opacity) {
            const auto it = notes->annotations.find(key);
            if (it == notes->annotations.end()) return;
            for (const Annotation& a : it->second) {
                // Onion-skin ghosts respect layer visibility too, so hiding a layer hides its
                // adjacent-frame previews as well.
                if (!layers::visible(ls, a.layerId)) continue;
                if (!hiddenLanes.isEmpty() && notes == loc.source &&
                    hiddenLanes.contains(laneOf.value(a.id, std::max(0, a.lane)))) continue;
                Annotation g = notes->evaluated(a, evalFrame);
                g.opacity *= layers::opacity(ls, a.layerId);
                ghosts.append({ g, tint, opacity, side });  // invalid tint = own colour
            }
        };
        // Key whose drawing is on screen at frame f: the held key, or in drawing mode only a key
        // drawn on exactly that frame.
        auto keyFor = [&](int f) {
            if (!m_drawingMode) return notes->keyAt(f);
            return notes->annotations.count(f) ? f : -1;
        };
        if (notes) {
            const int shown = keyFor(at);
            if (m_onionMode == 0) {
                const QVector<int> keys = notes->annotatedFrames();  // non-empty keys only
                int n = 0;
                for (auto it = keys.rbegin(); it != keys.rend() && n < m_onionBefore; ++it)
                    if (*it < (shown >= 0 ? shown : at + 1)) addDrawing(*it, *it, before, falloff(n++, m_onionBefore));
                n = 0;
                for (int k : keys)
                    if (k > at && n < m_onionAfter) addDrawing(k, k, after, falloff(n++, m_onionAfter));
            } else {
                // Frames mode: what is on screen d*step frames away, skipping the drawing already shown.
                QSet<int> used{ shown };
                for (int d = 1; d <= m_onionBefore; ++d) {
                    const int f = at - d * step;
                    const int key = f >= 0 ? keyFor(f) : -1;
                    if (key >= 0 && !used.contains(key) && !notes->annotations.at(key).isEmpty()) {
                        used.insert(key);
                        addDrawing(key, f, before, falloff(d - 1, m_onionBefore));
                    }
                }
                for (int d = 1; d <= m_onionAfter; ++d) {
                    const int f = at + d * step;
                    const int key = f < count ? keyFor(f) : -1;
                    if (key >= 0 && !used.contains(key) && !notes->annotations.at(key).isEmpty()) {
                        used.insert(key);
                        addDrawing(key, f, after, falloff(d - 1, m_onionAfter));
                    }
                }
            }
        }
        QVector<int64_t>& want = side == 0 ? wantA : wantB;
        auto addFrame = [&](int64_t f, int n, int total, const QColor& tint) {
            if (f < 0 || f >= count) return;
            want << f;
            if (FrameCache::Ptr img = srv->frame(f))
                frameGhosts.append({ img, falloff(n, total) * 0.75, side, tint, tint.isValid() ? 0.55 : 0.0 });
        };
        // Nearest first: the viewer draws the list back to front so these end up on top.
        for (int d = 1; d <= std::max(m_onionVideoBefore, m_onionVideoAfter); ++d) {
            if (d <= m_onionVideoBefore) addFrame(int64_t(at) - int64_t(d) * step, d - 1, m_onionVideoBefore, before);
            if (d <= m_onionVideoAfter) addFrame(int64_t(at) + int64_t(d) * step, d - 1, m_onionVideoAfter, after);
        }
    };
    if (showGhosts)
        onion(m_compareMode != CompareMode::Off ? &m_compareSource : loc.source, loc.server, local, loc.server->frameCount(), 0);

    QVector<Viewport::Item> bItems;
    // In compare mode, annotations come from the compare canvas (loaded above as `items`).
    // B source annotations are NOT shown — compare mode has its own independent canvas.
    const Source* b = m_compareMode != CompareMode::Off ? m_project.find(m_compareId) : nullptr;
    FrameServer* bs = b ? m_media.server(m_compareId) : nullptr;
    const int bLocal = bs ? int(compareFrameFor(loc.rawLocal)) : 0;
    if (bs && m_compareMode == CompareMode::Off) {
        for (const Source::Entry& e : b->renderable(bLocal, m_drawingMode)) bItems.append({ b->evaluated(*e.annotation, bLocal), e.inherited });
    }
    if (bs && m_compareMode != CompareMode::Off) {
        // B's video ghosts still show, but no B source annotations
        if (showGhosts) onion(nullptr, bs, bLocal, bs->frameCount(), 1);
    }
    // Ask for ghost frames that aren't decoded yet (they arrive through onFrameReady).
    if (wantA != m_onionVideoFrames) {
        m_onionVideoFrames = wantA;
        loc.server->requestExtra(wantA + m_layerExtra);
    }
    if (bs) bs->requestExtra(wantB);
    m_view->setAnnotations(std::move(items));
    m_view->setCompareAnnotations(std::move(bItems));
    m_view->setOnion(std::move(ghosts), std::move(frameGhosts));
    // Tracks: the side being edited can be picked and moved, the other one is just shown.
    const bool onB = bs && m_view->activeSide() == 1;
    const Source& active = onB ? *b : *loc.source;
    m_view->setTracks(active.tracks, onB ? bLocal : local, m_selectedTrackId, trailFrames(), m_trackNumbers);
    if (bs) m_view->setPassiveTracks(onB ? loc.source->tracks : b->tracks, onB ? local : bLocal);
    else m_view->setPassiveTracks({}, 0);
    refreshTrackingManager();
}

void MainWindow::refreshMarks()
{
    QVector<qint64> marks;
    QVector<ReviewRange> ranges;
    m_reviewKeys.clear();
    for (const Sequence::Segment& s : m_seq.segments) {
        const Source* src = m_project.find(s.sourceId);
        if (!src) continue;
        // Everything is keyed by source frame; a trimmed clip shows only its own part.
        for (int f : src->bookmarkFrames())
            if (const int64_t g = Sequence::globalIn(s, f); g >= 0) marks << g;
        for (const auto& r : src->reviewRanges(s.sourceFrame(s.count - 1) + 1)) {
            const qint64 first = std::max<qint64>(r.first, s.sourceFrame(0)), last = std::min<qint64>(r.last, s.sourceFrame(s.count - 1));
            if (first <= last) ranges.append({ Sequence::globalIn(s, first), Sequence::globalIn(s, last) });
        }
        for (const auto& [f, list] : src->annotations)
            if (const int64_t g = Sequence::globalIn(s, f); g >= 0) m_reviewKeys.append(g);
        for (const Track& track : src->tracks)
            for (int f : track.keys)
                if (const int64_t g = Sequence::globalIn(s, f); g >= 0) m_reviewKeys.append(g);
    }
    // While comparing, B's notes show up where the playhead has to be to see them.
    if (m_compareMode != CompareMode::Off && m_seq.segments.size() == 1)
        if (const Source* b = m_project.find(m_compareId); b && m_media.server(m_compareId)) {
            const auto& seg = m_seq.segments.front();
            // Use actual time/FPS mapping; a slow A can skip individual B frames.
            const auto lower = [this, &seg](qint64 f) {
                qint64 lo = 0, hi = seg.count;
                while (lo < hi) {
                    const qint64 mid = lo + (hi - lo) / 2;
                    if (compareFrameFor(mid) < f) lo = mid + 1; else hi = mid;
                }
                return lo;
            };
            for (const auto& r : b->reviewRanges(m_media.server(m_compareId)->frameCount())) {
                const qint64 first = lower(r.first), end = lower(r.last + 1);
                if (first < end) ranges.append({seg.start + first, seg.start + end - 1});
            }
            for (const auto& [f, list] : b->annotations) {
                const qint64 a = compareALocalFor(f);
                if (a >= 0) m_reviewKeys.append(seg.start + a);
            }
            for (const auto& track : b->tracks)
                for (int f : track.keys) {
                    const qint64 a = compareALocalFor(f);
                    if (a >= 0) m_reviewKeys.append(seg.start + a);
                }
        }
    std::sort(m_reviewKeys.begin(), m_reviewKeys.end());
    m_reviewKeys.erase(std::unique(m_reviewKeys.begin(), m_reviewKeys.end()), m_reviewKeys.end());
    m_reviewRanges = mergedReviewRanges(std::move(ranges));
    m_timeline->setMarks(m_reviewKeys, marks);
    m_clipBar->setReviewMarks(m_reviewKeys, marks);
    refreshTimelineEditor();  // keys / bookmarks on the clip blocks (no-op while hidden)
}

void MainWindow::jumpReviewKey(int direction)
{
    if (m_playing) stopPlayback();
    auto it = direction > 0 ? std::upper_bound(m_reviewKeys.begin(), m_reviewKeys.end(), m_current)
                            : std::lower_bound(m_reviewKeys.begin(), m_reviewKeys.end(), m_current);
    if (direction > 0) { if (it != m_reviewKeys.end()) goToFrame(*it); }
    else if (it != m_reviewKeys.begin()) goToFrame(*std::prev(it));
}

void MainWindow::loopReviewRange(int64_t frame)
{
    if (!inReviewRange(m_reviewRanges, frame)) {
        showToast(L("Choose a red review range first.", "빨간 주석 / 편집 구간을 먼저 선택하세요."));
        return;
    }
    auto it = std::upper_bound(m_reviewRanges.begin(), m_reviewRanges.end(), frame,
                              [](qint64 f, const ReviewRange& r) { return f < r.first; });
    const ReviewRange range = *std::prev(it);
    const Loc loc = locate(frame);
    if (!loc) return;
    qint64 first = std::max<qint64>(range.first, loc.segment->start);
    qint64 last = std::min<qint64>(range.last, loc.segment->start + loc.segment->count - 1);
    auto key = std::upper_bound(m_reviewKeys.begin(), m_reviewKeys.end(), frame);
    if (key != m_reviewKeys.begin()) first = std::max(first, *std::prev(key));
    if (key != m_reviewKeys.end()) last = std::min(last, *key - 1);
    if (m_playing) stopPlayback();
    goToFrame(first);
    commitLoop({ true, first, last });
}

void MainWindow::beginEdit(const QString& sourceId, int frame)
{
    if (m_pending) {
        if (!m_pending->isTrack && m_pending->sourceId == sourceId && m_pending->frame == frame) return;
        commitEdit();
    }
    // In compare mode, the edit target is m_compareSource (not in m_project.sources)
    const Source* s = (m_compareMode != CompareMode::Off && sourceId == m_compareSource.id)
                          ? &m_compareSource : m_project.find(sourceId);
    if (!s) return;
    Edit e;
    e.sourceId = sourceId;
    e.frame = frame;
    e.before = s->explicitAt(frame);
    m_pending = e;
}

void MainWindow::commitEdit()
{
    if (!m_pending) return;
    ++m_annotationRev;
    // In compare mode, the edit target is m_compareSource (not in m_project.sources)
    Source* s = (m_compareMode != CompareMode::Off && m_pending->sourceId == m_compareSource.id)
                    ? &m_compareSource : m_project.find(m_pending->sourceId);
    if (s) {
        if (m_pending->isTrack) {
            const Track* t = s->track(m_pending->trackId);
            m_pending->trackAfter = t ? std::optional<Track>(*t) : std::nullopt;
        } else {
            m_pending->after = s->explicitAt(m_pending->frame);
        }
    }
    const bool track = m_pending->isTrack;
    const int editedFrame = m_pending->frame;
    m_undo.push_back(*m_pending);
    if (m_undo.size() > 1000) m_undo.removeFirst();
    m_redo.clear();
    m_pending.reset();
    setDirty(true);
    refreshAnnotations();
    refreshMarks();
    // Targeted thumbnail update: only this frame and the frames that inherit from it change. A
    // full rebuild here used to reset the list selection to row 0 (frame 1) while the playhead
    // stayed on the frame the user was drawing on.
    updateAnimThumbs(editedFrame);
    invalidateLayerThumbs();  // per-layer thumbnails depend on the annotations just changed
    refreshLayerPanel();
    if (track) refreshMotionGraph();
}

void MainWindow::commitLayerEdit(const QVector<Layer>& before, const QVector<Layer>& after,
                                 const QString& activeBefore, const QString& activeAfter, bool refreshPanel)
{
    bool same = before.size() == after.size();
    if (same)
        for (qsizetype i = 0; i < before.size(); ++i)
            if (before[i].id != after[i].id || before[i].name != after[i].name ||
                before[i].visible != after[i].visible || before[i].locked != after[i].locked ||
                before[i].opacity != after[i].opacity) { same = false; break; }
    if (same && activeBefore == activeAfter) return;
    Edit e;
    e.isLayer = true;
    e.layersBefore = std::make_shared<QVector<Layer>>(before);
    e.layersAfter = std::make_shared<QVector<Layer>>(after);
    e.activeBefore = activeBefore;
    e.activeAfter = activeAfter;
    m_undo.push_back(e);
    if (m_undo.size() > 1000) m_undo.removeFirst();
    m_redo.clear();
    setDirty(true);
    invalidateLayerThumbs();
    if (refreshPanel) refreshLayerPanel();
    refreshAnnotations();
}

void MainWindow::remapLayerId(const QString& from, const QString& to)
{
    if (from.isEmpty() || from == to) return;
    auto remap = [&](std::map<int, AnnotationList>& keys) {
        for (auto& [frame, list] : keys)
            for (Annotation& a : list)
                if (a.layerId == from) a.layerId = to;
    };
    for (Source& src : m_project.sources) remap(src.annotations);
    if (m_project.hasSessions()) {
        for (Session& s : m_project.sessions) {
            for (Source& src : s.sources) remap(src.annotations);
            for (auto& canvas : s.compareCanvases) remap(canvas);
        }
    }
    remap(m_compareSource.annotations);
}

void MainWindow::applyEdit(const Edit& e, bool forward)
{
    if (e.isSourceFx) {
        if (const auto& stack = forward ? e.fxAfter : e.fxBefore) applySourceFx(e.sourceId, *stack);
        return;
    }
    if (e.isLoop) {
        // A solo source's loop only means something while that source is the one viewed.
        if (e.loopSoloId.isEmpty() || e.loopSoloId == m_soloId) setLoopState(forward ? e.loopAfter : e.loopBefore, e.loopSoloId);
        return;
    }
    if (e.isLayer) {
        const auto& layers = forward ? e.layersAfter : e.layersBefore;
        if (layers) {
            Session& s = layerSession();
            s.layers = *layers;
            const QString wanted = forward ? e.activeAfter : e.activeBefore;
            s.activeLayerId = (!wanted.isEmpty() && s.layer(wanted)) ? wanted
                              : (s.layers.isEmpty() ? QString() : s.layers.first().id);
            m_layerFocusId = s.activeLayerId;
        }
        setDirty(true);
        invalidateLayerThumbs();
        refreshLayerPanel();
        refreshAnnotations();
        return;
    }
    if (e.isTimeline) {
        const auto& doc = forward ? e.docAfter : e.docBefore;
        if (doc) {
            // Clips and track count come back; track switches (mute, solo, eye, lock) stay as they are now.
            TimelineDoc next = m_project.timeline;
            next.clips = doc->clips;
            next.width = doc->width;
            next.height = doc->height;
            if (next.fps != doc->fps) {
                const double ratio = doc->fps / next.fps;
                m_current = std::llround(m_current * ratio);
                next.loopIn = int(std::llround(next.loopIn * ratio));
                next.loopOut = int(std::llround((next.loopOut + 1) * ratio)) - 1;
            }
            next.fps = doc->fps;
            auto merge = [](QVector<TrackState>& now, const QVector<TrackState>& then) {
                QVector<TrackState> out = then;
                for (qsizetype i = 0; i < std::min(now.size(), out.size()); ++i) out[i] = now[i];
                now = out;
            };
            merge(next.videoTracks, doc->videoTracks);
            merge(next.audioTracks, doc->audioTracks);
            merge(next.noteTracks, doc->noteTracks);
            applyTimeline(next);
        }
        setDirty(true);
        return;
    }
    Source* s = (m_compareMode != CompareMode::Off && e.sourceId == m_compareSource.id)
                    ? &m_compareSource : m_project.find(e.sourceId);
    if (!s) return;
    ++m_annotationRev;
    if (e.isNoteClips) {
        const auto& keys = forward ? e.keysAfter : e.keysBefore;
        if (keys) s->annotations = *keys;
        setDirty(true);
        refreshAnnotations();
        refreshMarks();
        refreshAnimPanel();  // keys changed arbitrarily: rebuild, keeping the selection
        return;
    }
    if (e.isNote) {
        const std::optional<QString>& text = forward ? e.noteAfter : e.noteBefore;
        const QString& title = forward ? e.noteTitleAfter : e.noteTitleBefore;
        if (text) s->notes[e.frame] = *text;
        else s->notes.erase(e.frame);
        if (text && !title.isEmpty()) s->noteTitles[e.frame] = title;
        else s->noteTitles.erase(e.frame);
        setDirty(true);
        const int64_t g = m_seq.globalFor(e.sourceId, e.frame, m_seq.indexAt(m_current));
        if (g >= 0 && g != m_current) goToFrame(g);
        m_noteFrame = -1;  // the editor shows the restored text even when the frame didn't change
        m_noteDirty = false;
        syncNoteEditor();
        refreshNotes();
        refreshTimelineEditor();
        return;
    }
    if (e.isTrack) {
        const std::optional<Track>& t = forward ? e.trackAfter : e.trackBefore;
        s->tracks.erase(std::remove_if(s->tracks.begin(), s->tracks.end(), [&](const Track& x) { return x.id == e.trackId; }),
                        s->tracks.end());
        if (t) s->tracks.append(*t);
    } else {
        s->setExplicit(e.frame, forward ? e.after : e.before);
    }
    setDirty(true);
    // Only move the playhead if the change isn't visible from here.
    const Loc loc = locate(m_current);
    const bool visible = (loc && loc.source->id == e.sourceId &&
                          (e.isTrack || e.frame == loc.rawLocal || loc.source->keyAt(int(loc.rawLocal)) == e.frame)) ||
                         (m_compareMode != CompareMode::Off && e.sourceId == m_compareId);
    if (!visible) {
        const int64_t g = m_seq.globalFor(e.sourceId, e.frame, m_seq.indexAt(m_current));
        if (g >= 0) goToFrame(g);
    }
    refreshAnnotations();
    refreshMarks();
    invalidateLayerThumbs();
    refreshLayerPanel();
    if (e.isTrack) refreshMotionGraph();
}

void MainWindow::undo()
{
    flushFxEdit();
    m_view->commitEdits();
    if (m_pending) commitEdit();
    if (m_undo.isEmpty()) return;
    const Edit e = m_undo.takeLast();
    m_redo.push_back(e);
    applyEdit(e, false);
}

void MainWindow::redo()
{
    flushFxEdit();
    if (m_redo.isEmpty()) return;
    const Edit e = m_redo.takeLast();
    m_undo.push_back(e);
    applyEdit(e, true);
}

MainWindow::EditTarget MainWindow::editTarget()
{
    EditTarget t;
    if (isViewport3dActive() && m_viewport3d && m_viewport3d->canvas()) {
        Source* s = ensureActive3DSource();
        if (!s) return t;
        t.source = s;
        t.frame = m_current3dFrame;
        t.size = QSizeF(std::max(1, m_viewport3d->canvas()->width()),
                        std::max(1, m_viewport3d->canvas()->height()));
        t.server = nullptr;
        t.frameCount = std::max(1, s->frameCount > 0 ? s->frameCount : m_total3dFrames);
        return t;
    }
    const Loc loc = locate(m_current);
    if (!loc) return t;
    // In compare mode, always edit the compare canvas (not sources A or B)
    if (m_compareMode != CompareMode::Off) {
        t.source = &m_compareSource;
        t.frame = int(loc.rawLocal);
        t.size = QSizeF(loc.server->info().width, loc.server->info().height);
        t.server = loc.server;
        t.frameCount = loc.server->frameCount();
        return t;
    }
    t.source = loc.source;
    t.frame = int(loc.rawLocal);
    t.size = QSizeF(loc.server->info().width, loc.server->info().height);
    t.server = loc.server;
    t.frameCount = loc.server->frameCount();
    return t;
}

int64_t MainWindow::compareALocalFor(int64_t bFrame) const
{
    const Sequence::Segment* seg = m_seq.at(m_current);
    if (!seg || !m_media.server(m_compareId)) return -1;
    // compareFrameFor only ever moves forward with A, so binary-search it.
    int64_t lo = 0, hi = seg->count;
    while (lo < hi) {
        const int64_t mid = (lo + hi) / 2;
        if (compareFrameFor(mid) < bFrame) lo = mid + 1;
        else hi = mid;
    }
    return lo < seg->count && compareFrameFor(lo) == bFrame ? lo : -1;
}

void MainWindow::clearCurrentFrame()
{
    const EditTarget t = editTarget();
    if (!t) return;
    // Keep the content of locked layers: clearing is an edit, and edits are blocked there.
    const Session& s = layerSession();
    AnnotationList kept;
    for (const Source::Entry& e : t.source->renderable(t.frame, m_drawingMode))
        if (layers::locked(s, e.annotation->layerId)) kept.append(*e.annotation);
    beginEdit(t.source->id, t.frame);
    t.source->setExplicit(t.frame, kept);
    commitEdit();
}

void MainWindow::clearAllInClip()
{
    const EditTarget t = editTarget();
    if (!t || t.source->annotations.empty()) return;
    if (QMessageBox::question(this, L("Clear Clip Annotations", "클립 주석 모두 삭제"),
                              L("Delete all annotations in %1?\nThis can't be undone.", "%1의 주석을 모두 삭제할까요?\n되돌릴 수 없습니다.").arg(t.source->displayName())) != QMessageBox::Yes)
        return;
    // Locked layers survive the clear (same rule as the per-frame clear).
    const Session& s = layerSession();
    for (auto it = t.source->annotations.begin(); it != t.source->annotations.end(); ++it)
        it->second.removeIf([&](const Annotation& a) { return !layers::locked(s, a.layerId); });
    ++m_annotationRev;
    m_undo.erase(std::remove_if(m_undo.begin(), m_undo.end(), [&](const Edit& e) { return e.sourceId == t.source->id && !e.isTrack; }), m_undo.end());
    m_redo.clear();
    setDirty(true);
    refreshAnnotations();
    refreshMarks();
}

void MainWindow::onAnnotationCreated(Annotation a, const QString& layerId)
{
    m_justInsertedImageId.clear();  // drawing something else ends the pending image placement
    const EditTarget t = editTarget();
    if (!t) return;
    // New drawings belong to the layer the user selected in the Layers panel, or to the one an
    // MCP tool named explicitly.
    const QString lid = layerId.isEmpty() ? activeLayerId() : layerId;
    // Lock is a property of the target layer, not of whichever layer happens to be active (an
    // MCP tool may name a different, unlocked layer explicitly).
    if (!lid.isEmpty() && layers::locked(layerSession(), lid)) {
        showToast(L("That layer is locked — unlock it to draw", "해당 레이어가 잠겨 있습니다 — 잠금을 해제하세요"));
        return;
    }
    if (lid.isEmpty()) {
        showToast(L("Create a layer first, then draw on it", "먼저 레이어를 만든 뒤 그리세요"));
        return;
    }
    // A hidden layer is not a valid drawing target: committing there would store an annotation
    // that is filtered out on the next refresh, looking like a lost stroke.
    if (!layers::visible(layerSession(), lid)) {
        showToast(L("The active layer is hidden — show it or select a visible layer", "현재 레이어가 숨겨져 있습니다 — 표시하거나 보이는 레이어를 선택하세요"));
        return;
    }
    a.layerId = lid;
    const int f = t.frame;
    beginEdit(t.source->id, f);
    // Annotation clips: drawn with the same kind at this key = the same clip; otherwise a new one
    // on the lane above what stays visible with it.
    notes::placeNew(*t.source, int(std::max<int64_t>(t.frameCount, t.source->frameCount)), f, a,
                    m_continueDrawing || t.source->explicitAt(f).has_value());
    if (m_continueDrawing)
        t.source->editable(f, m_drawingMode).append(std::move(a));
    else
        t.source->annotations[f].append(std::move(a));  // a new key: earlier drawings stop here
    commitEdit();
}

bool MainWindow::editShownKey(const std::function<void(AnnotationList&)>& fn, bool commit)
{
    const EditTarget t = editTarget();
    if (!t) return false;
    if (t.source->keyAt(t.frame) < 0) return false;
    AnnotationList before;
    for (const auto& e : t.source->renderable(t.frame, m_drawingMode)) before.append(*e.annotation);
    AnnotationList after = before;
    fn(after);
    if (annotationsToJson(before) == annotationsToJson(after)) {
        if (commit && m_pending) commitEdit();
        return true;
    }
    // Copy the held state at the playhead before editing it. Earlier keys and
    // later explicit keys remain intact; this state holds until the next key.
    beginEdit(t.source->id, t.frame);
    t.source->editable(t.frame, m_drawingMode) = std::move(after);
    if (commit) commitEdit();
    else refreshAnnotations();
    return true;
}

void MainWindow::onEraseAt(QPointF mediaPoint, double radius)
{
    const EditTarget t = editTarget();
    if (!t) return;
    if (m_eraserMode == EraserMode::Pixel) {
        erasePixelsAt(mediaPoint, radius);
        return;
    }
    // Object mode: layer-aware, a locked layer's annotations are reported as locked and skipped.
    // Same frame-evaluation rule as the canvas (Hold inherits, Explicit Only does not).
    QVector<Annotation> shown;
    collectLayerAnnotations(*t.source, t.frame, QString(), shown, true, m_drawingMode);
    QSet<QString> hits;
    for (const Annotation& a : shown)
        if (!a.locked && AnnotationPainter::hit(a, t.size, mediaPoint, radius)) hits.insert(a.id);
    if (hits.isEmpty()) return;
    editShownKey([&](AnnotationList& list) {
        list.removeIf([&](const Annotation& a) { return hits.contains(a.id); });
    }, false);
    m_eraseOpen = true;
}

void MainWindow::erasePixelsAt(const QPointF& mediaPoint, double radius)
{
    const EditTarget t = editTarget();
    if (!t) return;
    const QSizeF media(t.size);
    if (media.isEmpty()) return;
    const Session& s = layerSession();
    const double r2 = radius * radius;

    // Strokes are cut into runs of points outside the eraser circle; everything else is removed
    // whole, exactly like object mode (there is no meaningful sub-pixel part of a rectangle).
    editShownKey([&](AnnotationList& list) {
        AnnotationList out;
        out.reserve(list.size());
        for (Annotation& a : list) {
            if (layers::locked(s, a.layerId)) {
                out.append(a);
                continue;
            }
            if (a.type != QLatin1String("stroke")) {
                if (!AnnotationPainter::hit(a, media, mediaPoint, radius)) out.append(a);
                continue;
            }
            const bool hasPressure = a.pressures.size() == a.points.size();
            AnnotationList runs;
            QVector<QPointF> runPoints;
            QVector<float> runPressure;
            bool firstRun = true;
            auto flush = [&] {
                if (runPoints.size() >= 2) {
                    Annotation piece = a;
                    piece.id = firstRun ? a.id : Annotation::newId();
                    firstRun = false;
                    piece.points = runPoints;
                    piece.pressures = hasPressure ? runPressure : QVector<float>();
                    runs.append(piece);
                }
                runPoints.clear();
                runPressure.clear();
            };
            for (qsizetype i = 0; i < a.points.size(); ++i) {
                // Annotation-local normalised point -> media pixels (same mapping as the painter).
                const QPointF p((a.points[i].x() * a.scale + a.tx) * media.width(),
                                (a.points[i].y() * a.scale + a.ty) * media.height());
                const double dx = p.x() - mediaPoint.x(), dy = p.y() - mediaPoint.y();
                if (dx * dx + dy * dy <= r2) {  // inside the eraser: cut here
                    flush();
                    continue;
                }
                runPoints.append(a.points[i]);
                if (hasPressure) runPressure.append(a.pressures[i]);
            }
            flush();
            out += runs;
        }
        list = std::move(out);
    }, false);
    m_eraseOpen = true;
}

void MainWindow::setEraserMode(EraserMode mode, bool persist)
{
    m_eraserMode = mode;
    if (persist) QSettings().setValue("eraser/mode", int(mode));
    showToast(mode == EraserMode::Pixel ? L("Pixel eraser · cuts strokes", "픽셀 지우개 · 획을 잘라 지웁니다")
                                        : L("Object eraser · removes whole annotations", "개체 지우개 · 주석 전체를 지웁니다"),
             1800);
}

void MainWindow::onAnnotationsEdited(QVector<Annotation> modified)
{
    const EditTarget t = editTarget();
    if (!t) return;
    QHash<QString, Annotation> byId;
    for (const Annotation& a : modified) byId.insert(a.id, t.source->evaluated(a, t.frame, true));
    editShownKey([&](AnnotationList& list) {
        for (Annotation& a : list)
            if (byId.contains(a.id)) a = byId.value(a.id);
    });
}

void MainWindow::removeAnnotations(QStringList ids)
{
    if (ids.isEmpty()) return;
    editShownKey([&](AnnotationList& list) { list.removeIf([&](const Annotation& a) { return ids.contains(a.id); }); });
}

const Annotation* MainWindow::firstSelected()
{
    const QStringList ids = m_view->selectedIds();
    if (ids.isEmpty()) return nullptr;
    const EditTarget t = editTarget();
    if (!t) return nullptr;
    for (const Source::Entry& e : t.source->renderable(t.frame, m_drawingMode))
        if (ids.contains(e.annotation->id)) return e.annotation;
    return nullptr;
}

bool MainWindow::applyToSelection(const std::function<void(Annotation&)>& fn)
{
    const QStringList ids = m_view->selectedIds();
    if (ids.isEmpty()) return false;
    // Left uncommitted so a whole slider drag / panel session becomes one undo step.
    return editShownKey([&](AnnotationList& list) {
        for (Annotation& a : list)
            if (ids.contains(a.id) && !a.locked) fn(a);
    }, false);
}

void MainWindow::copySelection()
{
    const QStringList ids = m_view->selectedIds();
    const EditTarget t = editTarget();
    if (ids.isEmpty() || !t) return;
    m_clipboard.clear();
    for (const Source::Entry& e : t.source->renderable(t.frame, m_drawingMode))
        if (ids.contains(e.annotation->id)) {
            Annotation a = t.source->evaluated(*e.annotation, t.frame);
            a.trackId.clear(); // copied notes keep their on-screen position across sources
            m_clipboard.append(a);
        }
    showToast(L("Copied %1 annotation(s)", "주석 %1개 복사").arg(m_clipboard.size()));
}

void MainWindow::pasteClipboard()
{
    const EditTarget t = editTarget();
    if (!t || m_clipboard.isEmpty()) return;
    const QString lid = activeLayerId();
    if (lid.isEmpty() || !layers::visible(layerSession(), lid)) {
        showToast(L("The active layer is hidden — select a visible layer to paste", "현재 레이어가 숨겨져 있습니다 — 보이는 레이어를 선택하세요"));
        return;
    }
    if (layers::locked(layerSession(), lid)) {
        showToast(L("The active layer is locked — unlock it to paste", "현재 레이어가 잠겨 있습니다 — 잠금을 해제하세요"));
        return;
    }
    const int f = t.frame;
    beginEdit(t.source->id, f);
    AnnotationList& list = m_continueDrawing ? t.source->editable(f, m_drawingMode) : t.source->annotations[f];
    QStringList ids;
    for (Annotation a : m_clipboard) {
        a.id = Annotation::newId();
        a.layerId = lid;  // pasted content lands on the active layer
        ids << a.id;
        list.append(a);
    }
    commitEdit();
    setTool(Tool::Select);
    m_view->setSelection(ids);
}

bool MainWindow::timelineHasFocus() const
{
    const QWidget* focus = QApplication::focusWidget();
    return m_editor && m_editorDock && m_editorDock->isVisible() && focus &&
           (focus == m_editorDock || focus == m_editor || m_editor->isAncestorOf(focus));
}

void MainWindow::deleteContextual()
{
    if (timelineHasFocus()) {
        m_editor->deleteSelection(m_editor->ripple());
        return;
    }
    if (m_view->isEditingText()) return;
    if (m_deleteContext == DeleteContext::Sources && deleteSelectedSources()) return;
    if (m_deleteContext == DeleteContext::Notes && deleteListedNote()) return;
    const QStringList ids = m_view->selectedIds();
    if (!ids.isEmpty()) {
        removeAnnotations(ids);
        m_view->clearSelection();
    } else if (!m_selectedTrackId.isEmpty() && (m_view->tool() == Tool::Track || m_view->tool() == Tool::Select)) {
        deleteTrack(m_selectedTrackId);
    }
    // With nothing selected Delete no longer clears the whole frame: that silently destroyed
    // inherited content that belongs to earlier keys. Use the explicit "Clear Frame" action
    // (Edit menu / canvas context menu) when a frame really should be emptied.
}

bool MainWindow::deleteSelectedSources()
{
    if (!m_tree || !m_tree->isVisible()) return false;
    QStringList ids;
    for (QTreeWidgetItem* it : m_tree->selectedItems())
        if (it->data(0, RoleKind).toString() == "source") ids << it->data(0, RoleId).toString();
    if (ids.isEmpty()) return false;
    for (const QString& id : ids) removeSource(id);  // asks first when a source has annotations
    m_deleteContext = DeleteContext::View;
    return true;
}

bool MainWindow::deleteListedNote()
{
    if (!m_notesList || !m_notesDock || !m_notesDock->isVisible()) return false;
    QString id = m_deleteNoteSource;
    int frame = m_deleteNoteFrame;
    if (!m_notesList->cardFor(id, frame)) {
        id = m_notesList->currentSourceId();
        frame = m_notesList->currentFrame();
    }
    if (!m_notesList->cardFor(id, frame)) return false;
    if (id == m_noteSource && frame == m_noteFrame) m_noteDirty = false;
    setNote(id, frame, QString(), QString());  // undoable
    return true;
}

void MainWindow::deleteAnimFrame()
{
    if (m_soloId.isEmpty() || !m_animList) return;
    Source* src = m_project.find(m_soloId);
    if (!src || src->media.kind != MediaRef::Kind::Canvas) return;
    if (src->frameCount <= 1) {
        showToast(L("A canvas must keep at least one frame", "캔버스에는 프레임이 하나 이상 있어야 합니다"));
        return;
    }
    const QListWidgetItem* item = m_animList->currentItem();
    if (!item) return;
    if (item->data(Qt::UserRole).typeId() == QMetaType::QString) return;  // the "+ Add Frame" tile
    const int frame = int(item->data(Qt::UserRole).toLongLong());
    const int last = int(src->frameCount) - 1;
    if (frame < 0 || frame > last) return;
    if (!editNoteClips(src->id, [frame](Source& s, int) { return s.deleteFrame(frame); },
                       L("Delete Frame", "프레임 삭제")))
        return;
    // Shrink the frame source too, then rebuild the sequence so the playhead and the ruler agree.
    if (FrameServer* srv = m_media.server(m_soloId)) srv->setFrameCount(src->frameCount);
    rebuildSequence();
    refreshAnimPanel();
    goToFrame(std::min<int64_t>(frame, src->frameCount - 1));
    showToast(L("Frame %1 deleted", "%1 프레임을 삭제했습니다").arg(frame + 1));
}

void MainWindow::setOnion(bool on)
{
    m_onion = on;
    m_onionBtn->setChecked(on);
    if (m_onionAction) m_onionAction->setChecked(on);
    QSettings().setValue("onion/on", on);
    refreshAnnotations();
    showToast(on ? L("Onion skin on", "어니언 스킨 켜짐") : L("Onion skin off", "어니언 스킨 꺼짐"), 1600);
}

void MainWindow::joinSelectionToTrack(bool detach)
{
    m_view->commitEdits();
    const EditTarget t = editTarget();
    const QStringList ids = m_view->selectedIds();
    if (!t || ids.isEmpty()) {
        showToast(L("Select annotations, then Shift-click a tracking marker and press Ctrl+J.",
                    "주석을 선택하고 Shift+클릭으로 트래킹 마커를 추가 선택한 뒤 Ctrl+J를 누르세요."), 4500);
        return;
    }
    const Track* track = detach ? nullptr : t.source->track(m_selectedTrackId);
    const auto anchor = track ? track->at(t.frame) : std::nullopt;
    if (!detach && !anchor) {
        showToast(L("Select a tracking marker on this frame with Shift-click.", "현재 프레임의 트래킹 마커를 Shift+클릭으로 선택하세요."));
        return;
    }
    editShownKey([&](AnnotationList& list) {
        for (Annotation& a : list) {
            if (!ids.contains(a.id) || a.locked) continue;
            a = t.source->evaluated(a, t.frame);
            a.trackId = detach ? QString() : track->id;
            a.trackAnchor = detach ? QPointF() : *anchor;
        }
    });
    showToast(detach ? L("Detached from track", "트래킹 결합 해제") : L("Joined to track", "트래킹 마커에 결합됨"));
}

bool MainWindow::eventFilter(QObject* obj, QEvent* event)
{
    if (obj == m_bottomBar && event->type() == QEvent::Resize) fitTransportBar();
    if (m_noteEdit && (obj == m_noteEdit || obj == m_noteTitle)) {
        // Frame note editor: Ctrl+Enter saves (Enter too in the title), leaving the editor saves too.
        if (event->type() == QEvent::ShortcutOverride) {
            // The window's own Enter shortcut (confirm image insert) must not take the title's Enter.
            auto* k = static_cast<QKeyEvent*>(event);
            if (k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) {
                event->accept();
                return true;
            }
        }
        if (event->type() == QEvent::KeyPress) {
            auto* k = static_cast<QKeyEvent*>(event);
            if ((k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) && ((k->modifiers() & Qt::ControlModifier) || obj == m_noteTitle)) {
                commitNoteEditor();
                return true;
            }
            if (k->key() == Qt::Key_Escape) {
                m_noteDirty = false;
                m_noteFrame = -1;
                syncNoteEditor();
                m_view->setFocus();
                return true;
            }
        } else if (event->type() == QEvent::FocusOut) {
            QWidget* next = QApplication::focusWidget();
            if (next != m_noteEdit && next != m_noteTitle) commitNoteEditor();  // title <-> body is not leaving
        }
        return QMainWindow::eventFilter(obj, event);
    }
    if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove || event->type() == QEvent::Drop) {
        auto* drop = static_cast<QDropEvent*>(event);
        QStringList paths;
        for (const QUrl& url : drop->mimeData()->urls())
            if (url.isLocalFile()) paths.append(url.toLocalFile());
        if (!paths.isEmpty()) {
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
            if (event->type() == QEvent::Drop) openPaths(paths);
            return true;
        }
    }
    return QMainWindow::eventFilter(obj, event);
}

// ================================================================== plugins

void MainWindow::initPluginHost()
{
    if (m_plugins) return;
    m_plugins = new charonos::plugins::PluginHost(this);
    m_plugins->setMainWindow(this);
    m_plugins->setContextProvider([this] {
        charonos::plugins::HostContext ctx;
        ctx.currentFrame = m_current;
        ctx.totalFrames = m_seq.total;
        ctx.fps = viewFps();
        ctx.playing = m_playing;
        ctx.projectName = m_projectPath.isEmpty()
                              ? m_project.timeline.name
                              : QFileInfo(m_projectPath).completeBaseName();
        ctx.sessionName = m_project.timeline.name;
        for (const Source& s : m_project.sources) {
            charonos::plugins::SourceMeta meta;
            meta.id = s.id;
            meta.fileName = s.displayName();
            if (FrameServer* srv = m_media.server(s.id)) {
                const MediaInfo& info = srv->info();
                meta.width = info.width;
                meta.height = info.height;
                meta.fps = info.fps;
                meta.frameCount = info.frameCount;
                meta.duration = info.duration;
                meta.codec = info.codec;
                meta.pixelFormat = info.pixelFormat;
                meta.decoderName = info.decoderName;
                meta.variableFrameRate = info.variableFrameRate;
                meta.hasAudio = info.hasAudio;
                meta.startTime = info.startTime();
            }
            ctx.sources.append(meta);
        }
        return ctx;
    });
    m_plugins->setToolCaller([this](const QString& name, const QJsonObject& args, QString* error) {
        return runTool(name, args, error);
    });
    connect(m_plugins, &charonos::plugins::PluginHost::messageRequested, this, [this](const QString& msg) {
        showToast(msg, 3000);
    });
    // Annotation rendering preference is host-global (not plugin-namespaced) so the plugin can
    // toggle a real effect through the public API and the choice survives a restart.
    AnnotationPainter::setAntialiasing(QSettings().value(QStringLiteral("annotations/antialiasing"), true).toBool());
    m_plugins->discover();
    syncOfficialPlugins(false);
    connect(m_plugins, &charonos::plugins::PluginHost::pluginsChanged, this, [this] {
        syncOfficialPlugins(true);
    });
    // Load enabled plugins after the event loop starts. Opening the manager only discovers;
    // this deferred path is what restores installed/enabled plugins on every launch.
    m_plugins->scheduleInitialize();
}

bool MainWindow::isViewport3dActive() const
{
    return m_viewerStack && m_viewport3d && m_viewerStack->currentWidget() == m_viewport3d;
}

void MainWindow::setViewport3dActive(bool active)
{
    if (!m_viewerStack || !m_viewport3d || !m_view) return;
    if (active && !m_viewport3dPluginEnabled) return;
    if (!active && m_viewport3d->canvas()) m_viewport3d->canvas()->commitEdits();
    m_viewerStack->setCurrentWidget(active ? static_cast<QWidget*>(m_viewport3d) : static_cast<QWidget*>(m_view));
    if (m_viewport3dWindowAction) m_viewport3dWindowAction->setChecked(active);
    if (active && m_viewport3d->canvas()) {
        m_viewport3d->canvas()->setTool(m_view->tool());
        m_viewport3d->canvas()->setBrush(m_color, m_brushSize, m_brushOpacity);
        m_viewport3d->canvas()->setPenSettings(m_penSettings);
        m_viewport3d->canvas()->setTextSize(m_textSize);
        sync3DTimelineRange();
        refreshAnnotations();
        m_viewport3d->canvas()->setFocus();
    } else if (!active) {
        if (m_timeline) m_timeline->setFrameCount(m_seq.total);
    }
}

void MainWindow::syncOfficialPlugins(bool userToggled)
{
    bool timelineOn = false;
    bool trackingOn = false;
    bool viewport3dOn = false;
    bool mayaOn = false;
    if (m_plugins) {
        if (const auto* rec = m_plugins->find(QStringLiteral("org.charonos.timeline")))
            timelineOn = rec->enabled;
        if (const auto* rec = m_plugins->find(QStringLiteral("org.charonos.tracking")))
            trackingOn = rec->enabled;
        if (const auto* rec = m_plugins->find(QStringLiteral("org.charonos.viewport3d")))
            viewport3dOn = rec->enabled;
        if (const auto* rec = m_plugins->find(QStringLiteral("org.charonos.maya")))
            mayaOn = rec->enabled;
    }

    const bool timelineTurnedOn = timelineOn && !m_timelinePluginEnabled;
    const bool trackingTurnedOn = trackingOn && !m_trackingPluginEnabled;
    const bool viewport3dTurnedOn = viewport3dOn && !m_viewport3dPluginEnabled;
    const bool mayaTurnedOn = mayaOn && !m_mayaPluginEnabled;
    m_timelinePluginEnabled = timelineOn;
    m_trackingPluginEnabled = trackingOn;
    m_viewport3dPluginEnabled = viewport3dOn;
    m_mayaPluginEnabled = mayaOn;

    // ---- Timeline official plugin ----
    if (m_timelineMenu) {
        m_timelineMenu->menuAction()->setVisible(timelineOn);
        for (QAction* a : m_timelineMenu->actions()) a->setEnabled(timelineOn);
    }
    if (m_timelineWindowAction) {
        m_timelineWindowAction->setVisible(timelineOn);
        m_timelineWindowAction->setEnabled(timelineOn);
    }
    if (m_editorDock) {
        if (!timelineOn) {
            m_editorDock->hide();
        } else if (userToggled && timelineTurnedOn) {
            m_editorDock->show();
            m_editorDock->raise();
            refreshTimelineEditor(true);
        } else if (!userToggled) {
            m_editorDock->setVisible(QSettings().value("layout/timelineVisible", false).toBool());
        }
    }

    // ---- Tracking official plugin ----
    if (m_trackMenu) {
        m_trackMenu->menuAction()->setVisible(trackingOn);
        for (QAction* a : m_trackMenu->actions()) a->setEnabled(trackingOn);
    }
    if (m_trackingWindowAction) {
        m_trackingWindowAction->setVisible(trackingOn);
        m_trackingWindowAction->setEnabled(trackingOn);
    }
    if (m_trackerToolAction) {
        m_trackerToolAction->setVisible(trackingOn);
        m_trackerToolAction->setEnabled(trackingOn);
    }
    if (!trackingOn) {
        if (m_trackingManager) m_trackingManager->hide();
        if (m_view && m_view->tool() == Tool::Track) setTool(Tool::Select);
        if (m_view) m_view->setShowTracks(false);
    } else {
        if (m_view && m_showTracksAction) m_view->setShowTracks(m_showTracksAction->isChecked());
        if (userToggled && trackingTurnedOn && m_trackingManager) {
            m_trackingManager->show();
            m_trackingManager->raise();
            refreshTrackingManager();
        }
    }

    // ---- 3D Viewport official plugin ----
    if (m_viewport3dWindowAction) {
        m_viewport3dWindowAction->setVisible(viewport3dOn);
        m_viewport3dWindowAction->setEnabled(viewport3dOn);
        if (!viewport3dOn) m_viewport3dWindowAction->setChecked(false);
    }
    if (!viewport3dOn) {
        if (isViewport3dActive()) setViewport3dActive(false);
    } else if (userToggled && viewport3dTurnedOn) {
        showToast(L("3D Viewport enabled · Use Window → 3D Viewport or New Project → 3D Animation",
                    "3D 뷰포트가 활성화되었습니다 · 창 → 3D 뷰포트 또는 새 프로젝트 → 3D 애니메이션을 사용하세요"), 3600);
    }

    // ---- Maya official plugin ----
    if (m_mayaMenu) {
        m_mayaMenu->menuAction()->setVisible(mayaOn);
        for (QAction* a : m_mayaMenu->actions()) a->setEnabled(mayaOn);
    }
    if (!mayaOn) {
        if (m_mayaBridge) m_mayaBridge->stop();
        syncMayaReceiveUi(false);
    } else {
        if (!userToggled && !Platform::isAndroid() && QSettings().value("maya/receiveEnabled", false).toBool())
            setMayaReceiveEnabled(true, false);
        if (userToggled && mayaTurnedOn) {
            showToast(L("Maya plugin enabled · Use the top Maya menu",
                        "Maya 플러그인이 활성화되었습니다 · 상단 Maya 메뉴를 사용하세요"), 3600);
        }
    }
}

void MainWindow::showPluginManager()
{
    initPluginHost();
    if (!m_pluginPopup) {
        auto* popup = new charonos::plugins::PluginManagerDock(m_plugins, nullptr);
        popup->setWindowFlags(Qt::Window | Qt::WindowCloseButtonHint);
        popup->setAttribute(Qt::WA_DeleteOnClose);
        popup->setWindowTitle(L("Plugins", "플러그인"));
        popup->setObjectName(QStringLiteral("PluginManagerPopup"));
        popup->setMinimumSize(780, 520);
        popup->resize(1040, 680);
        connect(popup, &QObject::destroyed, this, [this] { m_pluginPopup.clear(); });
        m_pluginPopup = popup;
    }
    if (m_pluginPopup) {
        const QPoint center = mapToGlobal(rect().center());
        m_pluginPopup->move(center.x() - m_pluginPopup->width() / 2, center.y() - m_pluginPopup->height() / 2);
        m_pluginPopup->show();
        m_pluginPopup->raise();
        m_pluginPopup->activateWindow();
    }
}
// ================================================================== tracking

void MainWindow::buildTrackingManager()
{
    m_trackingManager = new QDockWidget(L("Tracking Manager", "트래킹 매니저"), this);
    m_trackingManager->setObjectName("TrackingManager");
    m_trackingManager->toggleViewAction()->setObjectName("ToggleTrackingManager");
    m_trackingManager->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    auto* panel = new QWidget(m_trackingManager);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(12, 12, 12, 12);
    m_showTracksAction = new QAction(L("Show Tracks", "트랙 표시"), this);
    m_showTracksAction->setObjectName("ShowTracks");
    m_showTracksAction->setCheckable(true);
    m_showTracksAction->setChecked(true);
    auto* show = new QCheckBox(L("Show all tracking overlays", "전체 트래킹 오버레이 표시"), panel);
    show->setObjectName("TrackingShowOverlays");
    show->setChecked(true);
    connect(show, &QCheckBox::toggled, m_showTracksAction, &QAction::setChecked);
    connect(m_showTracksAction, &QAction::toggled, show, &QCheckBox::setChecked);
    connect(m_showTracksAction, &QAction::toggled, m_view, &Viewport::setShowTracks);
    layout->addWidget(show);
    m_trackSourceLabel = new QLabel(panel);
    m_trackSourceLabel->setWordWrap(true);
    layout->addWidget(m_trackSourceLabel);
    m_trackTree = new QTreeWidget(panel);
    m_trackTree->setObjectName("TrackingManagerTracks");
    m_trackTree->setStyleSheet("QHeaderView::section { color: #e5e3db; }");
    m_trackTree->setColumnCount(4);
    m_trackTree->setHeaderLabels({ L("Track", "트랙"), L("Show", "표시"),
                                 L("Hide before creation", "생성 이전 숨김"), L("Created", "생성 프레임") });
    m_trackTree->setRootIsDecorated(false);
    m_trackTree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_trackTree->setMinimumWidth(390);
    m_trackTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int col = 1; col < 4; ++col) m_trackTree->header()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    layout->addWidget(m_trackTree, 1);
    auto* hint = new QLabel(L("Select a track to edit it. Visibility applies to its marker and trail.\n"
                              "Turn off ‘Hide before creation’ to show earlier tracked frames.",
                              "트랙을 선택하여 편집하세요. 표시 설정은 마커와 경로에 적용됩니다.\n"
                              "‘생성 이전 숨김’을 끄면 생성 전의 추적 결과도 표시합니다."), panel);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    connect(m_trackTree, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        if (!item) return;
        m_selectedTrackId = item->data(0, Qt::UserRole).toString();
        refreshAnnotations();
    });
    connect(m_trackTree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (column != 1 && column != 2) return;
        const EditTarget at = editTarget();
        if (!at || m_trackJob || at.source->id != m_trackTree->property("sourceId").toString()) return;
        const QString id = item->data(0, Qt::UserRole).toString();
        Track* track = at.source->track(id);
        if (!track) return;
        const bool on = item->checkState(column) == Qt::Checked;
        if ((column == 1 ? track->visible : track->hideBeforeCreation) == on) return;
        beginTrackEdit(*at.source, id);
        if (column == 1) track->visible = on;
        else track->hideBeforeCreation = on;
        commitEdit();
    });
    m_trackingManager->setWidget(panel);
    addDockWidget(Qt::RightDockWidgetArea, m_trackingManager);
    m_trackingManager->hide();
    connect(m_trackingManager, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) refreshTrackingManager();
    });
}

void MainWindow::refreshTrackingManager()
{
    if (!m_trackingManager || !m_trackingManager->isVisible()) return;
    const EditTarget at = editTarget();
    const QSignalBlocker blocker(m_trackTree);
    const QString sourceId = at ? at.source->id : QString();
    bool rebuild = m_trackTree->property("sourceId").toString() != sourceId ||
                   m_trackTree->topLevelItemCount() != (at ? at.source->tracks.size() : 0);
    if (!rebuild && at)
        for (int i = 0; i < at.source->tracks.size(); ++i)
            if (m_trackTree->topLevelItem(i)->data(0, Qt::UserRole).toString() != at.source->tracks[i].id) rebuild = true;
    if (rebuild) m_trackTree->clear();
    m_trackTree->setProperty("sourceId", sourceId);
    m_trackTree->setEnabled(at && !m_trackJob);
    m_trackSourceLabel->setText(!at ? L("No active clip", "활성 클립 없음") :
        at.source->displayName() + (at.source->tracks.isEmpty() ? L(" · No tracks. Place a marker with M.", " · 트랙 없음. M 도구로 마커를 추가하세요.") : QString()));
    QTreeWidgetItem* selected = nullptr;
    if (at) for (int i = 0; i < at.source->tracks.size(); ++i) {
        const Track& track = at.source->tracks[i];
        auto* item = rebuild ? new QTreeWidgetItem(m_trackTree) : m_trackTree->topLevelItem(i);
        item->setData(0, Qt::UserRole, track.id);
        item->setText(0, track.name);
        item->setIcon(0, swatchIcon(track.color));
        item->setCheckState(1, track.visible ? Qt::Checked : Qt::Unchecked);
        item->setCheckState(2, track.hideBeforeCreation ? Qt::Checked : Qt::Unchecked);
        item->setText(3, QString::number(track.creationFrame()));
        item->setToolTip(2, L("Hide this marker and its trail before frame %1", "프레임 %1 이전에는 이 마커와 경로를 숨깁니다").arg(track.creationFrame()));
        if (track.id == m_selectedTrackId) selected = item;
    }
    m_trackTree->setCurrentItem(selected);
}

void MainWindow::beginTrackEdit(Source& s, const QString& trackId)
{
    if (m_pending) commitEdit();
    Edit e;
    e.sourceId = s.id;
    e.isTrack = true;
    e.trackId = trackId;
    const Track* t = s.track(trackId);
    e.trackBefore = t ? std::optional<Track>(*t) : std::nullopt;
    e.frame = 0;
    m_pending = e;
}

void MainWindow::placeTrack(QPointF normalized)
{
    const EditTarget at = editTarget();
    if (!at || m_trackJob) return;
    Track t;
    t.id = QStringLiteral("t") + QUuid::createUuid().toString(QUuid::Id128).left(10);
    t.name = QStringLiteral("Track %1").arg(at.source->tracks.size() + 1);
    t.color = Track::colorFor(int(at.source->tracks.size()));
    t.createdFrame = at.frame;
    t.points[at.frame] = normalized;
    t.keys.insert(at.frame);
    beginTrackEdit(*at.source, t.id);
    at.source->tracks.append(t);
    m_selectedTrackId = t.id;
    commitEdit();
    showToast(L("%1 added", "%1 추가").arg(t.name));
}

void MainWindow::moveTrack(QString id, QPointF normalized)
{
    const EditTarget at = editTarget();
    if (!at || m_trackJob) return refreshAnnotations();
    Track* t = at.source->track(id);
    if (!t) return;
    beginTrackEdit(*at.source, id);
    t->points[at.frame] = normalized;
    t->keys.insert(at.frame);
    m_selectedTrackId = id;
    commitEdit();
}

void MainWindow::deleteTrack(const QString& id)
{
    const EditTarget at = editTarget();
    if (!at || id.isEmpty() || m_trackJob || !at.source->track(id)) return;
    beginTrackEdit(*at.source, id);
    at.source->tracks.erase(std::remove_if(at.source->tracks.begin(), at.source->tracks.end(),
                                           [&](const Track& t) { return t.id == id; }),
                            at.source->tracks.end());
    if (m_selectedTrackId == id) m_selectedTrackId.clear();
    commitEdit();
}

void MainWindow::startTracking(int direction)
{
    if (m_trackJob) return;
    const EditTarget loc = editTarget();  // A, or B while annotating B
    if (!loc) return;
    if (m_playing) stopPlayback();
    Track* t = loc.source->track(m_selectedTrackId);
    if (!t && loc.source->tracks.size() == 1) t = &loc.source->tracks.first();
    const int start = loc.frame;
    if (!t || !t->at(start)) {
        showToast(L("No tracking marker on this frame. Click a point with the Tracker (M).", "이 프레임에 트래킹 마커가 없습니다. 트래커(M)로 지점을 클릭하세요."), 3500);
        setTool(Tool::Track);
        return;
    }
    // Run up to (not over) the next hand-placed key in that direction.
    int end = direction > 0 ? int(loc.frameCount - 1) : 0;
    for (int k : t->keys)
        if (direction > 0 ? (k > start && k - 1 < end) : (k < start && k + 1 > end)) end = direction > 0 ? k - 1 : k + 1;
    if (end == start) return;

    beginTrackEdit(*loc.source, t->id);
    for (auto it = t->points.begin(); it != t->points.end();) {
        const bool inside = direction > 0 ? (it->first > start && it->first <= end) : (it->first < start && it->first >= end);
        it = (inside && !t->keys.count(it->first)) ? t->points.erase(it) : std::next(it);
    }

    auto job = std::make_shared<TrackJob>();
    job->sourceId = loc.source->id;
    job->trackId = t->id;
    job->total = std::abs(end - start);
    m_trackJob = job;
    const MediaRef media = loc.source->media;
    const double fps = loc.source->fps;
    const QPointF startPos = *t->at(start);

    m_trackThread = QThread::create([job, media, fps, start, end, direction, startPos] {
      try {
        QString err;
        auto src = MediaLibrary::openSource(media.isSequence(), media.path, media.frames, fps, &err);
        if (!src) {
            job->error = err;
            job->done = true;
            return;
        }
        QImage img;
        auto gray = [&](int f, GrayFrame& g) {
            if (!src->decode(f, img, &err)) return false;
            g = toGray(img);
            return true;
        };
        auto push = [&](int f, const QPointF& p, const GrayFrame& g) {
            std::lock_guard lock(job->mutex);
            job->results.push_back({ f, QPointF(p.x() / g.w, p.y() / g.h) });
        };
        GrayFrame g;
        PointTracker tracker;
        if (!gray(start, g) || !tracker.init(g, QPointF(startPos.x() * g.w, startPos.y() * g.h))) {
            job->error = L("The marker is too close to the edge, or the frame can't be read.", "마커가 가장자리에 너무 가깝거나 프레임을 읽을 수 없습니다.");
            job->done = true;
            return;
        }
        if (direction > 0) {
            for (int f = start + 1; f <= end && !job->cancel; ++f) {
                if (!gray(f, g)) break;
                const auto r = tracker.step(g);
                if (!r.ok) {
                    job->lostAt = f;
                    break;
                }
                push(f, r.pos, g);
            }
        } else {
            // Backwards: decode forward in chunks (cheap for long-GOP video), then walk each chunk in reverse.
            int hi = start - 1;
            while (hi >= end && !job->cancel && job->lostAt < 0) {
                const int lo = std::max(end, hi - 95);
                std::vector<GrayFrame> chunk;
                for (int f = lo; f <= hi && !job->cancel; ++f) {
                    GrayFrame c;
                    if (!gray(f, c)) break;
                    chunk.push_back(std::move(c));
                }
                for (int i = int(chunk.size()) - 1; i >= 0 && !job->cancel; --i) {
                    const auto r = tracker.step(chunk[size_t(i)]);
                    if (!r.ok) {
                        job->lostAt = lo + i;
                        break;
                    }
                    push(lo + i, r.pos, chunk[size_t(i)]);
                }
                hi = lo - 1;
            }
        }
        job->done = true;
      } catch (const std::exception& e) {
        // Never let an allocation failure in the tracker take the whole app down.
        job->error = QString::fromLocal8Bit(e.what());
        job->done = true;
      }
    });
    m_trackThread->start();
    m_trackPoll.start();
    showToast(L("Tracking…  Esc to stop", "추적 중… Esc로 멈춤"), 60000);
}

void MainWindow::pollTracking()
{
    if (!m_trackJob) return;
    std::vector<std::pair<int, QPointF>> batch;
    {
        std::lock_guard lock(m_trackJob->mutex);
        batch.swap(m_trackJob->results);
    }
    Source* s = m_project.find(m_trackJob->sourceId);
    Track* t = s ? s->track(m_trackJob->trackId) : nullptr;
    if (t && !batch.empty()) {
        for (const auto& [f, p] : batch)
            if (!t->keys.count(f)) t->points[f] = p;
        m_trackJob->processed += int(batch.size());
        refreshMarks();
        // Follow the tracker with the playhead so the user sees what it is doing.
        int64_t g = m_seq.globalFor(s->id, batch.back().first);
        if (m_compareMode != CompareMode::Off && s->id == m_compareId && m_seq.segments.size() == 1) {
            // tracking B: move A to where B shows that frame
            const int64_t a = compareALocalFor(batch.back().first);
            g = a >= 0 ? m_seq.segments.front().start + a : -1;
        }
        if (g >= 0) goToFrame(g); else refreshAnnotations();
        refreshMotionGraph();
        showToast(L("Tracking  %1 / %2  ·  Esc to stop", "추적 중  %1 / %2 · Esc로 멈춤").arg(m_trackJob->processed).arg(m_trackJob->total), 60000);
    }
    if (!m_trackJob->done) return;

    m_trackPoll.stop();
    m_trackThread->wait();
    delete m_trackThread;
    m_trackThread = nullptr;
    const auto job = m_trackJob;
    m_trackJob.reset();
    commitEdit();
    if (!job->error.isEmpty())
        showToast(L("Tracking failed: %1", "추적 실패: %1").arg(job->error), 4000);
    else if (job->lostAt >= 0)
        showToast(L("Lost at frame %1 (%2 frames tracked). Move the marker and track again.", "프레임 %1에서 놓쳤습니다 (%2프레임 추적). 마커를 옮긴 뒤 다시 추적하세요.").arg(job->lostAt).arg(job->processed), 5000);
    else if (job->cancel)
        showToast(L("Tracking stopped (%1 frames)", "추적을 멈췄습니다 (%1프레임)").arg(job->processed));
    else
        showToast(L("Tracking done · %1 frames", "추적 완료 · %1프레임").arg(job->processed));
}

void MainWindow::toggleBookmark()
{
    const Loc loc = locate(m_current);
    if (!loc) return;
    const int f = int(loc.local);
    if (loc.source->bookmarks.count(f)) {
        loc.source->bookmarks.erase(f);
    } else {
        AnnotationList snapshot;
        for (const Source::Entry& e : loc.source->renderable(f, m_drawingMode)) snapshot.append(loc.source->evaluated(*e.annotation, f));
        loc.source->bookmarks[f] = snapshot;
    }
    setDirty(true);
    refreshMarks();
}

void MainWindow::jumpBookmark(int direction)
{
    QVector<int64_t> all;
    for (const Sequence::Segment& s : m_seq.segments)
        if (const Source* src = m_project.find(s.sourceId))
            for (int f : src->bookmarkFrames())
                if (const int64_t g = Sequence::globalIn(s, f); g >= 0) all << g;
    std::sort(all.begin(), all.end());
    if (all.isEmpty()) return;
    if (m_playing) stopPlayback();
    if (direction > 0) {
        for (int64_t g : all)
            if (g > m_current) return goToFrame(g);
    } else {
        for (auto it = all.rbegin(); it != all.rend(); ++it)
            if (*it < m_current) return goToFrame(*it);
    }
}

MainWindow::LoopState MainWindow::loopStateOf(const QString& soloId) const
{
    if (soloId.isEmpty() || soloId != m_soloId)
        return { m_project.timeline.loopEnabled, m_project.timeline.loopIn, m_project.timeline.loopOut };
    return { m_soloLoop, m_soloIn, m_soloOut };
}

void MainWindow::setLoopState(const LoopState& s, const QString& soloId)
{
    if (soloId.isEmpty()) {
        m_project.timeline.loopEnabled = s.on;
        m_project.timeline.loopIn = int(s.in);
        m_project.timeline.loopOut = int(s.out);
        setDirty(true);  // saved with the project
    } else if (soloId == m_soloId) {
        m_soloLoop = s.on;
        m_soloIn = s.in;
        m_soloOut = s.out;
    }
    updateLoopUi();
    refreshTimelineEditor();
}

void MainWindow::commitLoopOf(const LoopState& next, const QString& soloId)
{
    m_view->commitEdits();
    if (m_pending) commitEdit();
    const LoopState before = loopStateOf(soloId);
    if (next == before) {
        updateLoopUi();
        return;
    }
    Edit e;
    e.isLoop = true;
    e.loopSoloId = soloId;
    e.loopBefore = before;
    e.loopAfter = next;
    m_undo.push_back(e);
    if (m_undo.size() > 1000) m_undo.removeFirst();
    m_redo.clear();
    setLoopState(next, soloId);
}

void MainWindow::setLoopIn()
{
    if (m_seq.total <= 0) return;
    LoopState s = loopState();
    s.in = m_current;
    if (s.out <= s.in) s.out = m_seq.total - 1;
    s.on = true;
    commitLoop(s);
}

void MainWindow::setLoopOut()
{
    if (m_seq.total <= 0) return;
    LoopState s = loopState();
    s.out = m_current;
    if (s.in >= s.out) s.in = 0;
    s.on = true;
    commitLoop(s);
}

void MainWindow::clearLoop()
{
    commitLoop(LoopState{});
}

void MainWindow::toggleLoop()
{
    LoopState s = loopState();
    // With no endpoints yet, enabling the loop means the full sequence.
    if (!s.on && m_seq.total > 1 && s.in == 0 && s.out == 0) s.out = m_seq.total - 1;
    s.on = !s.on;
    commitLoop(s);
}

void MainWindow::updateLoopUi()
{
    const bool on = loopEnabled();
    m_loopBtn->setChecked(on);
    const int64_t in = m_soloId.isEmpty() ? m_project.timeline.loopIn : m_soloIn;
    const int64_t out = m_soloId.isEmpty() ? m_project.timeline.loopOut : m_soloOut;
    m_timeline->setLoop(on, in, out);
    if (m_seq.total > 0) goToFrame(m_current);
}

void MainWindow::setTool(Tool tool)
{
    if (tool == Tool::Track && !m_trackingPluginEnabled) return;
    const bool pen = tool == Tool::Pencil || tool == Tool::Pen || tool == Tool::Highlighter;
    if (pen) { m_penStyle = tool; QSettings().setValue("penStyle", int(tool)); }
    if (m_penButton) {
        m_penButton->setIcon(Icons::icon(m_penStyle == Tool::Pen ? "pen" : m_penStyle == Tool::Highlighter ? "highlighter" : "pencil"));
        m_penButton->setToolTip(L("Pen · right-click to choose Pencil / Pen / Highlighter. Shift: straight stroke", "펜 · 우클릭: 연필 / 펜 / 형광펜 선택. Shift: 직선"));
    }
    m_view->setTool(tool);
    if (m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->setTool(tool);
    for (auto it = m_toolButtons.begin(); it != m_toolButtons.end(); ++it) it.value()->setChecked(it.key() == tool || (it.key() == Tool::Pencil && pen));
}

void MainWindow::setColor(const QColor& color)
{
    if (!color.isValid()) return;
    if (applyToSelection([&](Annotation& a) { a.color = color; })) {
        commitEdit();
        return;  // recolour the selection, keep the brush colour
    }
    m_color = color;
    m_view->setBrush(m_color, m_brushSize, m_brushOpacity);
    if (m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->setBrush(m_color, m_brushSize, m_brushOpacity);
    m_swatch->setIcon(swatchIcon(color));
    QSettings().setValue("noteColor", color.name());
}

void MainWindow::setBrushSize(double size)
{
    m_brushSize = size;
    m_view->setBrush(m_color, m_brushSize, m_brushOpacity);
    if (m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->setBrush(m_color, m_brushSize, m_brushOpacity);
    QSettings().setValue("brushSize", size);
}

// ================================================================== panels / status

// ================================================================== audio

void MainWindow::startAudioDecode(const Source& s)
{
    if (s.media.kind == MediaRef::Kind::Canvas || s.media.isSequence() || m_audioClips.count(s.id)) return;
    const QString id = s.id;
    const QString path = s.media.path;
    // Finished decoders are released here instead of piling up until exit.
    for (auto it = m_audioThreads.begin(); it != m_audioThreads.end();) {
        if ((*it)->isFinished()) {
            delete *it;
            it = m_audioThreads.erase(it);
        } else {
            ++it;
        }
    }
    QThread* t = QThread::create([this, id, path, cancel = m_audioCancel] {
        QString err;
        std::shared_ptr<AudioClip> clip;
        try {
            clip = AudioClip::decode(path, &err, cancel.get());
        } catch (const std::bad_alloc&) {
            clip.reset();  // a soundtrack too big for memory plays silent rather than crashing
            qWarning().noquote() << "Audio: out of memory decoding" << QFileInfo(path).fileName();
        }
        if (cancel->load()) return;
        if (!err.isEmpty()) qWarning().noquote() << "Audio:" << QFileInfo(path).fileName() << err;
        QMetaObject::invokeMethod(this, [this, id, clip] {
            if (!m_project.find(id)) return;  // removed meanwhile
            m_audioClips[id] = clip;           // null = no audio track
            computePeaks(id);
            invalidateMix();
            refreshTimelineEditor();
            refreshWaveform();
            refreshProperties();
            // Building a long waveform can occupy the UI thread. Start the
            // newly decoded soundtrack after that work, at the displayed frame.
            if (m_playing) {
                m_clock.restart(); m_nextDueNs = qint64(1e9 / viewFps());
                syncAudio(true);
            }
        }, Qt::QueuedConnection);
    });
    m_audioThreads.push_back(t);
    t->start(QThread::LowPriority);
}

MainWindow::AudioTarget MainWindow::audioTarget()
{
    AudioTarget t;
    const Loc loc = locate(m_current);
    if (!loc) return t;
    if (compareAudioFromB()) {
        auto it = m_audioClips.find(m_compareId);
        if (it == m_audioClips.end() || !it->second) return t;
        FrameServer* bs = m_media.server(m_compareId);
        const double nativeB = std::max(1.0, bs->info().fps);
        t.clip = it->second;
        t.id = m_compareId;
        // Same mapping as the B picture: by seconds (real speed) or by frame number (B at A's rate).
        t.videoSec = compareClockFor(loc.rawLocal);
        t.speed = m_compareByTime ? 1.0 : viewFps() / nativeB;
        return t;
    }
    auto it = m_audioClips.find(loc.source->id);
    if (it == m_audioClips.end() || !it->second) return t;
    // The clip's own recorded rate, not the playback rate the user may have changed.
    const double native = std::max(1.0, loc.server->info().fps);
    t.clip = it->second;
    t.id = loc.source->id;
    t.videoSec = loc.server->info().timeOf(loc.rawLocal);  // the frame's real timestamp, not frame / fps
    t.speed = viewFps() / native;                         // slower / faster playback bends the pitch, like tape
    return t;
}

bool MainWindow::compareAudioFromB() const
{
    if (m_compareMode == CompareMode::Off || !m_media.server(m_compareId)) return false;
    if (m_compareAudio != CompareAudio::Auto) return m_compareAudio == CompareAudio::B;
    // Auto: A's sound if it has any, otherwise B's (a silent reference next to a recording with sound).
    auto has = [this](const QString& id) {
        auto it = m_audioClips.find(id);
        return it != m_audioClips.end() && it->second;
    };
    const Sequence::Segment* seg = m_seq.at(m_current);
    return !(seg && has(seg->sourceId)) && has(m_compareId);
}

bool MainWindow::compareAudioBoth() const
{
    return m_compareAudio == CompareAudio::Both && m_compareMode != CompareMode::Off && m_media.server(m_compareId);
}

std::shared_ptr<const AudioMix> MainWindow::compareBothMix()
{
    if (!compareAudioBoth()) return {};
    const Loc loc = locate(m_current);
    if (!loc || m_seq.total <= 0) return {};
    auto mix = std::make_shared<AudioMix>();
    const double fps = std::max(1.0, viewFps());
    mix->fps = fps;
    const int64_t total = m_seq.total;
    // -3 dB each so summing A and B does not clip.
    const double gain = dbToGain(-3.0);
    auto addClip = [&mix, total, gain](const std::shared_ptr<AudioClip>& clip, FrameServer* srv,
                                       const std::function<double(int64_t)>& timeFor) {
        if (!clip || !srv) return;
        AudioMix::Item item;
        item.pcm = clip;
        item.start = 0;
        item.count = total;
        item.times.resize(size_t(total) + 1);
        // Each sequence frame maps to the moment of its own source time (VFR-safe), so the
        // clip keeps its real speed instead of being stretched to the frame grid.
        for (int64_t k = 0; k <= total; ++k) item.times[size_t(k)] = timeFor(k);
        item.gain = gain;
        mix->items.push_back(std::move(item));
    };
    // A (the master clock) at its own position...
    auto aIt = m_audioClips.find(loc.source->id);
    if (aIt != m_audioClips.end() && aIt->second)
        addClip(aIt->second, loc.server, [&loc](int64_t k) { return loc.server->info().timeOf(k); });
    // ...and B where the comparison shows it (the same mapping the B picture uses).
    auto bIt = m_audioClips.find(m_compareId);
    if (bIt != m_audioClips.end() && bIt->second)
        addClip(bIt->second, m_media.server(m_compareId),
                [this](int64_t k) { return compareClockFor(k); });
    return mix;
}

void MainWindow::syncAudio(bool force)
{
    if (!m_playing || m_stepped || !m_audio.available()) return;
    if (timelineAudio()) {
        // The timeline plays its own mix (every audible sound clip), in timeline seconds.
        const std::shared_ptr<const AudioMix> mix = timelineMix();
        const Loc loc = locate(m_current);
        const bool pictureUp = !loc || m_shownKey == loc.source->id + ':' + QString::number(loc.local);
        if (!mix || mix->empty() || !pictureUp) {
            if (m_audio.isPlaying()) m_audio.stop();
            m_audioPlayingId.clear();
            return;
        }
        const double t = m_current / viewFps();
        bool restart = force || !m_audio.playingMix();
        if (!restart) restart = std::abs(m_audio.position() - t) > std::max(0.08, 1.5 / viewFps());
        if (restart) {
            m_audio.playMix(mix, t, 1.0);
            m_audioPlayingId = QStringLiteral("#mix");
        }
        return;
    }
    if (compareAudioBoth()) {
        // Both: A and B as a single mix on A's clock (see compareBothMix). Build the mix only
        // when (re)starting: rebuilding its per-frame tables on every tick is expensive.
        const Loc loc = locate(m_current);
        const bool pictureUp = !loc || m_shownKey == loc.source->id + ':' + QString::number(loc.local);
        if (!pictureUp) {
            if (m_audio.isPlaying()) m_audio.stop();
            m_audioPlayingId.clear();
            return;
        }
        const double t = m_current / viewFps();
        bool restart = force || !m_audio.playingMix();
        if (!restart) restart = std::abs(m_audio.position() - t) > std::max(0.08, 1.5 / viewFps());
        if (restart) {
            const std::shared_ptr<const AudioMix> mix = compareBothMix();
            if (!mix || mix->empty()) {
                if (m_audio.isPlaying()) m_audio.stop();
                m_audioPlayingId.clear();
                return;
            }
            m_audio.playMix(mix, t, 1.0);
            m_audioPlayingId = QStringLiteral("#compareboth");
        }
        return;
    }
    const Loc loc = locate(m_current);
    if (!loc || m_shownKey != loc.source->id + ':' + QString::number(loc.local)) {
        m_audio.stop(); m_audioPlayingId.clear();
        return;
    }
    const AudioTarget t = audioTarget();
    if (!t.clip) {
        if (m_audio.isPlaying()) m_audio.stop();
        m_audioPlayingId.clear();
        return;
    }
    bool restart = force || t.id != m_audioPlayingId || !m_audio.isPlaying() || m_audio.clip() != t.clip.get();
    if (!restart) {
        // The picture moves in whole frames, so allow a frame and a half before re-aligning.
        const double tolerance = std::max(0.08, 1.5 / viewFps()) * t.speed;
        restart = std::abs(m_audio.position() - t.videoSec) > tolerance;
    }
    if (restart) {
        m_audio.play(t.clip, t.videoSec, t.speed);
        m_audioPlayingId = t.id;
    }
}

void MainWindow::refreshWaveform()
{
    QVector<float> peaks;
    bool any = false;
    if (timelineAudio() && m_seq.total > 0) {
        // What the mix plays at each timeline frame: the loudest audible clip (gain applied).
        peaks.fill(0.0f, m_seq.total);
        const TimelineDoc& doc = m_project.timeline;
        const tl::LengthFn len = lengthFn();
        const int bins = TimelineEditor::kPeakBins;
        for (const TimelineClip& c : doc.clips) {
            if (!c.isAudio() || !c.enabled || c.muted || !tl::trackAudible(doc, c.track)) continue;
            auto it = m_peaks.find(c.sourceId);
            if (it == m_peaks.end()) continue;
            const QVector<float>& src = it->second;
            const tl::Span s = tl::span(c, len);
            const float gain = float(std::min(1.5, dbToGain(c.gainDb) * dbToGain(doc.audioTracks.value(c.track).gainDb)));
            for (int64_t k = 0; k < s.count && s.start + k < m_seq.total; ++k) {
                float v = 0;
                const int64_t f = s.sourceAt(k);
                for (int b = 0; b < bins && (f * bins + b) < src.size(); ++b) v = std::max(v, src[qsizetype(f * bins + b)]);
                v = std::min(1.0f, v * gain);
                float& slot = peaks[qsizetype(s.start + k)];
                slot = std::max(slot, v);
                any = any || v > 0.002f;
            }
        }
        applyWaveform(any ? peaks : QVector<float>());
        return;
    }
    auto peakOf = [](const AudioClip& clip, double t0, double t1) {
        const int64_t s0 = std::max<int64_t>(0, int64_t((t0 - clip.startTime) * clip.rate));
        const int64_t s1 = std::min<int64_t>(clip.frames(), int64_t((t1 - clip.startTime) * clip.rate) + 1);
        int peak = 0;
        for (int64_t s = s0; s < s1; s += 4)  // every 4th sample is plenty for a peak meter
            peak = std::max({ peak, std::abs(int(clip.pcm[size_t(s) * 2])), std::abs(int(clip.pcm[size_t(s) * 2 + 1])) });
        return std::pow(peak / 32768.0f, 0.6f);  // gentle curve so quiet dialogue is still visible next to loud hits
    };
    if (m_seq.total > 0 && compareAudioBoth()) {
        // Both: the loudest of A and B under each A frame (what the mix plays together).
        peaks.fill(0.0f, m_seq.total);
        auto bIt = m_audioClips.find(m_compareId);
        const AudioClip* bClip = bIt != m_audioClips.end() ? bIt->second.get() : nullptr;
        for (const Sequence::Segment& seg : m_seq.segments) {
            auto aIt = m_audioClips.find(seg.sourceId);
            FrameServer* as = m_media.server(seg.sourceId);
            for (int64_t local = 0; local < seg.count; ++local) {
                float v = 0;
                if (aIt != m_audioClips.end() && aIt->second && as) {
                    const MediaInfo& ai = as->info();
                    const int64_t src = seg.offset + local;
                    v = std::max(v, peakOf(*aIt->second, ai.timeOf(src), ai.timeOf(src + 1)));
                }
                if (bClip) v = std::max(v, peakOf(*bClip, compareClockFor(local), compareClockFor(local + 1)));
                peaks[qsizetype(seg.start + local)] = v;
                any = any || v > 0.002f;
            }
        }
        applyWaveform(any ? peaks : QVector<float>());
        return;
    }
    if (m_seq.total > 0 && compareAudioFromB()) {
        // Comparing with B's sound: show what is heard under each A frame.
        auto bIt = m_audioClips.find(m_compareId);
        FrameServer* bs = m_media.server(m_compareId);
        if (bIt == m_audioClips.end() || !bIt->second || !bs) {
            applyWaveform({});  // B has no audio (or is gone): flat waveform, no null deref
            return;
        }
        const AudioClip& clip = *bIt->second;
        peaks.fill(0.0f, m_seq.total);
        for (const Sequence::Segment& seg : m_seq.segments)
            for (int64_t local = 0; local < seg.count; ++local) {
                // Compare runs on one source with no trim, so the segment frame is A's frame.
                const double t0 = compareClockFor(local);
                const double t1 = compareClockFor(local + 1);
                const float v = peakOf(clip, t0, t1);
                peaks[qsizetype(seg.start + local)] = v;
                any = any || v > 0.002f;
            }
        applyWaveform(any ? peaks : QVector<float>());
        return;
    }
    if (m_seq.total > 0) {
        peaks.fill(0.0f, m_seq.total);
        for (const Sequence::Segment& seg : m_seq.segments) {
            auto it = m_audioClips.find(seg.sourceId);
            FrameServer* srv = m_media.server(seg.sourceId);
            if (it == m_audioClips.end() || !it->second || !srv) continue;
            const AudioClip& clip = *it->second;
            const MediaInfo& info = srv->info();
            const int64_t frames = clip.frames();
            for (int64_t i = 0; i < seg.count; ++i) {
                const int64_t local = seg.offset + i;  // source frame
                const int64_t s0 = std::max<int64_t>(0, int64_t((info.timeOf(local) - clip.startTime) * clip.rate));
                const int64_t s1 = std::min<int64_t>(frames, int64_t((info.timeOf(local + 1) - clip.startTime) * clip.rate) + 1);
                int peak = 0;
                for (int64_t s = s0; s < s1; s += 4)  // every 4th sample is plenty for a peak meter
                    peak = std::max({ peak, std::abs(int(clip.pcm[size_t(s) * 2])), std::abs(int(clip.pcm[size_t(s) * 2 + 1])) });
                // gentle curve so quiet dialogue is still visible next to loud hits
                const float v = std::pow(peak / 32768.0f, 0.6f);
                peaks[qsizetype(seg.start + i)] = v;
                any = any || v > 0.002f;
            }
        }
    }
    applyWaveform(any ? peaks : QVector<float>());
}

void MainWindow::scrubSound()
{
    if (!m_scrubAudio || m_playing || m_muted) return;
    // Sound only once the picture is there: while frames are still decoding (fast Alt-drag,
    // long-GOP backwards) the image would freeze while sound kept going.
    m_scrubSoundPending = true;
    playPendingScrubSound();
}

void MainWindow::playPendingScrubSound()
{
    if (!m_scrubSoundPending || m_playing) return;
    if (timelineAudio()) {
        const Loc loc = locate(m_current);
        if (loc && m_shownKey != loc.source->id + ':' + QString::number(loc.local)) return;
        m_scrubSoundPending = false;
        const std::shared_ptr<const AudioMix> mix = timelineMix();
        if (mix && !mix->empty()) m_audio.snippetMix(mix, m_current / viewFps(), std::max(0.045, 1.0 / viewFps()));
        return;
    }
    const Loc loc = locate(m_current);
    if (!loc || m_shownKey != loc.source->id + ':' + QString::number(loc.local)) return;
    m_scrubSoundPending = false;
    if (compareAudioBoth()) {
        // Both: scrub the A+B mix, not just A.
        const std::shared_ptr<const AudioMix> mix = compareBothMix();
        if (mix && !mix->empty()) m_audio.snippetMix(mix, m_current / viewFps(), std::max(0.045, 1.0 / viewFps()));
        return;
    }
    const AudioTarget t = audioTarget();
    if (t.clip) m_audio.snippet(t.clip, t.videoSec, std::max(0.045, 1.0 / viewFps()));
}

void MainWindow::setVolume(double v)
{
    m_volume = std::clamp(v, 0.0, 1.0);
    m_audio.setVolume(m_volume);
    QSettings().setValue("audio/volume", m_volume);
    if (m_volumeSlider) {
        QSignalBlocker block(m_volumeSlider);
        m_volumeSlider->setValue(int(std::round(m_volume * 100)));
    }
    if (m_volume > 0 && m_muted) setMuted(false);
}

void MainWindow::setMuted(bool muted)
{
    m_muted = muted;
    m_audio.setMuted(muted);
    QSettings().setValue("audio/muted", muted);
    if (m_muteBtn) {
        m_muteBtn->setIcon(Icons::icon(muted ? "mute" : "volume"));
        m_muteBtn->setChecked(muted);
    }
}

// ================================================================== context menus

namespace {
QAction* menuTitle(QMenu& menu, const QString& text)
{
    QAction* a = menu.addAction(text);
    a->setEnabled(false);
    return a;
}
} // namespace

void MainWindow::addSourceActions(QMenu& menu, const QString& id, int timelineRow, const QString& clipUid)
{
    auto* folders = menu.addMenu(L("Move to Folder", "폴더로 이동"));
    QStringList names = m_project.folders; names.prepend(QString());
    for (const QString& folder : names) {
        auto* action = folders->addAction(folder.isEmpty() ? L("Sources Root", "소스 최상위") : folder, this, [this, id, folder] {
            if (auto* source = m_project.find(id)) source->folder = folder;
            setDirty(true); refreshProjectTree();
        });
        action->setCheckable(true); action->setChecked(m_project.find(id) && m_project.find(id)->folder == folder);
    }
    const Source* s = m_project.find(id);
    if (!s) return;
    const bool online = m_media.server(id) != nullptr;
    const Loc loc = locate(m_current);
    const bool isA = loc && loc.source->id == id;
    const bool isB = m_compareMode != CompareMode::Off && m_compareId == id;

    menuTitle(menu, QFontMetrics(menu.font()).elidedText(s->displayName(), Qt::ElideMiddle, 280));
    menu.addSeparator();
    if (online) {
        if (!isA) menu.addAction(L("View as A", "A로 보기"), this, [this, id] { chooseA(id); });
        if (isB)
            menu.addAction(Icons::icon("compare"), L("Compare Off", "비교 끄기"), this, [this] { setCompareMode(CompareMode::Off); });
        else if (!isA)
            menu.addAction(Icons::icon("compare"), L("Compare as B", "B로 비교"), this, [this, id] { chooseB(id); });
        if (!clipUid.isEmpty())
            menu.addAction(L("Go to Clip", "클립으로 이동"), this, [this, clipUid] {
                if (!m_soloId.isEmpty()) setSolo(QString());
                const int seg = m_seq.indexOfClip(clipUid);
                if (seg >= 0) goToFrame(m_seq.segments[seg].start);
            });
        menu.addSeparator();
    }
    if (online && !s->media.isModel3D()) {
        // Stage 4: the media's own fx, for every clip of it and the source viewed alone.
        QMenu* fx = menu.addMenu(L("Source Adjustments (fx)", "소스 보정 (fx)"));
        fx->setObjectName("SourceFxMenu");
        fillFxMenu(fx, {}, id, QStringLiteral("SourceFx"));
        fx->addSeparator();
        fx->addAction(L("Adjustments Panel", "보정 패널 열기"), this, [this] {
            setPanelVisible(m_fxDock, true);
            if (m_fxTargetBox) m_fxTargetBox->setCurrentIndex(1);
        });
        menu.addSeparator();
    }
    if (clipUid.isEmpty()) {
        menu.addAction(Icons::icon("timeline-add"), L("Add to Timeline", "타임라인 끝에 추가"), this, [this, id] { insertSources({ id }, -1); });
    } else {
        auto move = [this, clipUid](int delta) {
            editTimeline([&](TimelineDoc& doc) { return tl::swapNeighbour(doc, clipUid, delta, lengthFn()); }, L("Reorder Clips", "클립 순서"));
        };
        QAction* up = menu.addAction(Icons::icon("up"), L("Move Earlier", "앞으로"), this, [move] { move(-1); });
        up->setEnabled(timelineRow > 0);
        QAction* down = menu.addAction(Icons::icon("down"), L("Move Later", "뒤로"), this, [move] { move(1); });
        down->setEnabled(timelineRow + 1 < m_project.timeline.videoClipCount());
        menu.addAction(Icons::icon("trash"), L("Remove from Timeline", "타임라인에서 빼기"), this, [this, clipUid] { removeClip(clipUid); });
    }
    menu.addSeparator();
    const QString file = s->media.firstFile();
    menu.addAction(L("Show in Explorer", "탐색기에서 보기"), this, [file] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(file).absolutePath()));
    });
    menu.addAction(L("Copy Path", "경로 복사"), this, [file] { QApplication::clipboard()->setText(QDir::toNativeSeparators(file)); });
    menu.addSeparator();
    menu.addAction(Icons::icon("trash"), L("Remove from Project", "프로젝트에서 제거"), this, [this, id] { removeSource(id); });
}

void MainWindow::refreshShortcutHints(QMenu& menu)
{
    for (auto* action : menu.actions()) {
        if (action->menu()) refreshShortcutHints(*action->menu());
        const int tab = action->text().indexOf('\t');
        if (tab < 0) continue;
        const QString defaultKey = QKeySequence(action->text().mid(tab + 1), QKeySequence::PortableText).toString(QKeySequence::PortableText);
        if (auto* command = m_hotkeys.value(defaultKey)) {
            const QString key = command->shortcut().toString(QKeySequence::NativeText);
            action->setText(action->text().left(tab) + (key.isEmpty() ? QString() : "\t" + key));
        }
    }
}

void MainWindow::showViewportMenu(QPoint global, QString noteId, QString trackId)
{
    const Loc loc = locate(m_current);
    if (!loc) return;
    QMenu menu(this);

    if (!trackId.isEmpty()) {
        const EditTarget at = editTarget();
        Track* t = at ? at.source->track(trackId) : nullptr;
        if (!t) return;
        const int f = at.frame;
        menuTitle(menu, t->name);
        menu.addSeparator();
        menu.addAction(L("Track Forward\tCtrl+T", "앞으로 추적\tCtrl+T"), this, [this] { startTracking(1); });
        menu.addAction(L("Track Backward\tCtrl+Shift+T", "뒤로 추적\tCtrl+Shift+T"), this, [this] { startTracking(-1); });
        menu.addSeparator();
        auto trimmed = [this, trackId](const QString& label, std::function<bool(int)> drop) {
            return [this, trackId, drop] {
                const EditTarget l = editTarget();
                Track* tr = l ? l.source->track(trackId) : nullptr;
                if (!tr || m_trackJob) return;
                beginTrackEdit(*l.source, trackId);
                for (auto it = tr->points.begin(); it != tr->points.end();) {
                    if (drop(it->first)) {
                        tr->keys.erase(it->first);
                        it = tr->points.erase(it);
                    } else {
                        ++it;
                    }
                }
                commitEdit();
            };
        };
        menu.addAction(L("Clear This Frame", "이 프레임 지우기"), this, trimmed({}, [f](int x) { return x == f; }))->setEnabled(t->at(f).has_value());
        menu.addAction(L("Clear After", "이후 지우기"), this, trimmed({}, [f](int x) { return x > f; }));
        menu.addAction(L("Clear Before", "이전 지우기"), this, trimmed({}, [f](int x) { return x < f; }));
        menu.addSeparator();
        menu.addAction(L("Rename...", "이름 바꾸기..."), this, [this, trackId] {
            const EditTarget l = editTarget();
            Track* tr = l ? l.source->track(trackId) : nullptr;
            if (!tr) return;
            bool ok = false;
            const QString name = QInputDialog::getText(this, L("Track Name", "트랙 이름"), QString(), QLineEdit::Normal, tr->name, &ok);
            if (!ok || name.trimmed().isEmpty()) return;
            beginTrackEdit(*l.source, trackId);
            tr->name = name.trimmed();
            commitEdit();
        });
        QMenu* colors = menu.addMenu(L("Color", "색상"));
        for (int i = 0; i < 6; ++i) {
            const QColor c = Track::colorFor(i);
            colors->addAction(swatchIcon(c), QString(), this, [this, trackId, c] {
                const EditTarget l = editTarget();
                Track* tr = l ? l.source->track(trackId) : nullptr;
                if (!tr) return;
                beginTrackEdit(*l.source, trackId);
                tr->color = c;
                commitEdit();
            });
        }
        menu.addSeparator();
        menu.addAction(Icons::icon("trash"), L("Delete Track\tDelete", "트랙 삭제\tDelete"), this, [this, trackId] { deleteTrack(trackId); });
        refreshShortcutHints(menu);
    menu.exec(global);
        return;
    }

    if (!noteId.isEmpty()) {
        const Annotation* note = nullptr;
        const EditTarget t = editTarget();
        if (t)
            for (const Source::Entry& e : t.source->renderable(t.frame, m_drawingMode))
                if (e.annotation->id == noteId) note = e.annotation;
        if (!note) return;
        if (note->locked) {
            menu.addAction(L("Unlock", "잠금 해제"), this, [this, noteId] {
                editShownKey([&](AnnotationList& list) {
                    for (Annotation& a : list)
                        if (a.id == noteId) a.locked = false;
                });
                m_view->setSelection({ noteId });
            });
            menu.addAction(Icons::icon("trash"), L("Delete", "삭제"), this, [this, noteId] { removeAnnotations({ noteId }); });
            refreshShortcutHints(menu);
    menu.exec(global);
            return;
        }
        const QStringList sel = m_view->selectedIds();
        const QString count = sel.size() > 1 ? L(" (%1)", " (%1)").arg(sel.size()) : QString();
        if (sel.size() == 1 && note->type == "text")
            menu.addAction(Icons::icon("text"), L("Edit Text", "텍스트 편집"), this, [this, noteId] { m_view->editText(noteId); });
        menu.addAction(L("Copy%1\tCtrl+C", "복사%1\tCtrl+C").arg(count), this, [this] { copySelection(); });
        menu.addAction(L("Duplicate%1", "복제%1").arg(count), this, [this] {
            copySelection();
            pasteClipboard();
        });
        menu.addSeparator();
        QMenu* colors = menu.addMenu(L("Color", "색상"));
        for (const auto& [name, color] : noteColors()) {
            const QColor c = color;
            colors->addAction(swatchIcon(c), name, this, [this, c] { setColor(c); });
        }
        menu.addAction(Icons::icon("width"), L("Stroke...", "선 설정..."), this, [this, global] { openStrokePanel(global); });
        menu.addSeparator();
        auto reorder = [this](bool front) {
            const QStringList ids = m_view->selectedIds();
            editShownKey([&](AnnotationList& list) {
                AnnotationList picked, rest;
                for (const Annotation& a : list) (ids.contains(a.id) ? picked : rest).append(a);
                list = front ? rest + picked : picked + rest;
            });
        };
        menu.addAction(L("Bring to Front", "맨 앞으로"), this, [reorder] { reorder(true); });
        menu.addAction(L("Send to Back", "맨 뒤로"), this, [reorder] { reorder(false); });
        menu.addAction(L("Lock", "잠금"), this, [this] {
            const QStringList ids = m_view->selectedIds();
            editShownKey([&](AnnotationList& list) {
                for (Annotation& a : list)
                    if (ids.contains(a.id)) a.locked = true;
            });
            m_view->clearSelection();
        });
        menu.addSeparator();
        menu.addAction(Icons::icon("trash"), L("Delete%1\tDelete", "삭제%1\tDelete").arg(count), this, [this] { deleteContextual(); });
        refreshShortcutHints(menu);
    menu.exec(global);
        return;
    }

    // Empty spot on the image
    QAction* paste = menu.addAction(L("Paste\tCtrl+V", "붙여넣기\tCtrl+V"), this, [this] { pasteClipboard(); });
    paste->setEnabled(!m_clipboard.isEmpty());
    menu.addAction(L("Select All\tCtrl+A", "모두 선택\tCtrl+A"), this, [this] {
        setTool(Tool::Select);
        m_view->selectAll();
    });
    menu.addAction(Icons::icon("clear"), L("Clear Frame\tShift+Del", "현재 프레임 비우기\tShift+Del"), this, [this] { clearCurrentFrame(); });
    menu.addSeparator();
    QMenu* tools = menu.addMenu(L("Tools", "도구"));
    const QList<std::tuple<Tool, QString, QString>> list = {
        { Tool::Select, "cursor", L("Select\tV", "선택\tV") },  { Tool::Pencil, "pencil", L("Pencil\tP", "펜슬\tP") },
        { Tool::Pen, "pen", L("Pen\tN", "펜\tN") }, { Tool::Highlighter, "highlighter", L("Highlighter\tB", "형광펜\tB") },
        { Tool::Eraser, "eraser", L("Eraser\tE", "지우개\tE") }, { Tool::Text, "text", L("Text\tT", "텍스트\tT") },
        { Tool::Arrow, "arrow", L("Arrow\tA", "화살표\tA") },  { Tool::Line, "line", L("Line\tL", "직선\tL") },
        { Tool::Rect, "rect", L("Rectangle\tR", "사각형\tR") },    { Tool::Circle, "ellipse", L("Ellipse\tC", "원\tC") },
        { Tool::Track, "target", L("Tracker\tM", "트래커\tM") },
    };
    for (const auto& [tool, icon, label] : list) {
        if (tool == Tool::Track && !m_trackingPluginEnabled) continue;
        const Tool t = tool;
        QAction* a = tools->addAction(Icons::icon(icon), label, this, [this, t] { setTool(t); });
        a->setCheckable(true);
        a->setChecked(m_view->tool() == t);
    }
    QAction* onion = menu.addAction(Icons::icon("onion"), L("Onion Skin\tShift+O", "어니언 스킨\tShift+O"), this, [this] { setOnion(!m_onion); });
    onion->setCheckable(true);
    onion->setChecked(m_onion);
    QAction* grid = menu.addAction(Icons::icon("grid"), L("Grid\tG", "그리드\tG"), this, [this] { m_gridAction->trigger(); });
    grid->setCheckable(true);
    grid->setChecked(m_view->showGrid());
    QMenu* cmp = menu.addMenu(Icons::icon("compare"), L("Compare", "비교"));
    const QList<std::tuple<CompareMode, QString>> modes = {
        { CompareMode::Off, L("Off", "끄기") },       { CompareMode::Wipe, L("Wipe", "와이프") },
        { CompareMode::SideBySide, L("Side by Side", "좌우") }, { CompareMode::TopBottom, L("Top / Bottom", "위아래") },
        { CompareMode::Blend, L("Blend", "겹쳐 보기") }, { CompareMode::Grid, L("4-Up Grid", "4분할") },
    };
    for (const auto& [mode, label] : modes) {
        const CompareMode m = mode;
        QAction* a = cmp->addAction(label, this, [this, m] { setCompareMode(m); });
        a->setCheckable(true);
        a->setChecked(m_compareMode == m);
    }
    if (m_compareMode != CompareMode::Off) {
        cmp->addSeparator();
        cmp->addAction(Icons::icon("swap"), L("Swap A / B\tTab", "A / B 바꾸기\tTab"), this, [this] { swapCompare(); });
        QAction* editB = cmp->addAction(L("Annotate B\tShift+Tab", "B에 주석\tShift+Tab"), this, [this] {
            m_view->setActiveSide(m_view->activeSide() == 1 ? 0 : 1);
        });
        editB->setCheckable(true);
        editB->setChecked(m_view->activeSide() == 1);
    }
    menu.addSeparator();
    menu.addAction(L("Set In\tI", "In 지점\tI"), this, [this] { setLoopIn(); });
    menu.addAction(L("Set Out\tO", "Out 지점\tO"), this, [this] { setLoopOut(); });
    QAction* loopAct = menu.addAction(Icons::icon("loop"), L("Loop In/Out\tCtrl+L", "In / Out 반복\tCtrl+L"), this, [this] { toggleLoop(); });
    loopAct->setCheckable(true);
    loopAct->setChecked(loopEnabled());
    QAction* clearAct = menu.addAction(L("Clear In/Out\tAlt+X", "In / Out 지우기\tAlt+X"), this, [this] { clearLoop(); });
    {
        const int64_t in = m_soloId.isEmpty() ? m_project.timeline.loopIn : m_soloIn;
        const int64_t out = m_soloId.isEmpty() ? m_project.timeline.loopOut : m_soloOut;
        clearAct->setEnabled(out > in);
        if (out > in) loopAct->setText(L("Loop In/Out  %1 – %2\tCtrl+L", "In / Out 반복  %1 – %2\tCtrl+L").arg(in).arg(out));
    }
    menu.addSeparator();
    const bool marked = loc.source->bookmarks.count(int(loc.local));
    menu.addAction(Icons::icon("bookmark"), marked ? L("Remove Bookmark\tK", "북마크 삭제\tK") : L("Add Bookmark\tK", "북마크 추가\tK"), this,
                   [this] { toggleBookmark(); });
    menu.addAction(L("Export Frame...\tCtrl+Shift+E", "현재 프레임 저장...\tCtrl+Shift+E"), this, [this] { exportCurrentFrame(); });
    {
        // Item #33: the note of this frame, from the viewer.
        const EditTarget nt = editTarget();
        if (nt && nt.source->notes.count(nt.frame))
            menu.addAction(Icons::icon("notes"), L("View Frame Note", "프레임 메모 보기"), this, [this] { viewCurrentFrameNote(); });
        else
            menu.addAction(Icons::icon("notes"), L("Add Frame Note...\tCtrl+Shift+N", "프레임 메모 추가...\tCtrl+Shift+N"), this, [this] { writeCurrentFrameNote(true); });
    }
    menu.addSeparator();
    menu.addAction(Icons::icon("fit"), L("Fit to View\tF", "화면에 맞추기\tF"), this, [this] { m_view->fitToView(); });
    menu.addAction(L("Actual Size\tCtrl+1", "실제 크기\tCtrl+1"), this, [this] { m_view->setZoom(1.0); });
    refreshShortcutHints(menu);
    menu.exec(global);
}

void MainWindow::showTimelineMenu(int64_t frame, QPoint global)
{
    if (m_seq.total <= 0) return;
    frame = std::clamp<int64_t>(frame, 0, m_seq.total - 1);
    QMenu menu(this);
    menuTitle(menu, L("Frame %1", "프레임 %1").arg(frame));
    menu.addSeparator();
    menu.addAction(L("Go to Frame", "이 프레임으로 이동"), this, [this, frame] { goToFrame(frame); });
    menu.addSeparator();
    menu.addAction(L("Set In Here\tI", "In 지점 여기로\tI"), this, [this, frame] {
        goToFrame(frame);
        setLoopIn();
    });
    menu.addAction(L("Set Out Here\tO", "Out 지점 여기로\tO"), this, [this, frame] {
        goToFrame(frame);
        setLoopOut();
    });
    QAction* loop = menu.addAction(Icons::icon("loop"), L("Loop In/Out\tCtrl+L", "In / Out 반복\tCtrl+L"), this, [this] { toggleLoop(); });
    loop->setCheckable(true);
    loop->setChecked(loopEnabled());
    menu.addAction(L("Clear In/Out\tAlt+X", "In / Out 지우기\tAlt+X"), this, [this] { clearLoop(); });
    auto* reviewLoop = menu.addAction(L("Loop This Review Range", "이 주석 / 편집 구간 반복"), this, [this, frame] { loopReviewRange(frame); });
    reviewLoop->setEnabled(inReviewRange(m_reviewRanges, frame));
    menu.addAction(L("Previous Edit Key", "이전 편집 키"), this, [this] { jumpReviewKey(-1); });
    menu.addAction(L("Next Edit Key", "다음 편집 키"), this, [this] { jumpReviewKey(1); });
    menu.addAction(L("Stepped Playback (Bookmarks Only)", "단계 재생 (북마크만)"), this, [this] { togglePlay(true); });
    menu.addSeparator();
    menu.addAction(Icons::icon("bookmark"), L("Toggle Bookmark Here", "북마크 추가 / 삭제"), this, [this, frame] {
        goToFrame(frame);
        toggleBookmark();
    });
    if (m_splitAction && m_editor) {
        // Same command as Edit > Split Clips at Playhead (Ctrl+B), so the shortcut hint follows it.
        menu.addSeparator();
        menu.addAction(m_splitAction);
    }
    menu.addSeparator();
    menu.addAction(L("Playback FPS...  %1", "재생 FPS...  %1").arg(viewFps(), 0, 'f', 3), this, [this] {
        bool ok = false;
        const double fps = QInputDialog::getDouble(this, L("Playback FPS", "재생 FPS"), L("Frames per second", "초당 프레임"), viewFps(), 1, 240, 3, &ok);
        if (ok) setViewFps(fps);
    });
    menu.addAction(m_realtimeAction);
    refreshShortcutHints(menu);
    menu.exec(global);
}

void MainWindow::openStrokePanel(QPoint global)
{
    double w = m_brushSize, o = m_brushOpacity, t = m_textSize;
    if (const Annotation* a = firstSelected()) {
        w = a->size;
        o = a->opacity;
        if (a->type == "text") t = a->fontSize * a->scale;
    }
    m_strokePanel->setValues(w, o, t);
    m_strokePanel->popupAt(global);
}

void MainWindow::applyPenSettings(const PenSettings& settings)
{
    m_penSettings = settings.normalized();
    m_view->setPenSettings(m_penSettings);
    if (m_viewport3d && m_viewport3d->canvas()) m_viewport3d->canvas()->setPenSettings(m_penSettings);
}

void MainWindow::openPenSettings(QPoint global)
{
    if (!m_penPanel) {
        m_penPanel = new PenSettingsPanel(this);
        connect(m_penPanel, &PenSettingsPanel::settingsChanged, this, [this](const PenSettings& s) {
            applyPenSettings(s);
            m_penSettings.save();
        });
    }
    m_penPanel->setSettings(m_penSettings, m_color);
    m_penPanel->popupAt(global);
}

ABDelegate* MainWindow::makeABDelegate(QObject* parent)
{
    auto* d = new ABDelegate(RoleId, parent);
    d->state = [this](const QString& id) {
        if (id.isEmpty()) return 0;  // sessions/folders: no A/B buttons
        const Loc loc = locate(m_current);
        const bool isA = loc && loc.source->id == id;
        const bool isB = m_compareMode != CompareMode::Off && id == m_compareId;
        int s = (isA ? ABDelegate::IsA : 0) | (isB ? ABDelegate::IsB : 0);
        if (!isA && m_media.server(id)) s |= ABDelegate::CanB;
        if (isB) s |= ABDelegate::CanB;
        return s;
    };
    d->clicked = [this](const QString& id, bool b) {
        if (id.isEmpty()) return;
        if (b) chooseB(id); else chooseA(id);
    };
    return d;
}

void MainWindow::refreshProjectTree()
{
    refreshCompareBar();  // its A / B lists follow the project's sources
    const Loc loc = locate(m_current);
    const QString aId = loc ? loc.source->id : QString();
    m_tree->clear();
    QFont bold = m_tree->font();
    bold.setBold(true);

    auto* sources = new QTreeWidgetItem(m_tree, { QStringLiteral("SOURCES") });
    sources->setIcon(0, Icons::icon("folder"));
    sources->setFlags(Qt::ItemIsEnabled);
    QMap<QString, QTreeWidgetItem*> folders;
    for (const QString& name : m_project.folders) {
        auto* folder = new QTreeWidgetItem(sources, {name});
        folder->setIcon(0, Icons::icon("folder"));
        folder->setData(0, RoleKind, "folder");
        folder->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        folder->setData(0, Qt::UserRole + 2, name);
        folders[name] = folder;
    }
    for (const Source& s : m_project.sources) {
        auto* it = new QTreeWidgetItem(folders.value(s.folder, sources), { s.displayName() });
        const char* iconName = s.media.isModel3D() ? "box" : (s.media.isSequence() ? "images" : "video");
        it->setIcon(0, Icons::icon(iconName));
        it->setData(0, RoleId, s.id);
        it->setData(0, RoleKind, "source");
        it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
        const bool online = s.media.isModel3D() ? QFileInfo::exists(s.media.path) : (m_media.server(s.id) != nullptr);
        it->setToolTip(0, QDir::toNativeSeparators(s.media.firstFile()) + (online ? QString() : L("\n(offline)", "\n(오프라인)")));
        if (!online) it->setForeground(0, Pal::textFaint);
        const bool isActive = s.media.isModel3D()
            ? (isViewport3dActive() && s.id == m_activeModel3dId)
            : (!isViewport3dActive() && s.id == aId);
        if (isActive) it->setFont(0, bold);
    }
    QTreeWidgetItem* sourcesRoot = sources;
    auto* timelines = new QTreeWidgetItem(m_tree, { QStringLiteral("SESSIONS") });
    timelines->setIcon(0, Icons::icon("folder"));
    timelines->setFlags(Qt::ItemIsEnabled);
    if (m_project.hasSessions()) {
        for (int i = 0; i < m_project.sessionCount(); ++i) {
            const Session& s = m_project.sessions[i];
            auto* tl = new QTreeWidgetItem(timelines, { s.name });
            tl->setIcon(0, Icons::icon("film"));
            tl->setData(0, RoleKind, "session");
            tl->setData(0, RoleSessionIndex, i);  // session index
            tl->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            if (i == m_project.currentSession) tl->setFont(0, bold);
        }
    } else {
        // Legacy: single timeline shown as one session
        auto* tl = new QTreeWidgetItem(timelines, { m_project.timeline.name });
        tl->setIcon(0, Icons::icon("film"));
        tl->setData(0, RoleKind, "timeline");
        tl->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        if (m_soloId.isEmpty()) tl->setFont(0, bold);
    }
    m_tree->expandAll();
}

void MainWindow::refreshClipList()
{
    m_fillingClipList = true;
    m_clipList->clear();
    for (const QString& uid : videoClipOrder()) {
        const TimelineClip& c = *m_project.timeline.clip(uid);
        const Source* s = m_project.find(c.sourceId);
        if (!s) continue;
        QString label = c.name.isEmpty() ? s->displayName() : c.name;
        if (c.trimmed()) label += QStringLiteral("  [%1–%2]").arg(c.in).arg(c.out < 0 ? std::max(0, s->frameCount - 1) : c.out);
        if (c.track > 0) label += QStringLiteral("  · V%1").arg(c.track + 1);
        auto* item = new QListWidgetItem(Icons::icon(s->media.isSequence() ? "images" : "video"), label);
        item->setData(RoleId, c.sourceId);
        item->setData(RoleKind, "source");
        item->setData(RoleClip, c.uid);
        item->setToolTip(QDir::toNativeSeparators(s->media.firstFile()));
        if (!m_media.server(c.sourceId)) item->setForeground(Pal::textFaint);
        m_clipList->addItem(item);
    }
    m_fillingClipList = false;
}

void MainWindow::refreshProperties()
{
    auto* form = static_cast<QFormLayout*>(m_props->layout());
    // The FPS box below calls back into this function from its own valueChanged signal, so its
    // row must not be destroyed synchronously (that freed the spin box mid-signal and crashed).
    while (form->rowCount() > 0) {
        const QFormLayout::TakeRowResult row = form->takeRow(0);
        for (QLayoutItem* item : { row.labelItem, row.fieldItem }) {
            if (!item) continue;
            if (QWidget* w = item->widget()) {
                w->hide();
                w->deleteLater();
            }
            delete item;
        }
    }
    form->setContentsMargins(12, 12, 12, 12);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(8);
    // QFormLayout has no useful sizeHint until the new rows have been laid out once. The scroll
    // area would otherwise squeeze the rows into the viewport instead of scrolling them.
    auto settleHeight = [this] {
        if (!m_props || !m_props->layout()) return;
        m_props->layout()->activate();
        m_props->setMinimumHeight(m_props->sizeHint().height());
    };
    QTimer::singleShot(0, m_props, settleHeight);
    auto row = [&](const QString& k, const QString& v) {
        auto* key = new QLabel(k);
        key->setObjectName("FormKey");
        auto* val = new QLabel(v);
        val->setTextInteractionFlags(Qt::TextSelectableByMouse);
        val->setWordWrap(true);
        form->addRow(key, val);
    };
    const Loc loc = locate(m_current);
    if (!loc) {
        row(L("Timeline", "타임라인"), m_project.timeline.name);
        QTimer::singleShot(0, m_props, settleHeight);
        return;
    }
    const MediaInfo& i = loc.server->info();
    row(L("Name", "이름"), loc.source->displayName());
    row(L("Resolution", "해상도"), QStringLiteral("%1 × %2").arg(i.width).arg(i.height));
    row(L("Codec", "코덱"), i.codec);
    row(L("Pixel Format", "픽셀"), i.pixelFormat);
    row(L("Decoder", "디코더"), i.decoderName.isEmpty() ? QStringLiteral("—") : i.decoderName);
    if (!loc.segment->clipId.isEmpty() && (loc.segment->offset > 0 || loc.segment->count < i.frameCount))
        row(L("Clip Range", "클립 범위"), L("%1 – %2  (%3 of %4 frames)", "%1 – %2  (%4프레임 중 %3)")
                                               .arg(loc.segment->sourceFrame(0)).arg(loc.segment->sourceFrame(loc.segment->count - 1))
                                               .arg(loc.segment->count).arg(i.frameCount));
    row(L("Source FPS", "원본 FPS"), QString::number(i.fps, 'f', 3) + (i.variableFrameRate ? L("  (variable)", "  (가변)") : QString()));
    row(L("Frames", "프레임"), QString::number(i.frameCount));
    row(L("Duration", "길이"), L("%1 s", "%1초").arg(i.duration, 0, 'f', 2));
    {
        QString audio = L("None", "없음");
        auto it = m_audioClips.find(loc.source->id);
        if (loc.source->media.isSequence()) audio = L("None", "없음");
        else if (it == m_audioClips.end()) audio = L("Loading…", "불러오는 중…");
        else if (it->second) audio = L("Stereo 48 kHz · %1 s", "스테레오 48 kHz · %1초").arg(it->second->duration(), 0, 'f', 2);
        row(L("Audio", "오디오"), audio);
    }

    auto* fps = new QDoubleSpinBox;
    fps->setRange(1, 240);
    fps->setDecimals(3);
    fps->setValue(viewFps());
    fps->setKeyboardTracking(false);
    fps->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    fps->setFixedSize(104, Ui::controlMd);
    connect(fps, &QDoubleSpinBox::valueChanged, this, [this](double v) { setViewFps(v); });
    auto* key = new QLabel(m_soloId.isEmpty() ? L("Timeline FPS", "타임라인 FPS") : L("Playback FPS", "재생 FPS"));
    key->setObjectName("FormKey");
    form->addRow(key, fps);
    row(L("Cache", "캐시"), L("Up to %1 · GPU Y'CbCr frames", "최대 %1 · GPU Y'CbCr 프레임").arg(formatBytes(m_media.cacheBudget())));
    QTimer::singleShot(0, m_props, settleHeight);

}

void MainWindow::refreshAllPanels()
{
    // The whole project was just replaced (new project / open). Every dock that was already
    // visible must be rebuilt from the new project, otherwise it keeps the previous project's
    // rows (notably the Layers list). The per-dock refresh helpers are no-ops while their dock
    // is hidden, and each dock also refreshes itself the next time it is shown, so this is safe
    // to call unconditionally.
    invalidateLayerThumbs();
    refreshLayerPanel();
    refreshAnimPanel();
    refreshProperties();
    refreshNotes();
    syncNoteEditor();
    refreshMotionGraph();
    refreshMarks();
    refreshCompareBar();
    if (m_editor) refreshTimelineEditor(true);
}

void MainWindow::setDirty(bool dirty)
{
    m_dirty = dirty;
    updateTitle();
}

void MainWindow::updateTitle()
{
    QString name = m_projectPath.isEmpty() ? L("Untitled", "제목 없음") : QFileInfo(m_projectPath).completeBaseName();
    const Loc loc = locate(m_current);
    QString where = m_soloId.isEmpty() ? m_project.timeline.name : (loc ? loc.source->displayName() : QString());
    setWindowTitle(QStringLiteral("%1%2  ·  %3 — %4").arg(name, m_dirty ? " *" : "", where, Edition::productName()));
}

void MainWindow::updateReadout()
{
    if (isViewport3dActive()) {
        const int64_t total = std::max<int64_t>(1, m_total3dFrames);
        m_readout->setText(QStringLiteral("%1   %2 / %3")
                               .arg(timecode(m_current3dFrame, viewFps()))
                               .arg(m_current3dFrame)
                               .arg(total));
        return;
    }
    if (m_seq.total <= 0) {
        m_readout->clear();
        return;
    }
    m_readout->setText(m_current < 0 ? QString()
                                     : QStringLiteral("%1   %2 / %3").arg(timecode(m_current, viewFps())).arg(m_current).arg(std::max<int64_t>(0, m_seq.total)));
    updateHud();
}

void MainWindow::changeCacheBudget()
{
    const qint64 ram = totalPhysicalMemory();
    QSettings s;
    QDialog dlg(this);
    dlg.setWindowTitle(L("Cache Memory", "캐시 메모리"));
    dlg.setMinimumWidth(460);
    auto* v = new QVBoxLayout(&dlg);
    v->setContentsMargins(20, 18, 20, 16);
    v->setSpacing(4);
    auto* info = new QLabel(L("Decoded frames are kept in RAM for real-time playback.\nThis device: %1 · in use now: %2 (frames %3)",
                              "실시간 재생을 위해 디코딩한 프레임을 RAM에 보관합니다.\n이 기기: %1 · 현재 사용: %2 (프레임 %3)")
                                .arg(formatBytes(ram), formatBytes(std::max<qint64>(0, Platform::processMemory())), formatBytes(m_media.cacheUsed())));
    info->setObjectName("Muted");
    v->addWidget(info);
    auto* group = new QButtonGroup(&dlg);
    const bool custom = s.contains("cacheBudgetBytes");
    const int preset = std::clamp(s.value("cache/preset", 1).toInt(), 0, 2);
    const std::pair<int, QString> presets[] = { { 0, L("Light", "가볍게") }, { 1, L("Balanced (recommended)", "균형 (권장)") }, { 2, L("High", "높게") } };
    for (const auto& [id, name] : presets) {
        auto* r = new QRadioButton(QStringLiteral("%1  ·  %2").arg(name, formatBytes(Platform::cacheBudgetForPreset(id))));
        r->setChecked(!custom && preset == id);
        group->addButton(r, id);
        v->addWidget(r);
    }
    auto* customRow = new QHBoxLayout;
    auto* customRadio = new QRadioButton(L("Custom", "직접 지정"));
    customRadio->setChecked(custom);
    group->addButton(customRadio, 3);
    auto* gb = new QDoubleSpinBox;
    gb->setRange(0.25, std::max(1.0, double(ram >> 20) / 1024.0 - 2.0));
    gb->setDecimals(2);
    gb->setSingleStep(0.5);
    gb->setSuffix(QStringLiteral(" GB"));
    gb->setValue(m_media.cacheBudget() / double(qint64(1) << 30));
    connect(gb, &QDoubleSpinBox::valueChanged, customRadio, [customRadio] { customRadio->setChecked(true); });
    customRow->addWidget(customRadio);
    customRow->addWidget(gb);
    customRow->addStretch(1);
    v->addLayout(customRow);
    v->addSpacing(6);
    auto* adaptive = new QCheckBox(L("Adaptive: give memory back when the system runs low", "적응형: 시스템 메모리가 부족하면 자동으로 줄이기"));
    adaptive->setChecked(m_adaptiveMemory);
    v->addWidget(adaptive);
    auto* trim = new QCheckBox(Platform::isAndroid() ? L("Free memory in the background", "백그라운드에서 메모리 비우기")
                                                     : L("Free memory while minimized", "최소화하면 메모리 비우기"));
    trim->setChecked(m_trimInBackground);
    v->addWidget(trim);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    v->addWidget(buttons);
    if (dlg.exec() != QDialog::Accepted) return;

    qint64 bytes = 0;
    if (group->checkedId() == 3) {
        bytes = qint64(gb->value() * double(qint64(1) << 30));
        s.setValue("cacheBudgetBytes", bytes);
    } else {
        s.remove("cacheBudgetBytes");
        s.setValue("cache/preset", std::max(0, group->checkedId()));
        bytes = Platform::cacheBudgetForPreset(std::max(0, group->checkedId()));
    }
    m_media.setCacheBudget(std::clamp<qint64>(bytes, qint64(256) << 20, std::max<qint64>(qint64(512) << 20, ram - (qint64(2) << 30))));
    m_adaptiveMemory = adaptive->isChecked();
    m_trimInBackground = trim->isChecked();
    s.setValue("memory/adaptive", m_adaptiveMemory);
    s.setValue("memory/trimWhenMinimized", m_trimInBackground);
    checkMemory();
    refreshProperties();
    showToast(L("Frame cache: up to %1", "프레임 캐시: 최대 %1").arg(formatBytes(m_media.cacheBudget())));
}

qint64 MainWindow::totalPhysicalMemory() { return Platform::totalPhysicalMemory(); }

void MainWindow::checkMemory()
{
    const qint64 limit = m_media.cachePressureLimit();
    const qint64 avail = m_adaptiveMemory ? Platform::availablePhysicalMemory() : -1;
    if (avail < 0) {
        if (limit > 0) m_media.setCachePressureLimit(0);
        m_memoryPressure = false;
        return;
    }
    const qint64 reserve = Platform::memoryReserve();
    const qint64 used = m_media.cacheUsed();
    const qint64 floor = qint64(192) << 20;  // the frames around the playhead always stay
    if (avail < reserve) {
        // Give back what the system is short of, plus a margin.
        const qint64 next = std::max(floor, used - (reserve - avail) - (qint64(128) << 20));
        if (limit <= 0 || next < limit) {
            m_media.setCachePressureLimit(next);
            if (!m_memoryPressure)
                qInfo().noquote() << "Memory: system is low on RAM, frame cache limited to" << formatBytes(next);
            m_memoryPressure = true;
        }
    } else if (limit > 0) {
        // Enough RAM again: raise the limit gradually (refilling at once would swing straight back).
        const qint64 spare = avail - reserve;
        if (spare > (qint64(256) << 20)) {
            const qint64 next = limit + spare / 2;
            if (next >= m_media.cacheBudget()) {
                m_media.setCachePressureLimit(0);
                m_memoryPressure = false;
                qInfo().noquote() << "Memory: frame cache back to" << formatBytes(m_media.cacheBudget());
            } else {
                m_media.setCachePressureLimit(next);
            }
        }
    }
}

void MainWindow::releaseForBackground()
{
    if (!m_trimInBackground || m_playing || m_releasedForBackground) return;
    const bool hidden = Platform::isAndroid() ? QGuiApplication::applicationState() != Qt::ApplicationActive : isMinimized();
    if (!hidden) return;
    // Stop filling the cache in the background and give most of it back; the playhead's
    // neighbourhood comes back on its own when the window returns.
    m_media.setActive({});
    m_media.trimCache(Platform::isAndroid() ? 0 : m_media.cacheBudget() / 4);
    if (m_editor) m_editor->clearThumbnails();
    m_releasedForBackground = true;
    qInfo().noquote() << "Memory: released frame cache while in the background, now" << formatBytes(m_media.cacheUsed());
}

void MainWindow::resumeFromBackground()
{
    if (!m_releasedForBackground) return;
    m_releasedForBackground = false;
    m_shownKey.clear();
    if (m_seq.total > 0) goToFrame(m_current);  // requests the frame again and restarts the fill
}

void MainWindow::autosaveForBackground()
{
    if (!m_dirty) return;
    if (!m_projectPath.isEmpty()) {
        QString error;
        if (m_project.save(m_projectPath, &error)) setDirty(false);
        return;
    }
    // Never saved: keep a recovery copy that the next start offers to open.
    const QString dir = Platform::documentsDir();
    QDir().mkpath(dir);
    QString error;
    const QString path = QDir(dir).filePath(QStringLiteral("Recovered project.frvm"));
    if (m_project.save(path, &error)) QSettings().setValue("recovery/path", path);
}

void MainWindow::changeEvent(QEvent* e)
{
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::WindowStateChange && m_fullscreenBtn)
        m_fullscreenBtn->setChecked(m_borderlessFullscreen || isFullScreen());
    if (e->type() != QEvent::WindowStateChange || Platform::isAndroid()) return;
    if (isMinimized()) {
        m_backgroundTimer.start();
    } else {
        m_backgroundTimer.stop();
        resumeFromBackground();
    }
}

void MainWindow::resizeEvent(QResizeEvent* e)
{
    QMainWindow::resizeEvent(e);
    // While the fullscreen transition is still settling the window size, keep pushing back the
    // one-shot repaint so the viewer is drawn once, at the final geometry.
    if (m_viewChangingState) m_viewSettleTimer.start();
    updateResponsiveLayout();
}

void MainWindow::fitTransportBar()
{
    if (!m_bottomBar || m_transportCollapse.isEmpty()) return;
    auto* h = static_cast<QBoxLayout*>(m_bottomBar->layout());
    // Width the bar needs at its widgets' natural sizes with `shown` of the optional ones.
    auto need = [&](const QSet<QWidget*>& shown) {
        const QMargins m = h->contentsMargins();
        int total = m.left() + m.right(), items = 0;
        for (int i = 0; i < h->count(); ++i) {
            QLayoutItem* it = h->itemAt(i);
            if (QWidget* w = it->widget()) {
                if (m_transportCollapse.contains(w) ? !shown.contains(w) : w->isHidden()) continue;
                total += std::min(std::max(w->sizeHint().width(), w->minimumWidth()), w->maximumWidth());
            } else if (QSpacerItem* s = it->spacerItem()) {
                total += s->sizeHint().width();
            }
            ++items;
        }
        return total + std::max(0, items - 1) * h->spacing();
    };
    // The bar itself never holds the window wide: it sheds optional controls instead.
    m_bottomBar->setMinimumWidth(need({}));
    QSet<QWidget*> shown(m_transportCollapse.begin(), m_transportCollapse.end());
    for (QWidget* w : m_transportCollapse) {
        if (need(shown) <= m_bottomBar->width()) break;
        shown.remove(w);
    }
    for (QWidget* w : m_transportCollapse)
        if (w->isHidden() == shown.contains(w)) w->setVisible(shown.contains(w));
}

void MainWindow::updateResponsiveLayout()
{
    if (!m_bottomBar) return;
    // Phones and narrow windows: fewer readouts in the transport bar, all menus under one button,
    // and in portrait the panels go under the viewer instead of beside it.
    const bool compact = width() < 900;
    const bool portrait = Platform::isAndroid() && height() > width();
    fitTransportBar();
    if (m_mainSplit && m_rightPane) {
        const Qt::Orientation want = portrait ? Qt::Vertical : Qt::Horizontal;
        if (m_mainSplit->orientation() != want) {
            m_mainSplit->setOrientation(want);
            m_mainSplit->insertWidget(portrait ? 0 : 1, m_rightPane);  // viewer on top in portrait
            if (portrait) m_mainSplit->setSizes({ height() * 3 / 5, height() * 2 / 5 });
            else m_mainSplit->setSizes({ 260, std::max(400, width() - 260) });
            if (m_leftSplit) m_leftSplit->setSizes({ 1, 1 });
            QTimer::singleShot(0, m_view, &Viewport::fitToView);  // the picture fits the rotated viewer
        }
    }
    if (compact == m_compactUi || m_topMenus.isEmpty()) return;
    m_compactUi = compact;
    if (!Platform::isAndroid()) return;  // desktop keeps its menu bar; it scrolls on its own
    menuBar()->clear();
    if (compact) {
        if (!m_compactMenu) m_compactMenu = new QMenu(L("Menu", "메뉴"), this);
        m_compactMenu->clear();
        for (QMenu* m : m_topMenus) m_compactMenu->addMenu(m);
        menuBar()->addMenu(m_compactMenu);
    } else {
        for (QMenu* m : m_topMenus) menuBar()->addMenu(m);
    }
}

void MainWindow::closeEvent(QCloseEvent* e)
{
    if (!maybeSave()) {
        e->ignore();
        return;
    }
    if (m_viewerOnly) setViewerOnly(false);  // remember the real layout, not the focus view
    QSettings().setValue("geometry", saveGeometry());
    saveLayout();
    e->accept();
}



