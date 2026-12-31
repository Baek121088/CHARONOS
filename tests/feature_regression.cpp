#include "ui/MainWindow.h"
#include "Lang.h"
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#undef near  // windef.h macros clash with helpers below
#undef far
#endif
#include "ui/Style.h"
#include "model/AnnotationPainter.h"
#include "export/Exporter.h"
#include "ui/ExportDialog.h"
#include "ui/FrameExportDialog.h"
#include "ui/HotkeyManager.h"
#include "ui/ConsoleDock.h"
#include "ui/Timeline.h"
#include "ui/Palette.h"
#include "media/VideoDecoder.h"
#include "ai/McpServer.h"
#include "ui/Icons.h"
#include "ui/MotionGraph.h"
#include "ui/TimelineEditor.h"
#include "ui/LayerWidgets.h"
#include "ui/AdjustEditor.h"
#include "model/Adjust.h"
#include "media/ImageSequenceSource.h"
#include "model/NoteClips.h"
#include "model/TimelineModel.h"
#include "analysis/AnalysisFilter.h"
#include "media/AudioMix.h"
#include "media/AudioClip.h"
#include "media/FrameCache.h"
#include "app/UpdateChecker.h"
#include "ui/CompareBar.h"
#include "ui/PenSettingsPanel.h"
#include "ui/FrameNotesPanel.h"
#include "ui/Viewport3D.h"
#include "model/SceneAnimator3D.h"
#include "app/Open3DRelay.h"
#include <QSlider>
#include <atomic>
#include <thread>
#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QClipboard>
#include <QToolBar>
#include <QContextMenuEvent>
#include <QTextList>
#include <QTextLayout>
#include <QAction>
#include <QAbstractItemView>
#include <QComboBox>
#include <QColorDialog>
#include <QProcess>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QTreeWidgetItemIterator>
#include <QTextDocument>
#include <QLabel>
#include <QCheckBox>
#include <QFileDialog>
#include <QFontComboBox>
#include <QSpinBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QScreen>
#include <QScrollArea>
#include <QStackedWidget>
#include <QLayout>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QSlider>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>
#include <QApplication>
#include <QBuffer>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QImageWriter>
#include <QImageReader>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QSplitter>
#include <QMimeData>
#include <QPainter>
#include <QPointingDevice>
#include <QSettings>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSurfaceFormat>
#include <QTabletEvent>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QThread>
#include <memory>
#include <limits>

class CountingUhdSource final : public FrameSource {
    MediaInfo data;
    QImage image{3840,2160,QImage::Format_RGBA8888};
public:
    std::atomic<int> decoded{0};
    CountingUhdSource() { data.width=3840; data.height=2160; data.fps=60; data.frameCount=300; image.fill(Qt::black); }
    const MediaInfo& info() const override { return data; }
    bool decode(int64_t, QImage& out, QString*) override { ++decoded; out=image; return true; }
};

class SlowLoopSource final : public FrameSource {
    MediaInfo data;
    QImage image{64,48,QImage::Format_RGBA8888};
public:
    std::atomic<bool> delayFirst{false};
    SlowLoopSource() { data.width=64; data.height=48; data.fps=24; data.frameCount=24; image.fill(Qt::black); }
    const MediaInfo& info() const override { return data; }
    bool decode(int64_t index, QImage& out, QString*) override {
        if (index==0 && delayFirst) QThread::msleep(180);
        out=image; return true;
    }
};

class FeatureRegression : public QObject {
    Q_OBJECT
    QTemporaryDir temp{QCoreApplication::applicationDirPath()+"/qa-temp-XXXXXX"};
    std::unique_ptr<MainWindow> window;
    Annotation rect(QString id = "rect") {
        Annotation a;
        a.id = id; a.type = "rect"; a.x = .12; a.y = .2; a.w = .18; a.h = .24;
        a.color = Qt::red; a.size = 3;
        return a;
    }
    static void drag(Viewport& v, QPointF from, QPointF to, Qt::KeyboardModifiers mods = {}) {
        QMouseEvent press(QEvent::MouseButtonPress, from, v.mapToGlobal(from.toPoint()), Qt::LeftButton, Qt::LeftButton, mods);
        QApplication::sendEvent(&v, &press);
        QMouseEvent move(QEvent::MouseMove, to, v.mapToGlobal(to.toPoint()), Qt::NoButton, Qt::LeftButton, mods);
        QApplication::sendEvent(&v, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, to, v.mapToGlobal(to.toPoint()), Qt::LeftButton, Qt::NoButton, mods);
        QApplication::sendEvent(&v, &release);
    }
    void drop(QWidget* target, const QString& path) {
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(path)});
        QDragEnterEvent enter(QPoint(30,30), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &enter);
        QVERIFY(enter.isAccepted());
        QDragMoveEvent move(QPoint(30,30), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &move);
        QVERIFY(move.isAccepted());
        QDropEvent dropped(QPointF(30,30), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &dropped);
        QVERIFY(dropped.isAccepted());
    }
    // ===================================================================== 1.1
    // Window screenshot with the viewer's own rendering on top (a window grab reuses the GL
    // widget's last composed frame, without the annotation overlay).
    static bool windowShot(MainWindow& w, const QString& path) {
        QImage shot=w.grab().toImage();
        const QImage view=w.m_view->grabFramebuffer();
        QPainter p(&shot);
        p.drawImage(QRectF(w.m_view->mapTo(&w,QPoint(0,0)),QSizeF(w.m_view->size())),view);
        p.end();
        return shot.save(path);
    }
    static bool near(const QColor& a, const QColor& b, int tol) {
        return std::abs(a.red()-b.red())<=tol && std::abs(a.green()-b.green())<=tol && std::abs(a.blue()-b.blue())<=tol;
    }
    static QColor viewPixel(Viewport& v, QPointF media) {
        const QImage img=v.grabFramebuffer();
        const QPointF p=v.mediaToWidget().map(media)*v.devicePixelRatioF();
        return img.pixelColor(std::clamp(int(p.x()),0,img.width()-1),std::clamp(int(p.y()),0,img.height()-1));
    }
    static void press(QWidget* w, QPointF at, Qt::KeyboardModifiers mods={}) {
        QMouseEvent e(QEvent::MouseButtonPress,at,w->mapToGlobal(at.toPoint()),Qt::LeftButton,Qt::LeftButton,mods); QApplication::sendEvent(w,&e);
    }
    static void moveTo(QWidget* w, QPointF at, Qt::KeyboardModifiers mods={}) {
        QMouseEvent e(QEvent::MouseMove,at,w->mapToGlobal(at.toPoint()),Qt::NoButton,Qt::LeftButton,mods); QApplication::sendEvent(w,&e);
    }
    static void release(QWidget* w, QPointF at, Qt::KeyboardModifiers mods={}) {
        QMouseEvent e(QEvent::MouseButtonRelease,at,w->mapToGlobal(at.toPoint()),Qt::LeftButton,Qt::NoButton,mods); QApplication::sendEvent(w,&e);
    }
    static void dragOn(QWidget* w, QPointF from, QPointF to, Qt::KeyboardModifiers mods={}) {
        press(w,from,mods);
        for (int i=1;i<=6;++i) moveTo(w,from+(to-from)*(i/6.0),mods);
        release(w,to,mods);
    }
    static void key(QWidget* w, int k, Qt::KeyboardModifiers mods={}) {
        QKeyEvent over(QEvent::ShortcutOverride,k,mods); QApplication::sendEvent(w,&over);
        QKeyEvent down(QEvent::KeyPress,k,mods); QApplication::sendEvent(w,&down);
    }
    QString videoClipOf(MainWindow& w, const QString& sourceId) {
        for (const TimelineClip& c : w.m_project.timeline.clips) if (c.isVideo() && c.sourceId==sourceId) return c.uid;
        return {};
    }
    void showEditor(MainWindow& w) {
        QAction* show=w.findChild<QAction*>("Window/Timeline");
        if (w.m_editorDock->isHidden()) show->trigger();
        QTRY_VERIFY(w.m_editorDock->isVisible());
        w.m_editorDock->resize(1300,330); QTest::qWait(60);
        w.m_editor->zoomToFit(); QTest::qWait(60);
    }

    QStringList videoClipOrder(MainWindow& w) { return w.videoClipOrder(); }
    // With two or more monitors, test windows open on the last one (keeps the main monitor free).
    static void onLastScreen(QWidget& w) {
        const auto screens = QGuiApplication::screens();
        if (screens.size() > 1) w.move(screens.back()->availableGeometry().topLeft() + QPoint(40, 40));
    }
private slots:
    void initTestCase() {
        QVERIFY(temp.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
        QApplication::setOrganizationName("CHARONOS-regression");
        QApplication::setApplicationName("features");
        qputenv("CHARONOS_NO_UPDATE_CHECK", "1");  // no network from the checks
        // Test windows listen on their own --open-3d pipe, never on a running CHARONOS's one.
        qputenv("CHARONOS_OPEN3D_PIPE", QByteArray("charonos-open3d-regression-") + QByteArray::number(QCoreApplication::applicationPid()));
        // The 1.1 checks expect every tool on screen; 1.2 starts with only the two left panels.
        QSettings().setValue("layout/toolStrip", true);
        QSettings().setValue("layout/clipBar", true);
        window = std::make_unique<MainWindow>();
        window->resize(1200, 850);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    }
    void selectionOnStartup() { QCOMPARE(window->m_view->tool(), Tool::Select); }

    // 1.2: a video clip picked anywhere (Sources list, timeline) moves with its linked sound.
    void linkedPictureAndSoundMoveTogether() {
        MainWindow w; w.resize(1200,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-audio-loop.mp4"});
        w.setSolo(QString());
        showEditor(w); w.refreshTimelineEditor(true);
        const QString id=w.m_project.sources[0].id, v=videoClipOf(w,id);
        const TimelineClip* video=w.m_project.timeline.clip(v); QVERIFY(video); QVERIFY(!video->link.isEmpty());
        const QString a=video->link;
        // Picking the picture alone (as the Sources list does) selects its sound too.
        w.m_editor->setSelectedClip(v);
        QVERIFY(w.m_editor->selectedClips().contains(a));
        const qint64 vStart=w.m_project.timeline.clip(v)->start, aStart=w.m_project.timeline.clip(a)->start;
        w.m_editor->nudgeSelection(5);
        QCOMPARE(w.m_project.timeline.clip(v)->start,vStart+5); QCOMPARE(w.m_project.timeline.clip(a)->start,aStart+5);
        // A drag on the picture takes the sound along as well.
        w.m_editor->setSelectedClips({});
        const QPointF from=w.m_editor->clipPoint(v,0.5), to=from+QPointF(40,0);
        dragOn(w.m_editor->canvas(),from,to);
        const qint64 dv=w.m_project.timeline.clip(v)->start-(vStart+5), da=w.m_project.timeline.clip(a)->start-(aStart+5);
        QVERIFY(dv>0); QCOMPARE(da,dv);
        // A sound clip on a locked track keeps its picture in place instead of splitting the pair.
        TrackState locked=w.m_project.timeline.audioTracks[0]; locked.locked=true; w.setTrackState(1,0,locked);
        w.refreshTimelineEditor(true);
        const qint64 before=w.m_project.timeline.clip(v)->start;
        w.m_editor->setSelectedClip(v); w.m_editor->nudgeSelection(3);
        QCOMPARE(w.m_project.timeline.clip(v)->start,before);
        w.m_dirty=false;
    }

    // 1.2: compare bar with A / B lists, B offset and swap.
    void compareBarPicksSourcesAndOffsetsB() {
        MainWindow w; w.resize(1400,900); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));

        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-audio-loop.mp4"});
        w.importPaths({dir+"/qa-silhouette.mp4"});
        const QString a=w.m_project.sources[0].id, b=w.m_project.sources[1].id;
        w.setSolo(a);
        QVERIFY(w.m_compareBar->isHidden());
        w.setCompareSource(b);
        QVERIFY(w.m_compareBar->isVisible());
        QCOMPARE(w.m_compareMode,CompareMode::SideBySide);  // the friendlier default layout
        auto* bList=w.m_compareBar->findChild<QComboBox*>("CompareB"); QVERIFY(bList); QCOMPARE(bList->currentData().toString(),b);
        w.setCompareByTime(false);
        w.goToFrame(0);
        QCOMPARE(w.compareFrameFor(0),int64_t(0));
        w.setCompareOffset(6);
        QCOMPARE(w.compareFrameFor(0),int64_t(6)); QCOMPARE(w.compareFrameFor(10),int64_t(16));
        auto* offset=w.m_compareBar->findChild<QSpinBox*>("CompareOffset"); QVERIFY(offset); QCOMPARE(offset->value(),6);
        w.setCompareByTime(true);
        QCOMPARE(w.compareFrameFor(0),int64_t(6));  // 24 fps both: 6 frames = 0.25 s
        QTest::qWait(300);

        QVERIFY(w.grab().save(dir+"/qa-compare-bar.png"));

        w.swapCompare();
        QCOMPARE(w.m_soloId,b); QCOMPARE(w.m_compareId,a); QCOMPARE(w.m_compareOffset,-6);
        w.setCompareMode(CompareMode::Off);
        QVERIFY(w.m_compareBar->isHidden());
        w.m_dirty=false;
    }

    // 1.2: a project saved on Android (or another PC) opens here when its media sits next to it.
    void projectFromAnotherDeviceFindsMediaByName() {
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkpath("media"));
        const QString media=dir.path()+"/media/qa-audio-loop.mp4";
        QVERIFY(QFile::copy(QApplication::applicationDirPath()+"/qa-audio-loop.mp4",media));
        Project p; Source s; s.id=Project::newSourceId(); s.media.kind=MediaRef::Kind::Video; s.media.path=media; s.media.fileName="qa-audio-loop.mp4";
        p.sources<<s;
        const QString file=dir.path()+"/shot.frvm"; QString error; QVERIFY(p.save(file,&error));
        QFile f(file); QVERIFY(f.open(QIODevice::ReadOnly)); QByteArray json=f.readAll(); f.close();
        QVERIFY(json.contains(media.toUtf8()));
        json.replace(media.toUtf8(),"/storage/emulated/0/Movies/Shots/qa-audio-loop.mp4");  // where the phone had it
        json.replace("\"media/qa-audio-loop.mp4\"","\"qa-audio-loop.mp4\"");                  // a different folder layout
        QVERIFY(f.open(QIODevice::WriteOnly|QIODevice::Truncate)); f.write(json); f.close();
        Project q; QVERIFY(q.load(file,&error));
        QCOMPARE(q.sources.size(),qsizetype(1));
        QCOMPARE(QFileInfo(q.sources[0].media.path).canonicalFilePath(),QFileInfo(media).canonicalFilePath());
    }

    void updateCheckVersionsAndAssets() {
        QCOMPARE(UpdateChecker::compareVersions("v1.2.0","1.1.9"),1);
        QCOMPARE(UpdateChecker::compareVersions("1.2","1.2.0"),0);
        QCOMPARE(UpdateChecker::compareVersions("1.2.0-beta","1.2.0"),-1);
        QCOMPARE(UpdateChecker::compareVersions("1.10.0","1.9.9"),1);
        const QStringList names{ "CHARONOS-1.3.0-source.zip", "CHARONOS-Lite-1.3.0-Setup-x64.exe", "CHARONOS-1.3.0-Setup-x64.exe",
                                 "CHARONOS-Lite-1.3.0-android-arm64.apk", "CHARONOS-1.3.0-win64-portable.zip" };
        QCOMPARE(UpdateChecker::pickAsset(names,false,false),2);
        QCOMPARE(UpdateChecker::pickAsset(names,true,false),1);
        QCOMPARE(UpdateChecker::pickAsset(names,true,true),3);
        QJsonObject asset; asset["name"]="CHARONOS-9.0.0-Setup-x64.exe"; asset["browser_download_url"]="https://example.invalid/a.exe"; asset["size"]=1048576;
        QJsonObject rel; rel["tag_name"]="v9.0.0"; rel["name"]="CHARONOS 9"; rel["body"]="notes"; rel["html_url"]="https://example.invalid/r";
        rel["assets"]=QJsonArray{ asset };
        const QByteArray json=QJsonDocument(rel).toJson();
        QString error; const auto r=UpdateChecker::parseRelease(json,false,false,&error);
        QVERIFY(error.isEmpty()); QCOMPARE(r.version,QString("9.0.0")); QCOMPARE(r.assetName,QString("CHARONOS-9.0.0-Setup-x64.exe"));
        QCOMPARE(r.assetSize,qint64(1048576));
        UpdateChecker::parseRelease(QJsonDocument(QJsonObject{ { "message", "API rate limit exceeded" } }).toJson(),false,false,&error);
        QCOMPARE(error,QString("API rate limit exceeded"));
    }

    void updateCheckAgainstPublishedRelease() {
        // Mirrors the published v0.0.1 release of Baek121088/CHARONOS (assets and URLs).
        QJsonObject a1; a1["name"]="CHARONOS-Portable-x64-v0.0.1.zip";
        a1["browser_download_url"]="https://github.com/Baek121088/CHARONOS/releases/download/v0.0.1/CHARONOS-Portable-x64-v0.0.1.zip"; a1["size"]=150541700;
        QJsonObject a2; a2["name"]="CHARONOS-Setup-x64.exe";
        a2["browser_download_url"]="https://github.com/Baek121088/CHARONOS/releases/download/v0.0.1/CHARONOS-Setup-x64.exe"; a2["size"]=114576860;
        QJsonObject a3; a3["name"]="RELEASE_NOTES.md";
        a3["browser_download_url"]="https://github.com/Baek121088/CHARONOS/releases/download/v0.0.1/RELEASE_NOTES.md"; a3["size"]=2202;
        QJsonObject a4; a4["name"]="SHA256SUMS.txt";
        a4["browser_download_url"]="https://github.com/Baek121088/CHARONOS/releases/download/v0.0.1/SHA256SUMS.txt"; a4["size"]=311;
        QJsonObject rel; rel["tag_name"]="v0.0.1"; rel["name"]="CHARONOS v0.0.1"; rel["body"]="Initial public release.";
        rel["html_url"]="https://github.com/Baek121088/CHARONOS/releases/tag/v0.0.1";
        rel["assets"]=QJsonArray{ a1, a2, a3, a4 };
        QString error;
        const auto r=UpdateChecker::parseRelease(QJsonDocument(rel).toJson(),false,false,&error);
        QVERIFY(error.isEmpty());
        QCOMPARE(r.tag,QString("v0.0.1"));
        QCOMPARE(r.version,QString("0.0.1"));
        QCOMPARE(r.assetName,QString("CHARONOS-Setup-x64.exe"));
        QCOMPARE(r.assetSize,qint64(114576860));
        // The release page comes from the configured repository, never from API data.
        QCOMPARE(r.page,QString("https://github.com/Baek121088/CHARONOS/releases"));
        // The download URL is accepted only for this repository and tag.
        QVERIFY(!r.assetUrl.isEmpty());
        QVERIFY(r.assetUrl.contains(QStringLiteral("Baek121088/CHARONOS/releases/download/v0.0.1/CHARONOS-Setup-x64.exe")));
        // The published release of the current version is not an update.
        QCOMPARE(UpdateChecker::compareVersions(r.version,UpdateChecker::currentVersion()),0);
        QCOMPARE(UpdateChecker::compareVersions(QStringLiteral("0.0.2"),UpdateChecker::currentVersion()),1);
        // A foreign download host is never accepted; the dialog falls back to the release page.
        QJsonObject evil; evil["name"]="CHARONOS-Setup-x64.exe";
        evil["browser_download_url"]="https://evil.example/CHARONOS-Setup-x64.exe"; evil["size"]=1;
        QJsonObject rel2; rel2["tag_name"]="v9.9.9"; rel2["assets"]=QJsonArray{ evil };
        const auto r2=UpdateChecker::parseRelease(QJsonDocument(rel2).toJson(),false,false,&error);
        QVERIFY(error.isEmpty());
        QVERIFY(r2.assetUrl.isEmpty());
    }

    void frameCacheGivesMemoryBackUnderPressure() {
        FrameCache cache; cache.setBudget(qint64(512)<<20);
        const QImage img(1024,1024,QImage::Format_RGBA8888);  // 4 MB a frame
        for (int i=0;i<64;++i) cache.insert(i,std::make_shared<const VideoFrame>(VideoFrame::fromImage(img)));
        QVERIFY(cache.usedBytes()>=qint64(250)<<20);
        const quint64 rev=cache.revision();
        cache.setPressureLimit(qint64(100)<<20);
        QVERIFY(cache.usedBytes()<=qint64(100)<<20); QVERIFY(cache.revision()!=rev);
        QCOMPARE(cache.budget(),qint64(100)<<20); QCOMPARE(cache.configuredBudget(),qint64(512)<<20);
        QVERIFY(!cache.hasRoomFor(qint64(4)<<20) || cache.usedBytes()+(qint64(4)<<20)<=qint64(100)<<20);
        QVERIFY(cache.contains(63));  // the newest frames stay
        cache.setPressureLimit(0); QCOMPARE(cache.budget(),qint64(512)<<20);
        cache.trimTo(qint64(16)<<20); QVERIFY(cache.usedBytes()<=qint64(16)<<20);
    }

    void exportWindowLayoutAndSummary() {
        ExportDialog::Ranges ranges; ranges.total=48; ranges.fps=24; ranges.clipEnd=47; ranges.suggestedName="shot010";
        ranges.size=QSize(1920,1080); ranges.hasLoop=true; ranges.loopIn=10; ranges.loopOut=33;
        ExportDialog dialog(ranges);
        dialog.show(); QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        QCOMPARE(dialog.range(),std::make_pair(int64_t(10),int64_t(33)));  // In / Out is picked when there is one
        dialog.setFormatIndex(3);
        QCOMPARE(dialog.format(),ExportJob::Format::MovProRes);
        QVERIFY(dialog.output().endsWith("shot010.mov"));
        dialog.setFormatIndex(4);
        QCOMPARE(dialog.format(),ExportJob::Format::PngSequence); QVERIFY(dialog.output().endsWith("shot010"));
        QVERIFY(!dialog.audio());  // sequences have no sound
        dialog.setFormatIndex(0); QVERIFY(dialog.output().endsWith("shot010.mp4"));
        QVERIFY(dialog.m_sizeLabel->text().contains("1920"));
        QVERIFY(!dialog.output().isEmpty());  // a real default folder is always offered
        QTest::qWait(100);
        QVERIFY(dialog.grab().save(QApplication::applicationDirPath()+"/qa-export-window.png"));
    }
    void externalVideoDrops() {
        const QString video = QApplication::applicationDirPath()+"/qa-media.mp4";
        QVERIFY(QFileInfo::exists(video));
        drop(window->m_tree->viewport(), video);
        QCOMPARE(window->m_project.sources.size(), 1);
        QCOMPARE(window->m_project.sources.front().media.kind, MediaRef::Kind::Video);
        QTRY_VERIFY_WITH_TIMEOUT(window->m_view->m_a.frame != nullptr, 10000);
        QImage image(240,320,QImage::Format_RGB32); image.fill(QColor(25,25,25));
        const QString still = temp.filePath("still.png"); QVERIFY(image.save(still));
        drop(window->m_clipList->viewport(), still);
        QCOMPARE(window->m_project.sources.size(), 2);
        // URL handling leaves internal QListWidget row moves alone.
        QMimeData internal;
        internal.setData("application/x-qabstractitemmodeldatalist", "test");
        QDragEnterEvent enter(QPoint(20,20),Qt::MoveAction,&internal,Qt::LeftButton,Qt::NoModifier);
        QVERIFY(!window->eventFilter(window->m_clipList->viewport(), &enter));
    }
    void resizeEveryAnnotationKind() {
        Viewport v; v.resize(800,600); v.setMediaSize(QSize(320,180));
        auto image=std::make_shared<QImage>(320,180,QImage::Format_RGB32); image->fill(Qt::black); v.setFrame(VideoFrame::share(*image));
        v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v));
        for (const QString& type : {"stroke","line","arrow","rect","circle","text"}) {
            Annotation a=rect(); a.type=type; a.points={{.1,.2},{.3,.45}};
            a.x1=.1; a.y1=.2; a.x2=.3; a.y2=.45; a.cx=.2; a.cy=.3; a.rx=.1; a.ry=.1;
            a.text="CHARONOS"; a.fontSize=16; a.angle=.35;
            v.setAnnotations({{a,false}}); v.setSelection({a.id});
            const auto g=v.gizmo(); const auto xf=v.annoXf();
            // Item #41 (5): a side handle moves only its own side; the opposite side stays put.
            const QPointF right=(g.box[1]+g.box[2])/2, left=(g.box[0]+g.box[3])/2;
            QSignalSpy edits(&v,&Viewport::annotationsEdited);
            drag(v,xf.map(right),xf.map(left+(right-left)*1.6));
            QCOMPARE(edits.count(),1);
            const Annotation resized=v.items().front().annotation;
            QVERIFY2(std::abs(resized.stretchX-1.6)<.02,qPrintable(type));
            QCOMPARE(resized.stretchY,1.0);
            const auto g2=v.gizmo();
            QVERIFY2(QLineF((g2.box[0]+g2.box[3])/2,left).length()<.01,qPrintable(type));   // left side did not move
            const QPointF bottom=(g2.box[2]+g2.box[3])/2, top=(g2.box[0]+g2.box[1])/2;
            drag(v,xf.map(bottom),xf.map(top+(bottom-top)*1.4));
            QVERIFY2(std::abs(v.items().front().annotation.stretchY-1.4)<.02,qPrintable(type));
            QVERIFY2(QLineF((v.gizmo().box[0]+v.gizmo().box[1])/2,top).length()<.01,qPrintable(type));   // top did not move
            // Rendered geometry and hit testing use the same stretched local axes.
            QVERIFY(AnnotationPainter::hit(v.items().front().annotation,QSizeF(320,180),g2.center,0));
        }
    }
    void pressureForAllStyles() {
        Viewport v; v.resize(800,500); v.setMediaSize(QSize(320,180));
        auto image=std::make_shared<QImage>(320,180,QImage::Format_RGB32); image->fill(Qt::black); v.setFrame(VideoFrame::share(*image));
        QPointingDevice pen("Regression pen", 11, QInputDevice::DeviceType::Stylus, QPointingDevice::PointerType::Pen,
                            QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1, 1);
        for (Tool tool : {Tool::Pencil,Tool::Pen,Tool::Highlighter}) {
            v.setTool(tool); QSignalSpy created(&v,&Viewport::annotationCreated);
            auto send=[&](QEvent::Type type,QPointF point,qreal pressure) {
                QTabletEvent event(type,&pen,point,point,pressure,0,0,0,0,0,Qt::NoModifier,
                                   type==QEvent::TabletMove ? Qt::NoButton : Qt::LeftButton,
                                   type==QEvent::TabletRelease ? Qt::NoButton : Qt::LeftButton);
                QApplication::sendEvent(&v,&event); QVERIFY(event.isAccepted());
            };
            send(QEvent::TabletPress,{100,100},.1);
            send(QEvent::TabletMove,{300,100},.9);
            send(QEvent::TabletRelease,{300,100},0);
            QCOMPARE(created.count(),1);
            const Annotation a=qvariant_cast<Annotation>(created.front().front());
            QCOMPARE(a.points.size(),2); QCOMPARE(a.pressures.size(),2);
            QVERIFY(a.pressures[0]<a.pressures[1]);
            QCOMPARE(a.penStyle,tool==Tool::Pencil ? "pencil" : tool==Tool::Pen ? "pen" : "highlighter");
            QImage rendered(320,180,QImage::Format_ARGB32_Premultiplied); rendered.fill(Qt::transparent);
            QPainter painter(&rendered); AnnotationPainter::paint(painter,a,QSizeF(320,180),1,false); painter.end();
            QVERIFY(!rendered.isNull());
        }
    }
    void penSettingsProfessional() {
        // Item #29 (3): pressure curve / floor / off, stabilizer and taper reach the captured stroke.
        Viewport v; v.resize(800,500); v.setMediaSize(QSize(320,180));
        auto image=std::make_shared<QImage>(320,180,QImage::Format_RGB32); image->fill(Qt::black); v.setFrame(VideoFrame::share(*image));
        QPointingDevice pen("Pro pen", 13, QInputDevice::DeviceType::Stylus, QPointingDevice::PointerType::Pen,
                            QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1, 1);
        v.setTool(Tool::Pen);
        auto tablet=[&](const PenSettings& settings,const QVector<QPointF>& pts,qreal pressure) {
            v.setPenSettings(settings); QSignalSpy created(&v,&Viewport::annotationCreated);
            for (int i=0;i<pts.size();++i) {
                const QEvent::Type type=i==0 ? QEvent::TabletPress : i+1==pts.size() ? QEvent::TabletRelease : QEvent::TabletMove;
                QTabletEvent event(type,&pen,pts[i],pts[i],pressure,0,0,0,0,0,Qt::NoModifier,
                                   type==QEvent::TabletMove ? Qt::NoButton : Qt::LeftButton,
                                   type==QEvent::TabletRelease ? Qt::NoButton : Qt::LeftButton);
                QApplication::sendEvent(&v,&event);
            }
            return created.count()==1 ? qvariant_cast<Annotation>(created.front().front()) : Annotation();
        };
        QVector<QPointF> straight; for (int i=0;i<=60;++i) straight.append(QPointF(150+i*8,250));
        const PenSettings defaults;
        Annotation a=tablet(defaults,straight,.25);
        QCOMPARE(a.pressures.size(),a.points.size()); QVERIFY(a.points.size()>10);
        QVERIFY(qAbs(a.pressures[a.pressures.size()/2]-.25f)<1e-6);          // defaults: unchanged
        PenSettings soft; soft.pressureCurve=PenSettings::Soft;
        QVERIFY(tablet(soft,straight,.25).pressures[5]>.4f);
        PenSettings firm; firm.pressureCurve=PenSettings::Firm;
        QVERIFY(tablet(firm,straight,.25).pressures[5]<.15f);
        PenSettings floor; floor.minPressure=50;
        QVERIFY(qAbs(tablet(floor,straight,0).pressures[5]-.5f)<1e-6);
        PenSettings off; off.usePressure=false;
        QCOMPARE(tablet(off,straight,.1).pressures[5],1.0f);
        // Taper: ends thin, middle keeps the pen pressure.
        PenSettings taper; taper.taper=PenSettings::TaperBoth; taper.taperLength=4;
        a=tablet(taper,straight,.8);
        QVERIFY(a.pressures.first()<.05f); QVERIFY(a.pressures.last()<.05f);
        QVERIFY(qAbs(a.pressures[a.pressures.size()/2]-.8f)<1e-6);
        // Stabilizer: a zig-zag hand line comes out far straighter.
        QVector<QPointF> shaky; for (int i=0;i<=120;++i) shaky.append(QPointF(150+i*4,250+((i%2) ? 6 : -6)));
        shaky.last()=QPointF(shaky.last().x(),250); shaky.append(shaky.last());  // last move = release point
        auto spread=[&](const Annotation& s) {
            // Largest deviation from the mean height over the middle of the line.
            const int lo=s.points.size()/4, hi=s.points.size()*3/4; double mean=0, m=0;
            for (int i=lo;i<hi;++i) mean+=s.points[i].y();
            mean/=std::max(1,hi-lo);
            for (int i=lo;i<hi;++i) m=std::max(m,std::abs(s.points[i].y()-mean));
            return m; };
        const Annotation rawStroke=tablet(defaults,shaky,.5);
        const double raw=spread(rawStroke);
        PenSettings stab; stab.stabilizer=60;
        const Annotation smooth=tablet(stab,shaky,.5);
        QVERIFY2(raw>0 && spread(smooth)<raw*.25,qPrintable(QString("%1 vs %2").arg(spread(smooth)).arg(raw)));
        QCOMPARE(smooth.pressures.size(),smooth.points.size());
        QCOMPARE(smooth.points.last(),rawStroke.points.last());  // still ends where the pen was lifted
        // Mouse strokes get the taper too (pressures are created).
        v.setPenSettings(taper); QSignalSpy created(&v,&Viewport::annotationCreated);
        auto mouse=[&](QEvent::Type type,QPointF p,Qt::MouseButton b,Qt::MouseButtons bs) {
            QMouseEvent e(type,p,v.mapToGlobal(p.toPoint()),b,bs,Qt::NoModifier); QApplication::sendEvent(&v,&e); };
        mouse(QEvent::MouseButtonPress,straight.first(),Qt::LeftButton,Qt::LeftButton);
        for (const QPointF& p : straight) mouse(QEvent::MouseMove,p,Qt::NoButton,Qt::LeftButton);
        mouse(QEvent::MouseButtonRelease,straight.last(),Qt::LeftButton,Qt::NoButton);
        QCOMPARE(created.count(),1);
        a=qvariant_cast<Annotation>(created.front().front());
        QCOMPARE(a.pressures.size(),a.points.size()); QVERIFY(a.pressures.first()<.05f); QCOMPARE(a.pressures[a.pressures.size()/2],1.0f);
        v.setPenSettings(defaults);

        // MainWindow: the pen menu's panel applies, stores and resets the settings.
        window->openPenSettings(QPoint(200,200));
        QVERIFY(window->m_penPanel); QTRY_VERIFY(window->m_penPanel->isVisible());
        auto* stabSpin=window->m_penPanel->findChild<QSpinBox*>("PenStabilizer"); QVERIFY(stabSpin);
        stabSpin->setValue(35);
        QCOMPARE(window->m_view->penSettings().stabilizer,35);
        QCOMPARE(QSettings().value("pen/stabilizer").toInt(),35);
        auto* taperBox=window->m_penPanel->findChild<QComboBox*>("PenTaper"); QVERIFY(taperBox);
        taperBox->setCurrentIndex(taperBox->findData(int(PenSettings::TaperEnd)));
        QCOMPARE(window->m_view->penSettings().taper,int(PenSettings::TaperEnd));
        QCOMPARE(PenSettings::load().taper,int(PenSettings::TaperEnd));
        QVERIFY(window->m_penPanel->grab().save(QApplication::applicationDirPath()+"/qa-pen-settings.png"));
        window->m_penPanel->findChild<QPushButton*>("PenReset")->click();
        QVERIFY(window->m_view->penSettings()==PenSettings());
        QVERIFY(PenSettings::load()==PenSettings());
        window->m_penPanel->hide();
    }
    void joinFollowEditUndoAndSave() {
        window->raise(); window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window.get()));
        window->setSolo(window->m_project.sources[0].id);
        Source& src=window->m_project.sources[0];
        src.annotations.clear(); src.annotations[0]={rect()};
        Track t; t.id="follow"; t.name="Follow"; t.color=Qt::green;
        t.points={{0,{.65,.6}},{4,{.75,.7}},{8,{.85,.8}}}; t.keys={0}; src.tracks={t};
        window->goToFrame(0); window->m_view->setSelection({"rect"});
        const auto xf=window->m_view->annoXf(); const QSize size=window->m_view->annoMedia();
        QTest::mouseClick(window->m_view,Qt::LeftButton,Qt::ShiftModifier,xf.map(QPointF(.65*size.width(),.6*size.height())).toPoint());
        QCOMPARE(window->m_view->selectedIds(),QStringList{"rect"});
        QCOMPARE(window->m_selectedTrackId,QString("follow"));
        QTest::keyClick(window->m_view,Qt::Key_J,Qt::ControlModifier);
        QCOMPARE(src.annotations[0][0].trackId,QString("follow"));
        window->goToFrame(4);
        QCOMPARE(window->m_view->items()[0].annotation.tx,.1);
        Annotation moved=window->m_view->items()[0].annotation; moved.tx+=.05;
        window->onAnnotationsEdited({moved});
        QCOMPARE(src.annotations.at(0)[0].tx,0.0);
        QVERIFY(std::abs(src.annotations.at(4)[0].tx-.05)<1e-9);
        window->goToFrame(8); QVERIFY(std::abs(window->m_view->items()[0].annotation.tx-.25)<1e-9);
        window->m_view->setSelection({"rect"}); QTest::keyClick(window->m_view,Qt::Key_J,Qt::ControlModifier|Qt::ShiftModifier);
        QVERIFY(src.annotations.at(8)[0].trackId.isEmpty());
        QVERIFY(std::abs(src.annotations.at(8)[0].tx-.25)<1e-9);
        QCOMPARE(src.annotations.at(0)[0].trackId,QString("follow"));
        window->undo(); QVERIFY(!src.explicitAt(8));
        window->redo(); QVERIFY(src.annotations.at(8)[0].trackId.isEmpty());
        window->undo();
        const QString file=temp.filePath("roundtrip.frvm"); QString error;
        QVERIFY2(window->m_project.save(file,&error),qPrintable(error));
        Project loaded; QVERIFY2(loaded.load(file,&error),qPrintable(error));
        QCOMPARE(loaded.sources[0].annotations[0][0].trackId,QString("follow"));
        const Annotation evaluated=loaded.sources[0].evaluated(*loaded.sources[0].renderable(8).front().annotation,8);
        QVERIFY(std::abs(evaluated.tx-.25)<1e-9);
        QImage black(320,180,QImage::Format_RGB32); black.fill(Qt::black);
        const QImage output=composeFrame(black,loaded.sources[0],8,black.size(),true,{},false,0);
        QVERIFY(output.save(QApplication::applicationDirPath()+"/qa-export-follow.png"));
        QVERIFY(output.pixelColor(118,72).red()>100); // both X and Y follow the tracked motion
        QCOMPARE(output.pixelColor(38,36),QColor(Qt::black)); // original position is empty
    }
    void onionKeysAndAsyncVideo() {
        Source& src=window->m_project.sources[0];
        src.annotations.clear(); src.tracks.clear();
        Annotation a=rect(); src.annotations[0]={a}; a.x=.4; src.annotations[4]={a}; a.x=.6; src.annotations[8]={a};
        window->m_onion=true; window->m_onionBefore=2; window->m_onionAfter=1; window->m_onionVideoBefore=1; window->m_onionVideoAfter=1;
        window->goToFrame(5);
        QCOMPARE(window->m_view->m_ghosts.size(),2);
        QCOMPARE(window->m_view->m_ghosts[0].annotation.x,.12);
        QCOMPARE(window->m_view->m_ghosts[1].annotation.x,.6);
        QTRY_VERIFY_WITH_TIMEOUT(window->m_view->m_ghostInfo.size()==2,10000);
        src.annotations[6]={}; window->goToFrame(6);
        QVERIFY(window->m_view->items().isEmpty());
        QCOMPARE(window->m_view->m_ghosts.size(),3);
        window->m_onion=false; window->refreshAnnotations();
        QVERIFY(window->m_view->m_ghosts.isEmpty()); QVERIFY(window->m_view->m_ghostInfo.isEmpty());
    }
    void compareGridAndVideoGhosts() {
        Viewport v; v.resize(1000,700); v.setMediaSize(QSize(320,180));
        // Stills reach the GL upload path as RGBA frames (video arrives as Y'CbCr planes).
        auto black=std::make_shared<QImage>(320,180,QImage::Format_RGBA8888); black->fill(Qt::black);
        auto b=std::make_shared<QImage>(240,320,QImage::Format_RGBA8888); b->fill(Qt::black);
        auto red=std::make_shared<QImage>(320,180,QImage::Format_RGBA8888); red->fill(Qt::red);
        auto blue=std::make_shared<QImage>(240,320,QImage::Format_RGBA8888); blue->fill(Qt::blue);
        v.setFrame(VideoFrame::share(*black)); v.setCompareFrame(VideoFrame::share(*b),b->size()); v.setCompareLabels("A","B");
        v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v));
        auto sample=[&](const QImage& image,QPointF point) {
            const qreal dpr=image.devicePixelRatio(); return image.pixelColor(qRound(point.x()*dpr),qRound(point.y()*dpr));
        };
        for (CompareMode mode : {CompareMode::Wipe,CompareMode::SideBySide,CompareMode::TopBottom,CompareMode::Blend}) {
            v.setCompareMode(mode); v.setOnion({},{}); v.setShowGrid(false);
            QTest::qWait(25); const QImage plain=v.grabFramebuffer();
            v.setShowGrid(true); QTest::qWait(25); const QImage grid=v.grabFramebuffer();
            if (mode==CompareMode::SideBySide) QVERIFY(grid.save(QApplication::applicationDirPath()+"/qa-compare-grid.png"));
            // B's grid at 2/3 width, 1/4 height, away from labels and selection border.
            QPointF pt=v.annoToWidget(1).map(QPointF(240.*2/3,320.*.25));
            QVERIFY2(sample(grid,pt).red()>sample(plain,pt).red()+10,"Grid absent on B");
            v.setShowGrid(false); v.setOnion({},{{VideoFrame::share(*red),.28,0},{VideoFrame::share(*blue),.28,1}});
            QTest::qWait(25); const QImage ghosts=v.grabFramebuffer();
            const QPointF bp=v.annoToWidget(1).map(QPointF(240*.8,320*.7));
            QVERIFY(ghosts.save(QApplication::applicationDirPath()+QString("/qa-ghost-%1.png").arg(int(mode))));
            QVERIFY2(sample(ghosts,bp).blue()>40,"B onion frame hidden behind B base video");
            if (mode==CompareMode::SideBySide) QVERIFY(ghosts.save(QApplication::applicationDirPath()+"/qa-compare-onion.png"));
        }
    }
    void editingAndTrackingOnB() {
        QVERIFY(window->m_project.sources.size() >= 2);
        Source& a=window->m_project.sources[0]; Source& b=window->m_project.sources[1];
        b.annotations[0]={rect("b-rect")};
        Track t; t.id="b-follow"; t.color=Qt::green; t.points={{0,{.7,.7}}}; t.keys={0}; b.tracks={t};
        window->setCompareSource(b.id); window->setCompareMode(CompareMode::SideBySide); window->goToFrame(0);
        QTRY_VERIFY_WITH_TIMEOUT(window->m_view->m_b.frame!=nullptr,5000);
        window->m_view->setActiveSide(1); window->m_view->setSelection({"b-rect"});
        window->m_selectedTrackId=t.id;
        window->joinSelectionToTrack(); QCOMPARE(b.annotations[0][0].trackId,t.id);
        for (const auto& [frame,list] : a.annotations) for (const Annotation& note : list) QVERIFY(note.trackId!=t.id);
        Annotation changed=window->m_view->items()[0].annotation; changed.stretchX=1.8; changed.stretchY=.7;
        window->onAnnotationsEdited({changed});
        QCOMPARE(b.annotations[0][0].stretchX,1.8); QCOMPARE(b.annotations[0][0].stretchY,.7);
        window->m_onion=true; window->m_onionVideoBefore=1; window->m_onionVideoAfter=1; window->refreshAnnotations();
        window->m_view->setShowGrid(true);
        QTest::qWait(100);
        QCOMPARE(window->m_view->compareMode(),CompareMode::SideBySide);
        QCOMPARE(window->m_view->activeSide(),1);
        const QImage viewportImage=window->m_view->grabFramebuffer();
        QVERIFY(viewportImage.save(QApplication::applicationDirPath()+"/qa-application-viewport.png"));
        QVERIFY(window->grab().save(QApplication::applicationDirPath()+"/qa-application.png"));
        window->setCompareMode(CompareMode::Off);
    }
    void transformRoundtrip() {
        Annotation a=rect(); a.stretchX=2.3; a.stretchY=.6; a.angle=.4; a.penStyle="highlighter";
        a.trackId="follow"; a.trackAnchor={.2,.3};
        const Annotation loaded=Annotation::fromJson(a.toJson());
        QCOMPARE(loaded.stretchX,a.stretchX); QCOMPARE(loaded.stretchY,a.stretchY);
        QCOMPARE(loaded.penStyle,a.penStyle); QCOMPARE(loaded.trackAnchor,a.trackAnchor);
        Annotation legacy=Annotation::fromJson(QJsonObject{{"type","rect"},{"transform",QJsonObject{{"scale",2}}}});
        QCOMPARE(legacy.stretchX,1.0); QCOMPARE(legacy.stretchY,1.0); QCOMPARE(legacy.scale,2.0);
    }
    void inheritedTransformsHoldUntilNextKey() {
        MainWindow w; w.createCanvas("Hold",{320,180},80,24);
        Source& s=w.m_project.sources.front();
        AnnotationList original;
        for (const QString& type : {"stroke","line","arrow","rect","circle","text","image"}) {
            Annotation a=rect(type); a.type=type; a.points={{.1,.2},{.3,.4}};
            a.x1=.1; a.y1=.2; a.x2=.3; a.y2=.4; a.cx=.4; a.cy=.4; a.rx=.1; a.ry=.15;
            a.text="Hold"; original.append(a);
        }
        s.annotations[10]=original;
        Annotation future=rect("future"); s.annotations[40]={future};
        w.goToFrame(26);
        QVector<Annotation> changed;
        for (Annotation a : original) {
            AnnotationTransform::translate(a,{32,18},{320,180});
            AnnotationTransform::rotateAbout(a,.4,{160,90},{320,180});
            AnnotationTransform::scaleAbout(a,1.3,{160,90},{320,180});
            AnnotationTransform::stretchAbout(a,1.7,.7,{160,90},{320,180});
            changed.append(a);
        }
        w.onAnnotationsEdited(changed);
        QVERIFY(s.renderable(9).isEmpty());
        const auto baseJson=annotationsToJson(original), changedJson=annotationsToJson(changed);
        for (int f=10;f<26;++f) {
            QCOMPARE(s.keyAt(f),10);
            QCOMPARE(annotationsToJson(*s.explicitAt(s.keyAt(f))),baseJson);
        }
        QCOMPARE(annotationsToJson(s.annotations.at(26)),changedJson);
        QCOMPARE(s.keyAt(39),26); QCOMPARE(s.keyAt(40),40);
        QCOMPARE(s.annotations.at(40).front().id,QString("future"));
        w.undo(); QVERIFY(!s.explicitAt(26)); QCOMPARE(s.keyAt(26),10);
        w.redo(); QCOMPARE(annotationsToJson(s.annotations.at(26)),changedJson);
        // Editing an intervening earlier frame cannot overwrite the later state.
        w.goToFrame(17); w.m_view->setSelection({"circle","text"});
        QVERIFY(w.applyToSelection([](Annotation& a) { a.color=Qt::green; a.opacity=.6; }));
        w.goToFrame(18); // commits the grouped property session before navigation
        QVERIFY(!w.m_pending); QCOMPARE(s.annotations.at(17)[4].color,QColor(Qt::green));
        QCOMPARE(annotationsToJson(s.annotations.at(10)),baseJson);
        QCOMPARE(annotationsToJson(s.annotations.at(26)),changedJson);
        const QString path=temp.filePath("held-states.frvm"); QString error;
        QVERIFY2(w.m_project.save(path,&error),qPrintable(error));
        Project loaded; QVERIFY2(loaded.load(path,&error),qPrintable(error));
        QCOMPARE(annotationsToJson(loaded.sources.front().annotations.at(10)),baseJson);
        QCOMPARE(annotationsToJson(loaded.sources.front().annotations.at(26)),changedJson);
        w.m_dirty=false;
    }
    void unfinishedDragCommitsBeforeNavigation() {
        MainWindow w; w.resize(1200,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Drag",{320,180},50,24); QTRY_VERIFY(w.m_view->m_a.frame);
        w.onAnnotationCreated(rect()); w.goToFrame(10); auto* v=w.m_view;
        v->setSelection({"rect"});
        const QPointF start=v->annoXf().map(AnnotationPainter::boundingBox(rect(),{320,180}).center());
        const QPointF end=start+QPointF(30,20);
        QMouseEvent press(QEvent::MouseButtonPress,start,v->mapToGlobal(start.toPoint()),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(v,&press);
        QMouseEvent move(QEvent::MouseMove,end,v->mapToGlobal(end.toPoint()),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(v,&move);
        QVERIFY(v->m_dragChanged);
        w.goToFrame(26);
        const Source& s=w.m_project.sources.front();
        QCOMPARE(s.annotations.at(0).front().tx,0.0);
        QVERIFY(s.annotations.at(10).front().tx>0); QVERIFY(!s.explicitAt(26));
        QCOMPARE(v->m_drag,Viewport::Drag::None);
        // A same-value edit on an inherited frame must not insert a redundant key.
        w.onAnnotationsEdited({v->items().front().annotation}); QVERIFY(!s.explicitAt(26));
        w.undo(); QVERIFY(!s.explicitAt(10)); w.redo(); QVERIFY(s.explicitAt(10));
        w.m_dirty=false;
    }
    void inheritedEraseDeleteAndCompareIsolation() {
        MainWindow w; w.createCanvas("A",{320,180},80,24);
        const QString aid=w.m_project.sources.front().id;
        w.createCanvas("B",{320,180},80,24);
        Source& a=*w.m_project.find(aid); Source& b=w.m_project.sources.back();
        a.annotations[9]={rect("a")}; b.annotations[9]={rect("b"),rect("keep")};
        w.setSolo(a.id); w.setCompareSource(b.id); w.setCompareMode(CompareMode::SideBySide);
        w.goToFrame(25); w.m_view->setActiveSide(1);
        const int bf=w.editTarget().frame;
        QCOMPARE(bf,25);
        Annotation moved=b.evaluated(*b.renderable(bf).front().annotation,bf); moved.tx=.2;
        w.onAnnotationsEdited({moved});
        QCOMPARE(b.annotations.at(9).front().tx,0.0); QCOMPARE(b.annotations.at(bf).front().tx,.2);
        QVERIFY(!a.explicitAt(25));
        w.goToFrame(30); w.removeAnnotations({"b"});
        QCOMPARE(b.annotations.at(30).size(),1); QCOMPARE(b.annotations.at(25).size(),2);
        w.goToFrame(35);
        w.onEraseAt({50,50},100); w.commitEdit();
        QVERIFY(b.explicitAt(35)); QVERIFY(b.annotations.at(35).isEmpty());
        QCOMPARE(b.annotations.at(30).size(),1); QCOMPARE(b.annotations.at(9).size(),2);
        w.undo(); QVERIFY(!b.explicitAt(35)); QCOMPARE(b.renderable(35).size(),1);
        w.redo(); QVERIFY(b.renderable(36).isEmpty());
        w.m_dirty=false;
    }
    void channelMenusAndRenderedPixels() {
        MainWindow menus;
        for (int i=0;i<4;++i) {
            auto* action=menus.findChild<QAction*>(QString("ColorChannel%1").arg(i)); QVERIFY(action);
            action->trigger(); QCOMPARE(menus.m_view->colorChannel(),ColorChannel(i)); QVERIFY(action->isChecked());
        }
        Viewport v; v.resize(900,650); v.setMediaSize({320,180});
        auto a=std::make_shared<QImage>(320,180,QImage::Format_RGBA8888); a->fill(QColor(64,128,192));
        auto b=std::make_shared<QImage>(320,180,QImage::Format_RGBA8888); b->fill(QColor(180,90,30));
        v.setFrame(VideoFrame::share(*a)); v.setCompareFrame(VideoFrame::share(*b),b->size()); v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v));
        for (CompareMode compare : {CompareMode::Off,CompareMode::Wipe,CompareMode::SideBySide,CompareMode::TopBottom,CompareMode::Blend}) {
            v.setCompareMode(compare);
            for (int side : {0,1}) {
                if (side && compare==CompareMode::Off) continue;
                const QPointF pt=v.annoToWidget(side).map(QPointF(side ? 256 : 64, side ? 144 : 36));
                auto sample=[&] { QImage img=v.grabFramebuffer(); return img.pixelColor((pt*img.devicePixelRatio()).toPoint()); };
                v.setColorChannel(ColorChannel::RGB); const QColor full=sample();
                for (ColorChannel ch : {ColorChannel::Red,ColorChannel::Green,ColorChannel::Blue}) {
                    v.setColorChannel(ch); const QColor filtered=sample();
                    QVERIFY(std::abs(filtered.red()-(ch==ColorChannel::Red ? full.red() : 0))<=2);
                    QVERIFY(std::abs(filtered.green()-(ch==ColorChannel::Green ? full.green() : 0))<=2);
                    QVERIFY(std::abs(filtered.blue()-(ch==ColorChannel::Blue ? full.blue() : 0))<=2);
                }
            }
        }
        v.setCompareMode(CompareMode::Off); v.setColorChannel(ColorChannel::Green);
        v.setOnion({},{{VideoFrame::share(*b),.28,0}});
        const QImage ghost=v.grabFramebuffer();
        const QPoint pt=(v.annoToWidget(0).map(QPointF(160,90))*ghost.devicePixelRatio()).toPoint();
        const QColor pixel=ghost.pixelColor(pt); QCOMPARE(pixel.red(),0); QCOMPARE(pixel.blue(),0); QVERIFY(pixel.green()>90);
        QVERIFY(ghost.save(QApplication::applicationDirPath()+"/qa-channel-green.png"));
    }
    void trackingManagerVisibilityCreationUndoAndSave() {
        MainWindow w; w.resize(1400,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Tracking A",{640,360},60,24); QTRY_VERIFY(w.m_view->m_a.frame);
        const QString aid=w.m_project.sources.front().id;
        w.goToFrame(12); w.placeTrack({.4,.5});
        Source& a=*w.m_project.find(aid);
        const QString id=a.tracks.front().id;
        QCOMPARE(a.tracks.front().createdFrame,12);
        // Backward tracking must not move the creation boundary.
        for (int f=4;f<=18;++f) a.tracks.front().points[f]={.3+f*.01,.5};
        auto render=[&](const Track& t,int frame) {
            QImage image(640,360,QImage::Format_ARGB32_Premultiplied); image.fill(Qt::transparent);
            QPainter painter(&image); TrackPainter::Style style;
            TrackPainter::paint(painter,{t},frame,{640,360},style); painter.end(); return image;
        };
        QImage empty(640,360,QImage::Format_ARGB32_Premultiplied); empty.fill(Qt::transparent);
        QCOMPARE(render(a.tracks.front(),11),empty);
        QVERIFY(render(a.tracks.front(),12)!=empty);
        w.goToFrame(8);
        auto marker=[&] { return w.m_view->annoXf().map(QPointF(.38*640,.5*360)); };
        QVERIFY(w.m_view->hitTrack(marker()).isEmpty());
        auto* action=w.findChild<QAction*>("ToggleTrackingManager"); QVERIFY(action); action->trigger();
        QTRY_VERIFY(w.m_trackingManager->isVisible());
        QCOMPARE(w.m_trackTree->topLevelItemCount(),1);
        auto* item=w.m_trackTree->topLevelItem(0);
        QCOMPARE(item->text(3),QString("12"));
        item->setCheckState(2,Qt::Unchecked);
        QVERIFY(!a.tracks.front().hideBeforeCreation);
        QVERIFY(render(a.tracks.front(),8)!=empty);
        QCOMPARE(w.m_view->hitTrack(marker()),id);
        w.undo(); QVERIFY(a.tracks.front().hideBeforeCreation); QVERIFY(w.m_view->hitTrack(marker()).isEmpty());
        w.redo(); QVERIFY(!a.tracks.front().hideBeforeCreation);
        item=w.m_trackTree->topLevelItem(0); item->setCheckState(1,Qt::Unchecked);
        QVERIFY(!a.tracks.front().visible); QCOMPARE(render(a.tracks.front(),12),empty);
        QImage footage(640,360,QImage::Format_RGB32); footage.fill(Qt::black);
        StillFrameOptions options; options.tracks=true; options.notes=false; options.includeOutside=true; options.padding=0;
        QCOMPARE(stillFrameBounds(footage.size(),a,12,options),QRectF(0,0,640,360));
        QCOMPARE(composeFrame(footage,a,12,footage.size(),false,{},true),footage);
        QVERIFY(w.m_view->hitTrack(marker()).isEmpty());
        w.undo(); QVERIFY(a.tracks.front().visible);
        auto* show=w.findChild<QCheckBox*>("TrackingShowOverlays"); QVERIFY(show);
        show->setChecked(false); QVERIFY(!w.m_view->m_showTracks); QVERIFY(!w.m_showTracksAction->isChecked());
        w.setTool(Tool::Track); QVERIFY(w.m_view->hitTrack(marker()).isEmpty());
        w.m_showTracksAction->setChecked(true); QVERIFY(show->isChecked()); QCOMPARE(w.m_view->hitTrack(marker()),id);
        const QImage shownOverlay=w.m_view->grabFramebuffer();
        w.m_showTracksAction->setChecked(false);
        const QImage hiddenOverlay=w.m_view->grabFramebuffer();
        QVERIFY(shownOverlay!=hiddenOverlay);
        w.m_showTracksAction->setChecked(true);
        const QString path=temp.filePath("track-manager.frvm"); QString error;
        QVERIFY2(w.m_project.save(path,&error),qPrintable(error));
        Project loaded; QVERIFY2(loaded.load(path,&error),qPrintable(error));
        const Track saved=loaded.sources.front().tracks.front();
        QCOMPARE(saved.createdFrame,12); QVERIFY(saved.visible); QVERIFY(!saved.hideBeforeCreation);
        Track legacy=Track::fromJson(QJsonObject{{"keys",QJsonArray{12}}, {"points",QJsonObject{{"4",QJsonArray{.3,.5}}}}});
        QCOMPARE(legacy.createdFrame,12); QVERIFY(!legacy.visibleAt(11)); QVERIFY(legacy.visibleAt(12));
        legacy.keys.insert(2); QCOMPARE(legacy.creationFrame(),12);
        QTest::qWait(30);
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-tracking-manager.png"));
        // The manager follows the editable compare side, including B at a different frame rate.
        w.createCanvas("Tracking B",{640,360},60,30);
        const QString bid=w.m_project.sources.back().id;
        w.setSolo(aid); w.setCompareSource(bid); w.setCompareMode(CompareMode::SideBySide);
        w.goToFrame(8); w.m_view->setActiveSide(1);
        const int bf=w.editTarget().frame; w.placeTrack({.5,.5});
        QCOMPARE(w.m_trackTree->property("sourceId").toString(),bid);
        QCOMPARE(w.m_project.find(bid)->tracks.front().createdFrame,bf);
        w.m_trackTree->topLevelItem(0)->setCheckState(1,Qt::Unchecked);
        QVERIFY(!w.m_project.find(bid)->tracks.front().visible); QVERIFY(w.m_project.find(aid)->tracks.front().visible);
        w.m_view->setActiveSide(0); QCOMPARE(w.m_trackTree->property("sourceId").toString(),aid);
        action->trigger(); QVERIFY(!w.m_trackingManager->isVisible());
        w.m_dirty=false;
    }
    void textOptionsFocusStyleHoldCancelAndSave() {
        MainWindow w; w.resize(1200,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.raise(); w.activateWindow(); QVERIFY(QTest::qWaitForWindowActive(&w));
        w.createCanvas("Text",{640,360},60,24); QTRY_VERIFY(w.m_view->m_a.frame);
        w.goToFrame(9); Annotation a=rect("styled-text"); a.type="text"; a.text="Frame 10"; a.x=.2; a.y=.5;
        w.onAnnotationCreated(a); w.goToFrame(25); auto* v=w.m_view;
        v->editText(a.id); QVERIFY(v->isEditingText()); QVERIFY(v->m_textOptions->isVisible());
        QVERIFY(v->m_textOptions->geometry().bottom()<v->m_textEdit->y());
        auto* size=v->findChild<QDoubleSpinBox*>("TextFontSize"); QVERIFY(size);
        QTest::mouseClick(size,Qt::LeftButton); QTest::qWait(20); QVERIFY(v->isEditingText());
        size->setValue(48);
        QTest::mouseClick(v->findChild<QPushButton*>("TextBold"),Qt::LeftButton);
        QTest::mouseClick(v->findChild<QPushButton*>("TextItalic"),Qt::LeftButton);
        v->findChild<QFontComboBox*>("TextFontFamily")->setCurrentFont(QFont("Arial"));
        auto* opacity=v->findChild<QSpinBox*>("TextOpacity");
        // Item #29: compact two-row inspector (spin boxes, no sliders) with a corner radius control.
        QVERIFY(!v->findChild<QSlider*>("TextOpacitySlider"));
        QVERIFY2(v->m_textOptions->height()<=84,qPrintable(QString::number(v->m_textOptions->height())));
        opacity->setValue(0); QCOMPARE(v->m_textAnn.opacity,0.0);
        opacity->setValue(75); QCOMPARE(v->m_textAnn.opacity,.75);
        auto* radius=v->findChild<QSpinBox*>("TextBgRadius"); QVERIFY(radius); QCOMPARE(radius->value(),-1); QVERIFY(!radius->isEnabled());
        v->findChild<QCheckBox*>("TextBackground")->setChecked(true);
        QVERIFY(radius->isEnabled()); radius->setValue(12); QCOMPARE(v->m_textAnn.bgRadius,12.0);
        QTest::qWait(20); QVERIFY(v->isEditingText());
        QCOMPARE(v->m_textEdit->font().family(),QString("Arial")); QVERIFY(v->m_textEdit->font().bold()); QVERIFY(v->m_textEdit->font().italic());
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-text-options.png"));
        auto* family=v->findChild<QFontComboBox*>("TextFontFamily");
        QVERIFY(v->isEditingText());
        QTest::mouseClick(family,Qt::LeftButton,Qt::NoModifier,QPoint(family->width()-15,family->height()/2));
        QTRY_VERIFY_WITH_TIMEOUT(family->view()->isVisible(),2000);
        QVERIFY(v->isEditingText());
        QVERIFY(family->view()->window()->grab().save(QApplication::applicationDirPath()+"/qa-font-popup.png"));
        family->hidePopup();
        QTest::mouseClick(v->findChild<QPushButton*>("TextDone"),Qt::LeftButton);
        Source& s=w.m_project.sources.front(); QVERIFY(!v->isEditingText()); QVERIFY(!v->m_textOptions->isVisible());
        QCOMPARE(s.annotations.at(9).front().fontSize,28.0); QVERIFY(!s.annotations.at(9).front().bold);
        const Annotation styled=s.annotations.at(25).front(); QCOMPARE(styled.text,a.text); QCOMPARE(styled.fontSize,48.0);
        QCOMPARE(styled.fontFamily,QString("Arial")); QVERIFY(styled.bold); QVERIFY(styled.italic); QVERIFY(styled.useBg); QCOMPARE(styled.opacity,.75); QCOMPARE(styled.bgRadius,12.0);
        w.goToFrame(30); v->editText(a.id); size->setValue(90);
        QTest::mouseClick(v->findChild<QPushButton*>("TextCancel"),Qt::LeftButton);
        QVERIFY(!s.explicitAt(30));
        // Navigation while a control has focus commits at the original frame.
        v->editText(a.id); size->setValue(54); size->setFocus(); w.goToFrame(35);
        QCOMPARE(s.annotations.at(30).front().fontSize,54.0); QVERIFY(!s.explicitAt(35));
        w.undo(); QVERIFY(!s.explicitAt(30)); w.redo(); QCOMPARE(s.annotations.at(30).front().fontSize,54.0);
        const QString path=temp.filePath("text-options.frvm"); w.m_projectPath=path;
        v->editText(a.id); v->m_textEdit->setPlainText("Saved while editing"); QVERIFY(w.saveProject(false));
        Project loaded; QString error; QVERIFY2(loaded.load(path,&error),qPrintable(error));
        const Annotation saved=*loaded.sources.front().renderable(35).front().annotation;
        QCOMPARE(saved.text,QString("Saved while editing")); QCOMPARE(saved.fontFamily,QString("Arial")); QVERIFY(saved.bold); QVERIFY(saved.italic);
        w.m_dirty=false;
    }
    void folderImportAndPersistence() {
        MainWindow w;
        const QString directory = temp.filePath("sources-bin");
        QVERIFY(QDir().mkpath(directory + "/nested"));
        QVERIFY(QFile::copy(QApplication::applicationDirPath()+"/qa-media.mp4", directory+"/clip.mp4"));
        QImage image(64,48,QImage::Format_RGB32); image.fill(Qt::green);
        QVERIFY(image.save(directory+"/anim_001.png")); QVERIFY(image.save(directory+"/anim_002.png"));
        QVERIFY(image.save(directory+"/unrelated.png"));
        QVERIFY(image.save(directory+"/nested/still.png"));
        QFile ignored(directory+"/readme.txt"); QVERIFY(ignored.open(QIODevice::WriteOnly)); ignored.write("ignore"); ignored.close();
        drop(w.m_clipList->viewport(), directory);
        QCOMPARE(w.m_project.sources.size(),4);
        QCOMPARE(w.m_project.folders.size(),2);
        QVERIFY(w.m_project.folders.contains("sources-bin"));
        int sequences=0;
        for (const auto& source : w.m_project.sources) {
            QVERIFY(!source.folder.isEmpty());
            if (source.media.frames.size()==2) ++sequences;
        }
        QCOMPARE(sequences,1);
        const QString path=temp.filePath("folders.frvm"); QString error;
        QVERIFY2(w.m_project.save(path,&error),qPrintable(error));
        Project loaded; QVERIFY2(loaded.load(path,&error),qPrintable(error));
        QCOMPARE(loaded.folders,w.m_project.folders);
        for (int i=0;i<loaded.sources.size();++i) QCOMPARE(loaded.sources[i].folder,w.m_project.sources[i].folder);
        QVERIFY(w.findChild<QToolButton*>("SourcesFolderButton"));
        w.m_dirty=false;
    }
    void unifiedPenAndStraightStrokes() {
        QVERIFY(window->m_penButton);
        QVERIFY(!window->m_toolButtons.contains(Tool::Pen));
        QVERIFY(!window->m_toolButtons.contains(Tool::Highlighter));
        for (Tool tool : {Tool::Pencil,Tool::Pen,Tool::Highlighter}) {
            window->setTool(tool); QVERIFY(window->m_penButton->isChecked());
            QCOMPARE(window->m_penStyle,tool);
        }
        Viewport v; v.resize(800,500); v.setMediaSize({320,180});
        auto image=std::make_shared<QImage>(320,180,QImage::Format_RGB32); image->fill(Qt::black); v.setFrame(VideoFrame::share(*image));
        v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v));
        for (Tool tool : {Tool::Pencil,Tool::Pen,Tool::Highlighter}) {
            v.setTool(tool); QSignalSpy created(&v,&Viewport::annotationCreated);
            drag(v,{100,120},{350,230},Qt::ShiftModifier);
            QCOMPARE(created.count(),1);
            const Annotation a=qvariant_cast<Annotation>(created.front().front());
            QCOMPARE(a.points.size(),2);
            QVERIFY(QLineF(a.points[0],a.points[1]).length()>.1);
        }
        QPointingDevice pen("Straight pen", 12, QInputDevice::DeviceType::Stylus, QPointingDevice::PointerType::Pen,
                            QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1, 1);
        v.setTool(Tool::Pen); QSignalSpy created(&v,&Viewport::annotationCreated);
        auto send=[&](QEvent::Type type,QPointF point,qreal pressure) {
            QTabletEvent event(type,&pen,point,point,pressure,0,0,0,0,0,Qt::ShiftModifier,
                               type==QEvent::TabletMove ? Qt::NoButton : Qt::LeftButton,
                               type==QEvent::TabletRelease ? Qt::NoButton : Qt::LeftButton);
            QApplication::sendEvent(&v,&event); QVERIFY(event.isAccepted());
        };
        send(QEvent::TabletPress,{100,100},.2); send(QEvent::TabletMove,{200,250},.5);
        send(QEvent::TabletMove,{300,140},.9); send(QEvent::TabletRelease,{300,140},0);
        QCOMPARE(created.count(),1);
        const Annotation a=qvariant_cast<Annotation>(created.front().front());
        QCOMPARE(a.points.size(),2); QCOMPARE(a.pressures.size(),2);
        QVERIFY(a.pressures.front()<a.pressures.back());
        window->setTool(Tool::Select);
    }
    void annotationsOutsideVideo() {
        Viewport v; v.resize(900,650); v.setMediaSize({320,180});
        auto image=std::make_shared<QImage>(320,180,QImage::Format_RGB32); image->fill(Qt::black); v.setFrame(VideoFrame::share(*image));
        v.setCompareFrame(VideoFrame::share(*image),{320,180}); v.setCompareMode(CompareMode::SideBySide);
        Annotation a=rect("outside"); a.x=.2; a.y=-.4; a.w=.2; a.h=.15; a.size=6;
        v.setAnnotations({{a,false}}); v.setCompareAnnotations({{a,false}});
        v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v)); QTest::qWait(100);
        const QImage rendered=v.grabFramebuffer();
        for (int side : {0,1}) {
            const QPointF point=v.annoToWidget(side).map(QPointF(96,-72));
            const QPoint px=(point*v.devicePixelRatioF()).toPoint();
            QVERIFY(rendered.rect().contains(px));
            const QColor color=rendered.pixelColor(px);
            QVERIFY2(color.red()>180 && color.green()<100,qPrintable(QString("side %1 at %2,%3: %4").arg(side).arg(px.x()).arg(px.y()).arg(color.name())));
            QCOMPARE(v.sideAt(point),side);
            v.setActiveSide(side);
            QCOMPARE(v.hitItem({96,-72}),QString("outside"));
        }
        Source source; source.annotations[0]={a};
        const QImage padded=composeFrame(*image,source,0,{640,360},true,QString(),false,0,.5);
        QVERIFY(padded.pixelColor(256,18).red()>180);
        QVERIFY(rendered.save(QApplication::applicationDirPath()+"/qa-outside-compare.png"));
        QVERIFY(padded.save(QApplication::applicationDirPath()+"/qa-outside-export.png"));
    }
    void hotkeyConflictSaveAndReload() {
        QVERIFY(HotkeyManager::conflict({QKeySequence("F6"),QKeySequence("F6")})=="F6");
        QVERIFY(!HotkeyManager::conflict({QKeySequence("Ctrl+K"),QKeySequence("Ctrl+K, Ctrl+C")}).isEmpty());
        QVERIFY(HotkeyManager::conflict({QKeySequence(),QKeySequence("F6"),QKeySequence("F7")}).isEmpty());
        HotkeyManager manager(window->m_hotkeys,window.get());
        auto* editor=manager.findChild<QKeySequenceEdit*>("P"); QVERIFY(editor);
        editor->setKeySequence(QKeySequence("F6"));
        auto* buttons=manager.findChild<QDialogButtonBox*>(); QVERIFY(buttons);
        buttons->button(QDialogButtonBox::Save)->click();
        QCOMPARE(manager.result(),int(QDialog::Accepted));
        QCOMPARE(window->m_hotkeys["P"]->shortcut(),QKeySequence("F6"));
        QSettings().setValue("hotkeys/Shift+Tab", "F7");
        MainWindow reloaded; QCOMPARE(reloaded.m_hotkeys["P"]->shortcut(),QKeySequence("F6"));
        QCOMPARE(reloaded.m_hotkeys["Shift+Tab"]->shortcut(),QKeySequence("F7"));
        reloaded.resize(1000,700); reloaded.show(); QVERIFY(QTest::qWaitForWindowExposed(&reloaded));
        reloaded.activateWindow(); QVERIFY(QTest::qWaitForWindowActive(&reloaded));
        QTest::keyClick(reloaded.m_view,Qt::Key_F6); QCOMPARE(reloaded.m_view->tool(),Tool::Pencil);
        window->m_hotkeys["P"]->setShortcut(QKeySequence("P")); QSettings().remove("hotkeys/P");
        QSettings().remove("hotkeys/Shift+Tab");
        reloaded.m_dirty=false;
    }
    void exportPresetSaveReloadDelete() {
        ExportDialog::Ranges ranges; ranges.total=24; ranges.fps=24; ranges.clipEnd=23; ranges.suggestedName="test";
        ExportDialog dialog(ranges);
        dialog.applyPreset({{"format",4},{"fps",30},{"scale",2},{"margin",3},{"notes",true},{"tracks",false},{"audio",false}});
        QCOMPARE(dialog.format(),ExportJob::Format::PngSequence); QCOMPARE(dialog.margin(),.5); QCOMPARE(dialog.fps(),30.0);
        auto* save=dialog.findChild<QPushButton*>("SaveExportPreset"); QVERIFY(save);
        QTimer::singleShot(20,[] {
            for (QWidget* widget : QApplication::topLevelWidgets()) if (auto* input=qobject_cast<QInputDialog*>(widget)) { input->setTextValue("Regression preset"); input->accept(); }
        });
        save->click();
        ExportDialog reloaded(ranges);
        const auto found=reloaded.m_presets->findItems("Regression preset", Qt::MatchExactly); QCOMPARE(found.size(),1);
        reloaded.m_presets->setCurrentItem(found.first());
        QCOMPARE(reloaded.presetValues(),dialog.presetValues());
        reloaded.show(); QTest::qWait(50);
        QVERIFY(reloaded.grab().save(QApplication::applicationDirPath()+"/qa-export-presets.png"));
        for (auto* button : reloaded.findChildren<QPushButton*>()) if (button->text()=="Delete") button->click();
        QVERIFY(reloaded.m_presets->findItems("Regression preset", Qt::MatchExactly).isEmpty());
    }
    void canvasAnimationUndoSavePlaybackAndExport() {
        MainWindow w; w.resize(1000,750); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Animation",{320,180},12,24);
        QCOMPARE(w.m_seq.total,int64_t(12));
        QCOMPARE(w.m_project.sources.front().media.kind,MediaRef::Kind::Canvas);
        QTRY_VERIFY(w.m_view->m_a.frame);
        const QString id=w.m_project.sources.front().id;
        w.onAnnotationCreated(rect("frame0"));
        w.goToFrame(3); w.onAnnotationCreated(rect("frame3"));
        auto* source=w.m_project.find(id); QVERIFY(source);
        QCOMPARE(source->annotations.at(3).size(),1); QCOMPARE(source->annotations.at(3).front().id,QString("frame3"));
        w.undo(); QVERIFY(!source->explicitAt(3)); w.redo(); QVERIFY(source->explicitAt(3));
        const QString path=temp.filePath("canvas.frvm"); QString error;
        QVERIFY2(w.m_project.save(path,&error),qPrintable(error)); w.m_dirty=false;
        QVERIFY2(w.loadProject(path),qPrintable(error));
        QCOMPARE(w.m_seq.total,int64_t(12));
        QVERIFY(w.m_project.sources.front().media.exists());
        w.goToFrame(0); w.togglePlay(); QTRY_VERIFY_WITH_TIMEOUT(w.m_current>0,3000); w.stopPlayback();
        w.setTool(Tool::Pen); w.goToFrame(4);
        QTRY_VERIFY(w.m_media.server(id)->frame(4));
        const auto xf=w.m_view->annoXf();
        drag(*w.m_view,xf.map(QPointF(20,30)),xf.map(QPointF(150,90)),Qt::ShiftModifier);
        QVERIFY(w.m_project.find(id)->explicitAt(4));
        ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=0; job.last=5; job.fps=24;
        job.format=ExportJob::Format::PngSequence; job.output=temp.filePath("canvas/frame");
        std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false};
        QVERIFY2(runExport(job,done,cancel,&error),qPrintable(error)); QCOMPARE(done.load(),int64_t(6));
        QImage rendered(temp.filePath("canvas/frame_0003.png")); QVERIFY(!rendered.isNull());
        QCOMPARE(rendered.size(),QSize(320,180)); QVERIFY(rendered.pixelColor(39,45).red()>100);
        QVERIFY(rendered.save(QApplication::applicationDirPath()+"/qa-canvas-export.png"));
        job.format=ExportJob::Format::Mp4H264; job.output=temp.filePath("canvas.mp4"); done=0;
        QVERIFY2(runExport(job,done,cancel,&error),qPrintable(error));
        VideoDecoder decoder; QVERIFY2(decoder.open(job.output,&error),qPrintable(error));
        QCOMPARE(decoder.info().frameCount,int64_t(6)); QVERIFY(decoder.decode(3,rendered,&error));
        w.goToFrame(4); QTest::qWait(150);
        QVERIFY(!w.m_view->items().isEmpty());
        const QImage viewport=w.m_view->grabFramebuffer();
        QVERIFY(viewport.save(QApplication::applicationDirPath()+"/qa-canvas-viewport.png"));
        const QPoint point=(w.m_view->annoXf().map(QPointF(80,58))*w.m_view->devicePixelRatioF()).toPoint();
        QVERIFY(viewport.pixelColor(point).red()>100);
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-canvas-application.png"));
        w.m_dirty=false;
    }
    void sequenceExportRefusesSourceOverwrite() {
        const QString dir=temp.filePath("i1"); QDir().mkpath(dir);
        QImage red(64,64,QImage::Format_RGB32); red.fill(Qt::red);
        QImage blue(64,64,QImage::Format_RGB32); blue.fill(Qt::blue);
        QVERIFY(red.save(dir+"/shot_0000.png")); QVERIFY(blue.save(dir+"/shot_0001.png"));
        QFile f0(dir+"/shot_0000.png"), f1(dir+"/shot_0001.png");
        QVERIFY(f0.open(QIODevice::ReadOnly)); QVERIFY(f1.open(QIODevice::ReadOnly));
        const QByteArray before0=f0.readAll(), before1=f1.readAll(); f0.close(); f1.close();

        Project p; Source s; s.id="seq"; s.media.kind=MediaRef::Kind::ImageSequence;
        s.media.frames<<dir+"/shot_0000.png"<<dir+"/shot_0001.png"; s.media.fileName="shot";
        s.fps=24; s.frameCount=2; p.sources<<s;
        Sequence seq; seq.append("seq",2);

        ExportJob job; job.project=p; job.sequence=seq; job.first=1; job.last=1; job.fps=24;
        job.format=ExportJob::Format::PngSequence; job.output=dir+"/shot";
        std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString error;
        QVERIFY(!runExport(job,done,cancel,&error));
        QVERIFY2(error.contains(QStringLiteral("source"),Qt::CaseInsensitive),qPrintable(error));
        QFile a0(dir+"/shot_0000.png"), a1(dir+"/shot_0001.png");
        QVERIFY(a0.open(QIODevice::ReadOnly)); QVERIFY(a1.open(QIODevice::ReadOnly));
        QCOMPARE(a0.readAll(),before0); QCOMPARE(a1.readAll(),before1);

        job.output=dir+"/out"; done=0; error.clear();
        QVERIFY2(runExport(job,done,cancel,&error),qPrintable(error));
        QVERIFY(QFile::exists(dir+"/out_0000.png"));
    }
    void compareBothExportsSilentAAudio() {
        Project p;
        Source a; a.id="a"; a.media.kind=MediaRef::Kind::Canvas; a.media.width=a.media.height=64;
        a.fps=24; a.frameCount=6;
        Source b; b.id="b"; b.media.kind=MediaRef::Kind::Video;
        b.media.path=QApplication::applicationDirPath()+"/qa-audio-loop.mp4";
        b.media.fileName="qa-audio-loop.mp4"; b.fps=24; b.frameCount=100;
        p.sources<<a<<b;
        Sequence seq; seq.append("a",6);

        ExportJob job; job.project=p; job.sequence=seq; job.first=0; job.last=5; job.fps=24;
        job.format=ExportJob::Format::Mp4H264; job.output=temp.filePath("both-silent-a.mp4");
        job.compare.layout=ExportJob::Compare::Layout::SideBySide; job.compare.sourceId="b";
        job.compare.audioBoth=true; job.compare.audioFromB=false;
        for (int i=0;i<=6;++i) { job.compare.bFrame.push_back(i); job.compare.bTime.push_back(i/24.0); }
        std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString error;
        QVERIFY2(runExport(job,done,cancel,&error),qPrintable(error));
        QString audioError; const auto clip=AudioClip::decode(job.output,&audioError);
        QVERIFY2(clip && clip->frames()>0,qPrintable(audioError));
    }
    void endlessScrubbingAndConsole() {
        MainWindow w; w.createCanvas("Scrub",{64,48},24,24);
        w.m_endlessScrubbing=true;
        w.goToFrame(23); w.scrubRelative(2); QCOMPARE(w.m_current,int64_t(1));
        w.scrubRelative(-3); QCOMPARE(w.m_current,int64_t(22));
        w.m_soloLoop=true; w.m_soloIn=5; w.m_soloOut=9;
        w.goToFrame(9); w.scrubRelative(1); QCOMPARE(w.m_current,int64_t(5));
        w.scrubRelative(-1); QCOMPARE(w.m_current,int64_t(9));
        w.m_endlessScrubbing=false; w.goToFrame(23); w.scrubRelative(5); QCOMPARE(w.m_current,int64_t(23));
        QSignalSpy scrub(w.m_timeline,&Timeline::scrubBy);
        QMouseEvent press(QEvent::MouseButtonPress,{120,30},{120,30},Qt::MiddleButton,Qt::MiddleButton,Qt::NoModifier);
        QApplication::sendEvent(w.m_timeline,&press);
        QMouseEvent move(QEvent::MouseMove,{180,30},{180,30},Qt::NoButton,Qt::MiddleButton,Qt::NoModifier);
        QApplication::sendEvent(w.m_timeline,&move); QCOMPARE(scrub.count(),1); QCOMPARE(scrub.front().front().toInt(),10);
        QTest::mouseRelease(w.m_timeline,Qt::MiddleButton);
        w.runConsoleCommand("frame 7"); QCOMPARE(w.m_current,int64_t(7));
        w.runConsoleCommand("tool highlighter"); QCOMPARE(w.m_view->tool(),Tool::Highlighter);
        w.runConsoleCommand("status"); w.runConsoleCommand("help");
        auto* log=w.m_console->findChild<QPlainTextEdit*>("ConsoleLog"); QVERIFY(log);
        QVERIFY(log->toPlainText().contains("24")); QVERIFY(log->toPlainText().contains("help | status"));
        w.resize(1100,800); w.show(); w.m_console->show(); QTest::qWait(100);
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-console.png"));
        w.m_dirty=false;
    }
    void unifiedProjectDialog() {
        MainWindow w; w.createCanvas("Old",{64,48},6,24); w.m_dirty=false;
        const QString old=w.m_project.sources.front().id;
        QTimer::singleShot(30, [] {
            auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()); QVERIFY(d);
            QCOMPARE(d->objectName(),QString("NewProjectDialog"));
            QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-new-project-video.png"));
            for (auto* b : d->findChildren<QPushButton*>("TypeCard")) {
                auto* lab = b->findChild<QLabel*>("TypeCardLabel");
                if (lab && lab->text().contains("2D")) b->click();
            }
            d->findChild<QLineEdit*>("ProjectName")->setText("New animation");
            d->findChild<QSpinBox*>("CanvasWidth")->setValue(320);
            d->findChild<QSpinBox*>("CanvasHeight")->setValue(180);
            d->findChild<QSpinBox*>("CanvasFrames")->setValue(30);
            d->findChild<QSpinBox*>("VideoLengthFrames")->setValue(36);
            QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-new-project.png")); d->accept();
        });
        w.newProject();
        QCOMPARE(w.m_project.sources.size(),1); QVERIFY(w.m_project.sources.front().id!=old);
        QCOMPARE(w.m_project.sources.front().media.width,320); QCOMPARE(w.m_seq.total,int64_t(36));
        QCOMPARE(w.viewFps(),30.0); QCOMPARE(w.m_project.timeline.name,QString("New animation"));
        const QString keep=w.m_project.sources.front().id;
        QTimer::singleShot(30, [] { auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()); QVERIFY(d); d->reject(); });
        w.newProject(); QCOMPARE(w.m_project.sources.front().id,keep); QVERIFY(w.m_dirty);
        w.m_dirty=false;
        QTimer::singleShot(30, [] { auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()); QVERIFY(d); d->accept(); });
        w.newProject(); QVERIFY(w.m_project.sources.isEmpty()); QCOMPARE(w.m_seq.total,int64_t(0));
    }
    void settingsDialog() {
        MainWindow w; w.m_dirty=false;
        QTimer::singleShot(30, [] {
            auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()); QVERIFY(d);
            QCOMPARE(d->objectName(),QString("SettingsDialog"));
            auto nav=d->findChildren<QPushButton*>("SettingsNav");
            QCOMPARE(nav.size(),5);  // the Experimental page went with Maya Sync
            QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-settings-general.png"));
            auto* hud=d->findChild<QCheckBox*>("SettingsHud"); QVERIFY(hud); hud->setChecked(true);
            auto* autoUpdate=d->findChild<QCheckBox*>("SettingsAutoUpdate"); QVERIFY(autoUpdate); autoUpdate->setChecked(false);
            nav[1]->click();
            QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-settings-appearance.png"));
            nav[2]->click();
            QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-settings-playback.png"));
            nav[3]->click();
            QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-settings-advanced.png"));
            nav[4]->click();
            QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-settings-shortcuts.png"));
            QVERIFY(!d->findChild<QCheckBox*>("SettingsExperimental"));
            d->accept();
        });
        w.showSettingsDialog();
        QVERIFY(QSettings().value("view/hud",false).toBool());
        QVERIFY(!QSettings().value("update/autoCheck",true).toBool());
        w.m_dirty=false;
    }
    void outsideStillExportAndOptions() {
        QImage frame(320,180,QImage::Format_RGBA8888); frame.fill(Qt::black);
        Source source; source.media.fileName="Still";
        Annotation a=rect("outside"); a.x=-.5; a.y=-.4; a.angle=.5; a.stretchX=1.7; a.size=18;
        source.annotations[0]={a};
        StillFrameOptions o; o.background=Qt::transparent; o.video=false; o.tracks=false;
        const QRectF bounds=stillFrameBounds(frame.size(),source,0,o);
        QVERIFY(bounds.left() < -100); QVERIFY(bounds.top()< -40);
        const QImage out=composeStillFrame(frame,source,0,o); QVERIFY(!out.isNull());
        QCOMPARE(out.size(),bounds.size().toSize()); QCOMPARE(out.pixelColor(0,0).alpha(),0);
        int red=0; for(int y=0;y<out.height();++y) for(int x=0;x<out.width();++x) if(out.pixelColor(x,y).red()>180) ++red;
        QVERIFY(red>400); QVERIFY(out.save(QApplication::applicationDirPath()+"/qa-still-auto-bounds.png"));
        o.includeOutside=false; QCOMPARE(composeStillFrame(frame,source,0,o).size(),frame.size());
        o.includeOutside=true; o.notes=false; o.padding=0;
        QCOMPARE(composeStillFrame(frame,source,0,o).size(),frame.size());
        o.scale=2; QCOMPARE(composeStillFrame(frame,source,0,o).size(),QSize(640,360));
        Annotation far=a; far.tx=1000000; source.annotations[0]={far}; o.notes=true;
        QVERIFY(composeStillFrame(frame,source,0,o).isNull());
        source.annotations[0]={a};
        FrameExportDialog dialog(frame,source,0);
        auto* bg=dialog.findChild<QComboBox*>("FrameBackground"); auto* format=dialog.findChild<QComboBox*>("FrameFormat");
        bg->setCurrentIndex(2); QCOMPARE(dialog.options().background.alpha(),0);
        format->setCurrentIndex(1); QCOMPARE(dialog.options().background.alpha(),255); QCOMPARE(dialog.format(),QByteArray("jpg"));
        dialog.findChild<QDoubleSpinBox*>("FrameScale")->setValue(50); QCOMPARE(dialog.options().scale,.5);
        dialog.show(); QTest::qWait(50); QVERIFY(dialog.grab().save(QApplication::applicationDirPath()+"/qa-frame-options.png"));
    }
    void stillExportUsesOptionsAndCommitsText() {
        MainWindow w; w.resize(1000,700); w.show(); w.createCanvas("Frame",{320,180},12,24);
        QTRY_VERIFY(w.m_view->m_a.frame);
        Annotation a=rect("outside"); a.x=-.6; a.y=.2; w.onAnnotationCreated(a);
        Annotation text=rect("text-commit"); text.type="text"; text.text="Before"; w.onAnnotationCreated(text);
        w.m_view->editText(text.id); QVERIFY(w.m_view->m_textEdit); w.m_view->m_textEdit->setPlainText("Committed current text");
        QString path=temp.filePath("export-with-outside.png");
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs,true);
        QTimer driver;
        connect(&driver,&QTimer::timeout,&w,[&] {
            auto* modal=QApplication::activeModalWidget();
            if(auto* options=dynamic_cast<FrameExportDialog*>(modal)) {
                options->findChild<QComboBox*>("FrameFormat")->setCurrentIndex(0);
                options->findChild<QCheckBox*>("FrameIncludeOutside")->setChecked(true); options->accept();
            } else if(auto* file=qobject_cast<QFileDialog*>(modal)) {
                file->setDirectory(temp.path());
                if (auto* edit=file->findChild<QLineEdit*>("fileNameEdit")) edit->setText(QFileInfo(path).fileName());
                QMetaObject::invokeMethod(file,"accept",Qt::QueuedConnection);
            }
        });
        driver.start(30); w.exportCurrentFrame(); driver.stop();
        QImage out(path); QVERIFY(!out.isNull()); QVERIFY(out.width()>320);
        QVERIFY(!w.m_view->isEditingText());
        QCOMPARE(w.m_project.sources.front().annotations.at(0).back().text,QString("Committed current text"));
        const QString aId=w.m_project.sources.front().id;
        w.createCanvas("B",{160,120},12,24);
        const QString bId=w.m_project.sources.back().id;
        w.chooseA(aId); w.chooseB(bId);
        QTRY_VERIFY(w.m_view->m_b.frame); w.m_view->setActiveSide(1);
        Annotation b=rect("outside-b"); b.x=-.7; w.onAnnotationCreated(b);
        path=temp.filePath("export-active-b.png");
        driver.start(30); w.exportCurrentFrame(); driver.stop();
        const QImage bOut(path); QVERIFY(!bOut.isNull()); QVERIFY(bOut.width()>160); QCOMPARE(bOut.height(),152);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs,false);
        w.m_dirty=false;
    }
    void stillExportTransformedImagesTextThickPensAndFormats() {
        QImage frame(320,180,QImage::Format_RGBA8888); frame.fill(Qt::black);
        QImage blue(12,12,QImage::Format_RGBA8888); blue.fill(Qt::blue);
        QByteArray bytes; QBuffer buffer(&bytes); QVERIFY(buffer.open(QIODevice::WriteOnly)); QVERIFY(blue.save(&buffer,"PNG"));
        Annotation picture=rect("picture"); picture.type="image"; picture.x=1.2; picture.y=.3; picture.w=.4; picture.h=.3;
        picture.angle=.4; picture.stretchX=1.7; picture.stretchY=1.4;
        picture.src="data:image/png;base64,"+QString::fromLatin1(bytes.toBase64());
        Annotation text=rect("text"); text.type="text"; text.x=.5; text.y=1.6; text.text="Outside text"; text.fontSize=30;
        Annotation pen=rect("pen"); pen.type="stroke"; pen.points={{-.5,-.8},{-.2,-.5}}; pen.size=120; pen.penStyle="pen"; pen.stretchX=1.4;
        Source source; source.annotations[0]={picture,text,pen};
        StillFrameOptions o; o.background=Qt::transparent; o.video=false; o.tracks=false;
        const QImage out=composeStillFrame(frame,source,0,o); QVERIFY(!out.isNull());
        int bluePixels=0,redPixels=0;
        for(int y=0;y<out.height();++y) for(int x=0;x<out.width();++x) {
            const auto c=out.pixelColor(x,y); if(c.blue()>200 && c.red()<40) ++bluePixels; if(c.red()>200) ++redPixels;
            if(x==0 || y==0 || x==out.width()-1 || y==out.height()-1) QCOMPARE(c.alpha(),0);
        }
        QVERIFY(bluePixels>1000); QVERIFY(redPixels>2000);
        QVERIFY(out.save(QApplication::applicationDirPath()+"/qa-still-outside-content.png"));
        for(const QByteArray format : {QByteArray("png"),QByteArray("jpg"),QByteArray("tif")}) {
            const QString path=temp.filePath("still."+QString::fromLatin1(format));
            QImageWriter writer(path,format); writer.setQuality(90); QVERIFY2(writer.write(out),qPrintable(writer.errorString()));
            const QImage loaded(path); QCOMPARE(loaded.size(),out.size());
            if(format!="jpg") QCOMPARE(loaded.pixelColor(0,0).alpha(),0);
        }
    }
    void playbackPrefetchFitsCacheAndStopsWhenIdle() {
        auto cache=std::make_shared<FrameCache>(); cache->setBudget(qint64(256)<<20);
        auto source=std::make_unique<CountingUhdSource>(); auto* counter=source.get();
        FrameServer server(std::move(source),cache,0);
        server.request(0,true,0,299);
        QTRY_VERIFY_WITH_TIMEOUT(server.isCached(0),3000);
        QTest::qWait(150);
        const int settled=counter->decoded.load();
        QTest::qWait(150);
        QCOMPARE(counter->decoded.load(),settled); QVERIFY(settled<=8); QVERIFY(server.isCached(0));
        for (int i=1;i<20;++i) {
            server.request(i,true,0,299); QTRY_VERIFY_WITH_TIMEOUT(server.isCached(i),3000);
        }
        server.setIdle(); QTest::qWait(50); cache->clear();
        const int idle=counter->decoded.load(); QTest::qWait(100); QCOMPARE(counter->decoded.load(),idle);
    }
    void reviewRangeSemantics() {
        Source s; s.annotations[10]={rect()}; s.annotations[20]={}; s.annotations[30]={rect()};
        const auto ranges=s.reviewRanges(40);
        QCOMPARE(ranges.size(),2); QCOMPARE(ranges[0].first,10); QCOMPARE(ranges[0].last,20);
        QVERIFY(!inReviewRange(ranges,9)); QVERIFY(inReviewRange(ranges,19)); QVERIFY(inReviewRange(ranges,20));
        QVERIFY(!inReviewRange(ranges,21)); QVERIFY(inReviewRange(ranges,39));
        QCOMPARE(s.reviewRanges(0).size(),0);
        Track t; t.points[2]={.1,.1}; t.points[6]={.2,.2}; t.keys={2}; s.tracks={t};
        const auto tracked=s.reviewRanges(40); QVERIFY(inReviewRange(tracked,4)); QVERIFY(!inReviewRange(tracked,7));
        QCOMPARE(s.reviewRanges(5).back().last,4);
    }
    void reviewBarsRenderedColorsAndBoundaries() {
        ClipBar bar; bar.resize(800,48); bar.setClip("A very long source name for layout verification.mp4",100,10,100);
        bar.setReviewMarks({199,110,120,110}, {115});
        const auto colorCount=[](const QImage& image, QColor wanted, QRect area) {
            int count=0; for(int y=area.top();y<=area.bottom();++y) for(int x=area.left();x<=area.right();++x)
                if(image.pixelColor(x,y)==wanted) ++count;
            return count;
        };
        QImage image=bar.grab().toImage();
        QVERIFY(colorCount(image,Pal::review,QRect(119,30,6,10))>0);
        QCOMPARE(colorCount(image,Pal::review,QRect(130,30,50,10)),0); // no fill between keys
        QVERIFY(colorCount(image,Pal::reviewActive,QRect(52,0,696,16))>0);
        QVERIFY(colorCount(image,Pal::review,QRect(744,30,8,10))>0); // final single-frame edit remains visible
        bar.setClip("clip",100,15,100); image=bar.grab().toImage();
        QCOMPARE(colorCount(image,Pal::reviewActive,QRect(52,0,696,16)),0);
        bar.setClip("clip",100,20,100); image=bar.grab().toImage();
        QVERIFY(colorCount(image,Pal::reviewActive,QRect(52,0,696,16))>0);
        bar.setClip("one",1,0); bar.setReviewMarks({0},{}); image=bar.grab().toImage();
        QVERIFY(colorCount(image,Pal::reviewActive,QRect(40,0,100,16))>0);
        QVERIFY(image.save(QApplication::applicationDirPath()+"/qa-review-single-frame.png"));
        Timeline bottom; bottom.resize(800,60); bottom.setFrameCount(100); bottom.setMarks({20,10,10},{}); bottom.setCurrent(10);
        image=bottom.grab().toImage(); QVERIFY(colorCount(image,Pal::reviewActive,QRect(90,0,620,16))>0);
        QCOMPARE(colorCount(image,Pal::review,QRect(164,35,40,4)),0);
        bottom.setCurrent(15); image=bottom.grab().toImage(); QCOMPARE(colorCount(image,Pal::reviewActive,QRect(90,0,620,16)),0);
        bar.setClip("empty",0,0); image=bar.grab().toImage(); QCOMPARE(colorCount(image,Pal::review,QRect(0,0,800,48)),0);
    }
    void reviewNavigationLoopUndoAndClipChanges() {
        MainWindow w; w.resize(1200,850); w.show(); w.createCanvas("Review A",QSize(320,180),60,24);
        auto* a=&w.m_project.sources.front(); a->annotations[5]={rect()}; a->annotations[15]={}; a->annotations[30]={rect()};
        w.refreshMarks(); w.goToFrame(5); w.jumpReviewKey(1); QCOMPARE(w.m_current,15); w.jumpReviewKey(-1); QCOMPARE(w.m_current,5);
        w.loopReviewRange(8); QCOMPARE(w.playRange().first,5); QCOMPARE(w.playRange().second,14);
        w.loopReviewRange(15); QCOMPARE(w.playRange().first,15); QCOMPARE(w.playRange().second,15);
        w.clearLoop(); w.goToFrame(35); w.clearCurrentFrame(); QVERIFY(inReviewRange(w.m_reviewRanges,35)); QVERIFY(!inReviewRange(w.m_reviewRanges,36));
        w.undo(); QVERIFY(inReviewRange(w.m_reviewRanges,36)); w.redo(); QVERIFY(!inReviewRange(w.m_reviewRanges,36));
        w.createCanvas("Review B",QSize(320,180),40,24); w.m_project.sources.back().annotations[3]={rect()};
        w.setSolo(QString()); w.rebuildSequence(); w.goToFrame(40); w.jumpReviewKey(1); QCOMPARE(w.m_current,63);
        w.loopReviewRange(65); QCOMPARE(w.playRange().first,63); QCOMPARE(w.playRange().second,99);
        w.clearLoop(); w.goToFrame(5); QTest::qWait(80);
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-review-ranges.png"));
        QVERIFY(w.m_project.save(QApplication::applicationDirPath()+"/qa-review-demo.frvm",nullptr));
        w.m_dirty=false;
    }
    void compareReviewRangesRespectDifferentFps() {
        MainWindow w; w.createCanvas("A",QSize(320,180),24,24); const QString a=w.m_project.sources.front().id;
        w.createCanvas("B",QSize(320,180),96,48); const QString b=w.m_project.sources.back().id;
        w.m_project.find(b)->annotations[24]={rect()}; w.m_project.find(b)->annotations[48]={};
        w.setSolo(a); w.setCompareSource(b); w.m_compareByTime=true; w.rebuildSequence(); w.refreshMarks();
        QVERIFY(!inReviewRange(w.m_reviewRanges,11)); QVERIFY(inReviewRange(w.m_reviewRanges,12));
        QVERIFY(inReviewRange(w.m_reviewRanges,24)); QVERIFY(!inReviewRange(w.m_reviewRanges,25));
        w.goToFrame(30); QSignalSpy seek(w.m_clipBar,&ClipBar::scrubbed);
        QTest::mouseClick(w.m_clipBar,Qt::LeftButton,Qt::NoModifier,QPoint(w.m_clipBar->width()-52,30));
        QCOMPARE(w.m_current,47); // top bar still moves past the end of the shorter A
        w.setCompareMode(CompareMode::Off); QVERIFY(w.m_reviewRanges.isEmpty()); w.m_dirty=false;
    }
    void steppedPlaybackHoldsTimingSeeksAndLoops() {
        MainWindow w; w.createCanvas("Stepped",QSize(320,180),24,24); auto& s=w.m_project.sources.front();
        w.togglePlay(true); QVERIFY(!w.m_playing); // requires a bookmark in range
        s.bookmarks[2]={}; s.bookmarks[7]={}; s.bookmarks[15]={}; w.refreshMarks();
        auto* srv=w.m_media.server(s.id); srv->request(0,true,0,23);
        QTRY_VERIFY_WITH_TIMEOUT(srv->isCached(15),3000);
        w.goToFrame(5); w.togglePlay(true); w.m_playTimer.stop();
        QVERIFY(w.m_playing); QVERIFY(w.m_stepped); QCOMPARE(w.m_current,2); QVERIFY(!w.m_audio.isPlaying());
        const auto tick=[&] { w.m_nextDueNs=0; w.onPlayTick(); };
        for(int i=0;i<4;++i) tick(); QCOMPARE(w.m_current,2); tick(); QCOMPARE(w.m_current,7);
        w.goToFrame(12); QCOMPARE(w.m_current,7); QCOMPARE(w.m_steppedPosition,7);
        for(int i=0;i<8;++i) tick(); QCOMPARE(w.m_current,15);
        for(int i=0;i<9;++i) tick(); QCOMPARE(w.m_current,2);
        w.stopPlayback(); QVERIFY(!w.m_stepped);
        w.m_soloLoop=true; w.m_soloIn=4; w.m_soloOut=12;
        QCOMPARE(w.playbackBookmarks(),QVector<qint64>{7}); w.togglePlay(true); w.m_playTimer.stop(); QCOMPARE(w.m_current,7);
        for(int i=0;i<20;++i) tick(); QCOMPARE(w.m_current,7);
        s.bookmarks.clear(); tick(); QVERIFY(!w.m_playing);
        w.m_soloLoop=false; s.bookmarks[2]={}; w.goToFrame(0); w.togglePlay(); w.m_playTimer.stop(); QVERIFY(!w.m_stepped); w.stopPlayback();
        w.m_dirty=false;
    }
    void audioWaitsForLoopPictureAndStopsAfterPause() {
        MainWindow w; w.createCanvas("Audio loop",QSize(64,48),24,24);
        if (!w.m_audio.available()) QSKIP("No Windows audio output device");
        const QString id=w.m_project.sources.front().id;
        auto slow=std::make_unique<SlowLoopSource>(); auto* delay=slow.get(); w.m_media.add(id,std::move(slow));
        auto pcm=std::make_shared<AudioClip>(); pcm->pcm.resize(AudioClip::kRate*4);
        for(size_t i=0;i<pcm->pcm.size();++i) pcm->pcm[i]=int16_t(1200*std::sin(i*.03));
        w.m_audioClips[id]=pcm; w.m_audio.setMuted(true);
        auto* srv=w.m_media.server(id); srv->request(0,true,0,23);
        QTRY_VERIFY_WITH_TIMEOUT(srv->isCached(23),3000);
        w.goToFrame(23); w.togglePlay(); w.m_playTimer.stop(); QVERIFY(w.m_audio.isPlaying());
        // Make the first image unavailable on wrap, as with an evicted/long-GOP frame.
        srv->setIdle(); delay->delayFirst=true; w.m_media.clearCache(); w.m_shownKey=id+":23"; w.m_current=23;
        w.m_audio.play(pcm,1.1,1.0); w.onPlayTick();
        QCOMPARE(w.m_current,0); QVERIFY(!w.m_audio.isPlaying());
        QTRY_VERIFY_WITH_TIMEOUT(w.m_shownKey==id+":0",3000);
        QVERIFY(w.m_audio.isPlaying());
        w.stopPlayback(); QVERIFY(!w.m_audio.isPlaying());
        w.onFrameReady(id,0); w.syncAudio(true); QTest::qWait(80); QVERIFY(!w.m_audio.isPlaying());
        // Stop is idempotent and also shuts down an orphaned output stream.
        w.m_audio.play(pcm,0,1); QVERIFY(w.m_audio.isPlaying()); w.m_scrubSoundPending=true;
        w.stopPlayback(); QVERIFY(!w.m_audio.isPlaying()); QVERIFY(!w.m_scrubSoundPending);
        w.m_dirty=false;
    }
    void realVideoAudioWrapAndHome() {
        MainWindow w; w.resize(1100,800); w.show();
        if (!w.m_audio.available()) QSKIP("No Windows audio output device");
        const QString video=QApplication::applicationDirPath()+"/qa-audio-loop.mp4";
        QVERIFY(QFileInfo::exists(video)); w.openPaths({video});
        QCOMPARE(w.m_project.sources.size(),1); const QString id=w.m_project.sources.front().id;
        QTRY_VERIFY_WITH_TIMEOUT(w.m_audioClips.count(id) && w.m_audioClips.at(id),5000);
        auto* srv=w.m_media.server(id); srv->request(0,true,0,47);
        QTRY_VERIFY_WITH_TIMEOUT(srv->isCached(47),5000);
        w.m_audio.setMuted(true); w.togglePlay();
        QTRY_VERIFY_WITH_TIMEOUT(w.m_current>36,3000);
        QTRY_VERIFY_WITH_TIMEOUT(w.m_current<12,1500);
        QVERIFY(w.m_audio.isPlaying());
        QAction* home=nullptr;
        for(auto* action:w.findChildren<QAction*>()) if(action->shortcut()==QKeySequence(Qt::Key_Home)) home=action;
        QVERIFY(home); home->trigger(); QCOMPARE(w.m_current,0); QVERIFY(!w.m_playing); QVERIFY(!w.m_audio.isPlaying());
        QTest::qWait(120); QCOMPARE(w.m_current,0); QVERIFY(!w.m_audio.isPlaying());
        w.m_dirty=false;
    }
    void playbackStartupMustNotSkipWhenDisabled() {
        MainWindow w; w.createCanvas("Startup clock",QSize(64,48),480,240);
        if (!w.m_audio.available()) QSKIP("No Windows audio output device");
        const QString id=w.m_project.sources.front().id;
        auto pcm=std::make_shared<AudioClip>(); pcm->pcm.resize(AudioClip::kRate*4,0);
        w.m_audioClips[id]=pcm; w.m_audio.setMuted(true); w.m_realtime=false;
        auto* srv=w.m_media.server(id); srv->request(0,true,0,479);
        QTRY_VERIFY_WITH_TIMEOUT(srv->isCached(120),3000);
        w.goToFrame(0); w.togglePlay(); w.m_playTimer.stop(); QCOMPARE(w.m_current,0);
        QTest::qSleep(350); // simulate an expensive UI task before the first timer event
        const double heard=w.m_audio.position(); w.onPlayTick();
        qInfo("startup: audio=%.3fs, displayed frame=%lld, skip disabled",heard,(long long)w.m_current);
        QVERIFY2(w.m_current<=1,"Playback skipped initial frames even though Skip Frames to Keep Up is disabled");
        QVERIFY(w.m_audio.position()<.08); // large clock debt was re-anchored to the next displayed frame
        for(int i=0;i<20;++i) {
            const auto previous=w.m_current; QTest::qSleep(8); w.onPlayTick();
            QVERIFY(w.m_current>=previous && w.m_current<=previous+1);
        }
        // Opting in to real-time playback still permits frame skipping.
        w.stopPlayback(); w.goToFrame(0); w.m_realtime=true; w.togglePlay(); w.m_playTimer.stop();
        QTest::qSleep(160); w.onPlayTick(); QVERIFY(w.m_current>1);
        w.stopPlayback(); w.m_dirty=false;
    }
    void audioClockRestartsAtRequestedPosition() {
        AudioEngine engine; if (!engine.available()) QSKIP("No Windows audio output device"); engine.setMuted(true);
        auto pcm=std::make_shared<AudioClip>(); pcm->pcm.resize(AudioClip::kRate*6,0);
        for(int i=0;i<12;++i) {
            engine.snippet(pcm,.5,.045); QTest::qSleep(60); engine.stop(); QTest::qSleep(50);
            engine.play(pcm,0,1); const double initial=engine.position();
            QVERIFY2(initial>=0 && initial<.08,qPrintable(QString("restart %1 started at %2 seconds").arg(i).arg(initial)));
            QTest::qSleep(35); QVERIFY(engine.position()<.18); engine.stop();
        }
    }
    void audioClockRejectsInvalidAndStaleReports() {
        QCOMPARE(audioClockSeconds(AudioClockUnit::Samples,48000,48000,4).value(),1.0);
        QCOMPARE(audioClockSeconds(AudioClockUnit::Bytes,192000,48000,4).value(),1.0);
        QCOMPARE(audioClockSeconds(AudioClockUnit::Milliseconds,1000,48000,4).value(),1.0);
        QVERIFY(!audioClockSeconds(AudioClockUnit::Unsupported,1,48000,4));
        AudioClock clock;
        QVERIFY(clock.observe(3.333,.005,.06)<=.005); // an old 80-frame report cannot jump a fresh session
        const double before=clock.observe(.04,.05,.1);
        QVERIFY(clock.observe(.02,.06,.1)>=before); // device jitter never rewinds video
        clock.reset(); QCOMPARE(clock.last(),0.0);
        QCOMPARE(clock.observe(std::nullopt,.04,.02),.02); // fallback is bounded by submitted audio
        clock.reset(); QVERIFY(clock.observe(std::numeric_limits<double>::quiet_NaN(),.01,.06)<=.01);
    }
    void repeatedSpaceStartsFromDisplayedFrame() {
        MainWindow w; w.resize(1000,720); w.show(); w.createCanvas("Space startup",QSize(64,48),480,240);
        if (!w.m_audio.available()) QSKIP("No Windows audio output device");
        const QString id=w.m_project.sources.front().id;
        auto pcm=std::make_shared<AudioClip>(); pcm->pcm.resize(AudioClip::kRate*4,0);
        w.m_audioClips[id]=pcm; w.m_audio.setMuted(true); w.m_realtime=false;
        auto* srv=w.m_media.server(id); srv->request(0,true,0,479);
        QTRY_VERIFY_WITH_TIMEOUT(srv->isCached(300),3000);
        QVERIFY(QTest::qWaitForWindowActive(&w));
        for(int i=0;i<8;++i) {
            const qint64 start=i%2 ? 110 : 0; w.goToFrame(start); w.m_view->setFocus();
            QTest::keyClick(&w,Qt::Key_Space); QVERIFY(w.m_playing); w.m_playTimer.stop(); QCOMPARE(w.m_current,start);
            QTest::qSleep(120); w.onPlayTick(); QVERIFY(w.m_current>=start && w.m_current<=start+1);
            QTest::keyClick(&w,Qt::Key_Space); QVERIFY(!w.m_playing); QVERIFY(!w.m_audio.isPlaying());
        }
        w.m_soloLoop=true; w.m_soloIn=80; w.m_soloOut=120; w.goToFrame(0); w.togglePlay(); w.m_playTimer.stop();
        QCOMPARE(w.m_current,80); // an explicitly enabled In/Out range is still respected
        w.stopPlayback(); w.m_dirty=false;
    }
    // ======================================================================== 1.0
    void yuvFramesRenderOnGpuLikeCpu() {
        const QString video=QApplication::applicationDirPath()+"/qa-yuv-quads.mp4";
        QVERIFY2(QFileInfo::exists(video),"run tools/test-features.bat to create the test clips");
        VideoDecoder dec; QString error; QVERIFY2(dec.open(video,&error),qPrintable(error));
        VideoFrame f; QVERIFY2(dec.decodeFrame(6,f,&error),qPrintable(error));
        QVERIFY(f.isYuv());
        QCOMPARE(f.sizeInBytes(),qint64(320*180*3/2));                    // 4:2:0 = 1.5 bytes per pixel
        QVERIFY(f.sizeInBytes()*100<=qint64(320)*180*4*40);               // >= 60% less than RGBA
        const QImage cpu=f.toImage(); QCOMPARE(cpu.size(),QSize(320,180));
        Viewport v; v.resize(760,480); v.setMediaSize({320,180});
        v.setFrame(std::make_shared<const VideoFrame>(std::move(f)));
        v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v)); v.setZoom(2.0); QTest::qWait(60);
        const QImage gpu=v.grabFramebuffer();
        QVERIFY(gpu.save(QApplication::applicationDirPath()+"/qa-gpu-yuv.png"));
        const QPointF centres[]={{80,45},{240,45},{80,135},{240,135}};
        const QColor expected[]={QColor(255,0,0),QColor(0,255,0),QColor(0,0,255),QColor(128,128,128)};
        int worstCpu=0, worstTruth=0;
        for (int i=0;i<4;++i) {
            const QColor g=gpu.pixelColor((v.annoXf().map(centres[i])*gpu.devicePixelRatio()).toPoint());
            const QColor c=cpu.pixelColor(centres[i].toPoint());
            worstCpu=std::max({worstCpu,std::abs(g.red()-c.red()),std::abs(g.green()-c.green()),std::abs(g.blue()-c.blue())});
            worstTruth=std::max({worstTruth,std::abs(g.red()-expected[i].red()),std::abs(g.green()-expected[i].green()),std::abs(g.blue()-expected[i].blue())});
        }
        QVERIFY2(worstCpu<=4,qPrintable(QString("GPU vs CPU conversion differs by %1").arg(worstCpu)));
        QVERIFY2(worstTruth<=10,qPrintable(QString("GPU colours off by %1").arg(worstTruth)));
        // Mirrored view: the picture flips with the overlay transform.
        v.setFlipHorizontal(true); QTest::qWait(40);
        const QImage flipped=v.grabFramebuffer();
        const QColor redSide=flipped.pixelColor((v.annoXf().map(centres[0])*flipped.devicePixelRatio()).toPoint());
        QVERIFY(redSide.red()>200 && redSide.green()<60);
        QVERIFY(v.annoXf().map(centres[0]).x()>v.annoXf().map(centres[1]).x());
    }
    void nvdecAndCpuDecodeTheSameFrames() {
        const QString video=QApplication::applicationDirPath()+"/qa-audio-loop.mp4";
        QString error;
        VideoDecoder::setHardwareDecodingEnabled(true);
        VideoDecoder hw; QVERIFY2(hw.open(video,&error),qPrintable(error));
        VideoDecoder::setHardwareDecodingEnabled(false);
        VideoDecoder sw; QVERIFY2(sw.open(video,&error),qPrintable(error));
        VideoDecoder::setHardwareDecodingEnabled(true);
        QVERIFY(!sw.hardwareActive());
        qInfo().noquote() << "hardware decoder:" << hw.info().decoderName;
        for (int64_t i : {int64_t(0),int64_t(17),int64_t(5),int64_t(47),int64_t(30)}) {   // random order forces seeks
            VideoFrame a, b; QVERIFY(hw.decodeFrame(i,a,&error)); QVERIFY(sw.decodeFrame(i,b,&error));
            QVERIFY2(std::abs(a.averageLuma()-b.averageLuma())<0.75,qPrintable(QString("frame %1 differs").arg(i)));
        }
    }
    void timelineTrimSplitMoveUndoAndSave() {
        MainWindow w; w.resize(1400,900); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        QVERIFY(w.m_editorDock->isHidden());                                // hidden until Window > Timeline
        w.createCanvas("Shot A",{160,90},48,24);
        w.createCanvas("Shot B",{160,90},24,24);
        w.setSolo(QString());
        QCOMPARE(w.m_project.timeline.clips.size(),2); QCOMPARE(w.m_seq.total,int64_t(72));
        const QString idA=w.m_project.timeline.clips[0].sourceId;
        w.goToFrame(20); w.splitAtPlayhead();
        QCOMPARE(w.m_project.timeline.clips.size(),3);
        QCOMPARE(w.m_project.timeline.clips[0].out,19); QCOMPARE(w.m_project.timeline.clips[1].in,20);
        QCOMPARE(w.m_seq.total,int64_t(72)); QCOMPARE(w.locate(w.m_current).rawLocal,int64_t(20));
        const QString tail=w.m_project.timeline.clips[1].uid, shotB=w.m_project.timeline.clips[2].uid;
        // 1.1: without ripple a trim leaves a gap; with ripple the clips close up like 1.0's magnetic timeline.
        w.m_editor->setRipple(false);
        w.trimClip(tail,30,39);
        QCOMPARE(w.m_seq.total,int64_t(72)); QVERIFY(w.m_seq.at(25)->isGap()); QCOMPARE(w.m_project.timeline.clip(tail)->start,qint64(30));
        w.undo();
        w.m_editor->setRipple(true);
        w.trimClip(tail,30,39);
        QCOMPARE(w.m_seq.total,int64_t(20+10+24)); QCOMPARE(w.locate(25).rawLocal,int64_t(35));
        w.goToFrame(25); w.onAnnotationCreated(rect("on-tail"));
        QVERIFY(w.m_project.find(idA)->explicitAt(35));                     // keyed by source frame
        QVERIFY(w.m_reviewKeys.contains(25));
        w.moveClip(shotB,0); QCOMPARE(w.m_project.timeline.clips[0].uid,shotB); QCOMPARE(w.m_seq.segments[0].count,int64_t(24));
        w.undo(); QCOMPARE(w.m_project.timeline.clips[2].uid,shotB);           // move
        w.undo(); QVERIFY(!w.m_project.find(idA)->explicitAt(35));             // annotation
        w.undo(); QCOMPARE(w.m_project.timeline.clips[1].in,20); QCOMPARE(w.m_project.timeline.clips[1].out,-1);  // trim
        w.undo(); QCOMPARE(w.m_project.timeline.clips.size(),2); QCOMPARE(w.m_seq.total,int64_t(72));            // split
        w.redo(); w.redo(); QCOMPARE(w.m_project.timeline.clips.size(),3); QCOMPARE(w.m_project.timeline.clips[1].in,30);
        // Export follows the trims: timeline frame 25 is source frame 35 of Shot A.
        w.goToFrame(25); w.onAnnotationCreated(rect("export-check"));
        {
            ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=24; job.last=26; job.fps=24;
            job.format=ExportJob::Format::PngSequence; job.output=temp.filePath("trim/frame");
            std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString exportError;
            QVERIFY2(runExport(job,done,cancel,&exportError),qPrintable(exportError));
            auto reds=[](const QImage& img) { int n=0; for (int y=0;y<img.height();++y) for (int x=0;x<img.width();++x) { const QColor c=img.pixelColor(x,y); if (c.red()>150 && c.green()<90) ++n; } return n; };
            QCOMPARE(reds(QImage(temp.filePath("trim/frame_0000.png"))),0);    // source frame 34: nothing drawn yet
            QVERIFY(reds(QImage(temp.filePath("trim/frame_0001.png")))>20);    // source frame 35: the rectangle
        }
        const QString path=temp.filePath("trims.frvm"); QString error; QVERIFY2(w.m_project.save(path,&error),qPrintable(error));
        Project loaded; QVERIFY(loaded.load(path,&error));
        QCOMPARE(loaded.timeline.clips.size(),3); QCOMPARE(loaded.timeline.clips[1].in,30); QCOMPARE(loaded.timeline.clips[1].out,39);
        QCOMPARE(loaded.timeline.clips[1].uid,tail);
        QAction* show=w.findChild<QAction*>("Window/Timeline"); QVERIFY(show); show->trigger();
        QTRY_VERIFY(w.m_editorDock->isVisible());
        QCOMPARE(w.m_editor->clipCount(),3); QCOMPARE(w.m_editor->currentFrame(),w.m_current);
        w.m_editor->zoomToFit(); QTest::qWait(250);
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-timeline-editor.png"));
        // Trimmed-away frames: next/previous annotated frame skips them.
        w.goToFrame(0); QCOMPARE(w.annotatedGlobals(),QVector<qint64>({25}));
        w.m_editor->setRipple(false);
        w.m_dirty=false;
    }
    void pasteOntoLockedTrackDoesNotModifyIt() {
        MainWindow w; w.resize(1400,900); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Locked paste",{160,90},48,24);
        w.setSolo(QString()); showEditor(w);
        QVERIFY(!w.m_project.timeline.clips.isEmpty());
        const QString uid=w.m_project.timeline.clips[0].uid;
        const int64_t start=w.m_project.timeline.clips[0].start;
        const int before=w.m_project.timeline.videoClipCount();
        QWidget* c=w.m_editor->canvas();
        const QPointF p=w.m_editor->clipPoint(uid,0.5);
        press(c,p); release(c,p);
        key(c,Qt::Key_C,Qt::ControlModifier);
        w.m_editor->setCurrent(24);
        TrackState locked; locked.locked=true; w.setTrackState(0,0,locked);
        w.refreshTimelineEditor(true);
        key(c,Qt::Key_V,Qt::ControlModifier);
        QCOMPARE(w.m_project.timeline.videoClipCount(),before);
        QVERIFY(w.m_project.timeline.clip(uid));
        QCOMPARE(w.m_project.timeline.clip(uid)->start,start);
        // Unlocked paste still works (refresh resets the editor clipboard, so copy again).
        w.setTrackState(0,0,TrackState{});
        w.refreshTimelineEditor(true);
        const QPointF p2=w.m_editor->clipPoint(uid,0.5);
        press(c,p2); release(c,p2);
        key(c,Qt::Key_C,Qt::ControlModifier);
        w.m_editor->setCurrent(24);
        key(c,Qt::Key_V,Qt::ControlModifier);
        QCOMPARE(w.m_project.timeline.videoClipCount(),before+1);
        w.m_dirty=false;
    }
    void timelineVisibilityPersistsOnlyAfterClosing() {
        QSettings settings;
        QMap<QString,QVariant> saved;
        settings.beginGroup("layout");
        for (const QString& key : settings.allKeys()) saved[key]=settings.value(key);
        settings.endGroup();
        const QVariant geometry=settings.value("geometry");
        const auto restore=qScopeGuard([&] {
            settings.remove("layout"); settings.beginGroup("layout");
            for (auto it=saved.begin();it!=saved.end();++it) settings.setValue(it.key(),it.value());
            settings.endGroup();
            if (geometry.isValid()) settings.setValue("geometry",geometry); else settings.remove("geometry");
        });
        settings.remove("layout");
        {
            MainWindow first; first.show(); QVERIFY(QTest::qWaitForWindowExposed(&first));
            QVERIFY(first.m_editorDock->isHidden());
            first.findChild<QAction*>("Window/Timeline")->trigger(); QTRY_VERIFY(first.m_editorDock->isVisible());
            QVERIFY(!settings.contains("layout/timelineVisible")); // toggling alone is not a completed exit
            first.m_dirty=false; QVERIFY(first.close());
        }
        QVERIFY(settings.value("layout/timelineVisible").toBool());
        const QByteArray visibleState=settings.value("layout/state").toByteArray();
        {
            MainWindow reopened; reopened.show(); QVERIFY(QTest::qWaitForWindowExposed(&reopened));
            QTRY_VERIFY(reopened.m_editorDock->isVisible());
            reopened.setViewerOnly(true); QVERIFY(!reopened.m_editorDock->isVisible());
            reopened.m_dirty=false; QVERIFY(reopened.close()); // temporary focus view must not erase the choice
        }
        QVERIFY(settings.value("layout/timelineVisible").toBool());
        {
            MainWindow third; third.show(); QVERIFY(QTest::qWaitForWindowExposed(&third));
            QTRY_VERIFY(third.m_editorDock->isVisible());
            third.findChild<QAction*>("Window/Timeline")->trigger(); QVERIFY(third.m_editorDock->isHidden());
            third.m_dirty=false; QVERIFY(third.close());
        }
        QVERIFY(!settings.value("layout/timelineVisible").toBool());
        {
            MainWindow fourth; fourth.show(); QVERIFY(QTest::qWaitForWindowExposed(&fourth));
            QVERIFY(fourth.m_editorDock->isHidden()); fourth.m_dirty=false;
        }
        settings.remove("layout/timelineVisible"); settings.setValue("layout/state",visibleState);
        {
            MainWindow legacy; legacy.show(); QVERIFY(QTest::qWaitForWindowExposed(&legacy));
            QTRY_VERIFY(legacy.m_editorDock->isVisible()); legacy.m_dirty=false;
        }
    }

    void fullscreenTogglesInOneStepWithoutDrift() {
        // Item #30: entering / leaving full screen paints once at the final size, keeps the
        // window size exact over repeated toggles and leaves the panels as they were.
        MainWindow w; w.resize(1200,800); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        QTest::qWait(100);
        const QSize client=w.size(); const bool projectShown=!w.m_projectPanel->isHidden();
        int viewerPaints=0; QSize lastPaint;
        struct PaintSpy : QObject { int* n; QSize* last; QWidget* v;
            bool eventFilter(QObject* o,QEvent* e) override { if (e->type()==QEvent::Paint && o==v) { ++*n; *last=v->size(); } return false; } };
        PaintSpy spy; spy.n=&viewerPaints; spy.last=&lastPaint; spy.v=w.m_view; w.m_view->installEventFilter(&spy);
        for (int round=0; round<3; ++round) {
            w.toggleFullscreenMode();
            QVERIFY(w.m_borderlessFullscreen); QVERIFY(w.m_viewerOnly); QVERIFY(w.m_projectPanel->isHidden());
            const QRect screen=w.screen()->geometry();
            QVERIFY2(w.width()>=screen.width()-2 && w.height()>=screen.height()-2,qPrintable(QString("%1x%2").arg(w.width()).arg(w.height())));
            // The single synchronous repaint already happened at the full-screen size.
            QCOMPARE(lastPaint,w.m_view->size());
            if (round==0) QVERIFY(!w.m_toast || !w.m_toast->isVisible() || !w.m_toast->text().contains(Lang::translate("View mode · use the eye button to restore panels","보기 모드 · 눈 버튼을 눌러 패널 복원").left(6)));
#ifdef Q_OS_WIN
            const LONG_PTR style=GetWindowLongPtr(reinterpret_cast<HWND>(w.winId()),GWL_STYLE);
            QVERIFY(style&WS_POPUP); QVERIFY(style&WS_BORDER); QVERIFY(!(style&WS_CAPTION&~WS_BORDER));
#endif
            QTest::qWait(200);
            w.toggleFullscreenMode();
            QVERIFY(!w.m_borderlessFullscreen); QVERIFY(!w.m_viewerOnly);
            QCOMPARE(w.size(),client);
            QCOMPARE(lastPaint,w.m_view->size());
            QCOMPARE(!w.m_projectPanel->isHidden(),projectShown);
            QTest::qWait(200);
            QCOMPARE(w.size(),client);
        }
        w.m_view->removeEventFilter(&spy);
        QVERIFY(viewerPaints>0);
        w.m_dirty=false;
    }
    void windowMenuRestoresClosedPanels() {
        MainWindow w; w.resize(1200,800); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        auto* menu=w.findChild<QMenu*>("WindowMenu"); QVERIFY(menu);
        for (const char* name : {"Window/Project","Window/Sources","Window/Timeline","Window/Notes","Window/MotionGraph",
                                 "Window/Tracking","Window/Console","Window/Tools","Window/ClipBar","Window/ScrubBar","Window/Transport"})
            QVERIFY2(w.findChild<QAction*>(name),name);
        w.m_projectPanel->hide(); w.m_timelinePanel->hide(); w.m_leftSplit->hide(); w.m_toolStrip->hide();
        w.findChild<QAction*>("Window/Project")->trigger();
        QVERIFY(!w.m_projectPanel->isHidden()); QVERIFY(!w.m_leftSplit->isHidden());
        w.findChild<QAction*>("Window/Tools")->trigger(); QVERIFY(!w.m_toolStrip->isHidden());
        w.findChild<QAction*>("Window/Notes")->trigger(); QTRY_VERIFY(w.m_notesDock->isVisible());
        w.setViewerOnly(true); QVERIFY(w.m_projectPanel->isHidden()); QVERIFY(!w.m_notesDock->isVisible());
        w.setViewerOnly(false); QVERIFY(!w.m_projectPanel->isHidden()); QTRY_VERIFY(w.m_notesDock->isVisible());
        w.resetLayout();
        QVERIFY(!w.m_notesDock->isVisible()); QVERIFY(w.m_editorDock->isHidden()); QVERIFY(!w.m_timelinePanel->isHidden());
        w.m_dirty=false;
    }
    void onionSkinBehavesLikeAnimationTools() {
        MainWindow w; w.resize(1000,700); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Onion",{160,90},40,24);
        Source& s=w.m_project.sources.front();
        Annotation a=rect(); for (int k : {0,4,8,12,16}) { a.x=.01*k; a.id=QString("k%1").arg(k); s.annotations[k]={a}; }
        w.m_onion=true; w.m_onionMode=1; w.m_onionBefore=2; w.m_onionAfter=2; w.m_onionStep=4; w.m_onionTint=true;
        w.m_onionVideoBefore=0; w.m_onionVideoAfter=0;
        w.goToFrame(8);
        QCOMPARE(w.m_view->m_ghosts.size(),4);                                 // keys 4, 0 before; 12, 16 after
        QCOMPARE(w.m_view->m_ghosts[0].annotation.id,QString("k4"));
        QCOMPARE(w.m_view->m_ghosts[0].tint,w.m_onionBeforeColor);
        QVERIFY(w.m_view->m_ghosts[0].opacity>w.m_view->m_ghosts[1].opacity);  // nearest is strongest
        QCOMPARE(w.m_view->m_ghosts[2].tint,w.m_onionAfterColor);
        w.m_onionStep=1; w.goToFrame(9);                                       // held drawing is never ghosted over itself
        QCOMPARE(w.m_view->m_ghosts.size(),1);                                 // frame 7 shows key 4; 8, 10, 11 hold the shown key
        w.m_onionMode=0; w.m_onionBefore=1; w.m_onionAfter=1; w.m_onionVideoBefore=1; w.m_onionVideoAfter=1; w.m_onionStep=2;
        w.goToFrame(20);
        QCOMPARE(w.m_onionVideoFrames,QVector<int64_t>({18,22}));
        QTRY_VERIFY_WITH_TIMEOUT(w.m_view->m_ghostInfo.size()==2,5000);
        QCOMPARE(w.m_view->m_ghostInfo[0].tint,w.m_onionBeforeColor);
        QCOMPARE(w.m_view->m_ghostInfo[1].tint,w.m_onionAfterColor);
        w.m_onionTint=false; w.refreshAnnotations();
        QVERIFY(!w.m_view->m_ghostInfo[0].tint.isValid()); QVERIFY(!w.m_view->m_ghosts.front().tint.isValid());
        w.m_playing=true; w.refreshAnnotations(); QVERIFY(w.m_view->m_ghosts.isEmpty());   // hidden while playing by default
        w.m_onionWhilePlaying=true; w.refreshAnnotations(); QVERIFY(!w.m_view->m_ghosts.isEmpty());
        w.m_playing=false; w.m_onionTint=true; w.refreshAnnotations();
        QTimer::singleShot(80,[&] { QVERIFY(w.m_onionMenu->grab().save(QApplication::applicationDirPath()+"/qa-onion-settings.png")); w.m_onionMenu->close(); });
        w.m_onionMenu->exec(w.mapToGlobal(QPoint(80,80)));
        w.m_dirty=false;
    }
    // 1.2.9: drawn notes on the neighbouring frames show as onion skin in drawing mode (one-frame
    // exposure) and while comparing (ghosts come from the compare canvas the user draws on).
    void onionSkinGhostsDrawnNotes() {
        MainWindow w; w.resize(1000,700); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("OnionNotes",{320,180},30,24,Qt::white);
        const QString aid=w.m_project.sources.front().id;
        Source& s=*w.m_project.find(aid);
        Annotation prev=rect("prev"); Annotation cur=rect("cur"); cur.x=.45; Annotation next=rect("next"); next.x=.75;
        s.annotations[4]={prev}; s.annotations[5]={cur}; s.annotations[6]={next};
        const bool oldDrawing=w.m_drawingMode;
        w.m_onion=true; w.m_onionBefore=1; w.m_onionAfter=1; w.m_onionStep=1; w.m_onionVideoBefore=0; w.m_onionVideoAfter=0; w.m_onionTint=false;
        auto ghostIds=[&] { QStringList ids; for (const auto& g : w.m_view->m_ghosts) ids << g.annotation.id; ids.sort(); return ids; };
        for (bool drawing : {false,true})
            for (int mode : {0,1}) {
                w.m_drawingMode=drawing; w.m_onionMode=mode; w.goToFrame(5);
                QVERIFY2(ghostIds()==QStringList({"next","prev"}), qPrintable(QString("drawing=%1 mode=%2: %3").arg(drawing).arg(mode).arg(ghostIds().join(','))));
            }
        // Drawing mode, empty frame between two drawings: nothing shown, both neighbours ghosted.
        s.annotations.erase(5); w.m_drawingMode=true; w.m_onionMode=1; w.goToFrame(5);
        QVERIFY(w.m_view->items().isEmpty());
        QCOMPARE(ghostIds(),QStringList({"next","prev"}));
        // The ghosts are painted: the previous drawing's edge changes the picture only with onion skin on.
        // (Needs a GL context, so it runs on a real display, not under QT_QPA_PLATFORM=offscreen.)
        if (w.m_view->context() && w.m_view->context()->isValid()) {
        const QPoint edge=(w.m_view->annoToWidget(0).map(QPointF(.12*320,.32*180))).toPoint();
        auto redAt=[&](const QImage& img) { int best=0; const qreal dpr=img.devicePixelRatio();
            for (int dx=-3;dx<=3;++dx) for (int dy=-3;dy<=3;++dy) { const QColor c=img.pixelColor((QPointF(edge+QPoint(dx,dy))*dpr).toPoint()); best=std::max(best,c.red()-c.green()); }
            return best; };
        w.m_onion=false; w.refreshAnnotations(); QTest::qWait(50); const QImage off=w.m_view->grabFramebuffer();
        w.m_onion=true; w.refreshAnnotations(); QTest::qWait(50); const QImage on=w.m_view->grabFramebuffer();
        QVERIFY(on.save(QApplication::applicationDirPath()+"/qa-onion-drawn-notes.png"));
        QVERIFY2(redAt(off)<20 && redAt(on)>30, qPrintable(QString("off=%1 on=%2").arg(redAt(off)).arg(redAt(on))));
        }
        // Compare mode: ghosts come from the compare canvas, not from source A.
        w.createCanvas("OnionB",{320,180},30,24,Qt::white);
        const QString bid=w.m_project.sources.back().id;
        w.setSolo(aid); w.setCompareSource(bid); w.setCompareMode(CompareMode::SideBySide);
        w.m_compareSource.annotations[2]={rect("cmp-prev")}; w.m_compareSource.annotations[5]={rect("cmp-cur")}; w.m_compareSource.annotations[9]={rect("cmp-next")};
        w.m_drawingMode=false; w.m_onionMode=0; w.goToFrame(5);
        QVERIFY2(ghostIds()==QStringList({"cmp-next","cmp-prev"}), qPrintable(ghostIds().join(',')+QString(" local=%1").arg(w.locate(w.m_current).rawLocal)));
        for (const auto& g : w.m_view->m_ghosts) QCOMPARE(g.side,0);
        w.setCompareMode(CompareMode::Off);
        w.m_drawingMode=oldDrawing; w.m_dirty=false;
    }
    // 1.2.9: Video > Onion Skin shows a check mark; the timeline right-click menus offer
    // Split Clips at Playhead (the Ctrl+B command).
    void narrowWindowForPortraitClip() {
        // A portrait clip: the window (and view mode) can be made as narrow as the picture.
        MainWindow w; w.resize(1400,900); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Tall",{90,160},48,24);
        // Hidden viewer pages (the 3D viewport, wide toolbar) no longer set the window's width.
        for(int i=0;i<w.m_viewerStack->count();++i)
            QCOMPARE(w.m_viewerStack->widget(i)->sizePolicy().horizontalPolicy(),
                     i==w.m_viewerStack->currentIndex()?QSizePolicy::Preferred:QSizePolicy::Ignored);
        QVERIFY2(w.minimumSizeHint().width()<1000,qPrintable(QString::number(w.minimumSizeHint().width())));
        auto barFits=[&]{
            QWidget* bar=w.m_bottomBar; int right=0;
            QList<QWidget*> shown;
            for(QWidget* c:bar->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) if(c->isVisibleTo(bar)) shown<<c;
            std::sort(shown.begin(),shown.end(),[](QWidget* x,QWidget* y){ return x->x()<y->x(); });
            for(QWidget* c:shown) {
                if(c->x()<right) return QString("%1 overlaps").arg(c->toolTip().left(20));
                const int least=c->minimumWidth()>0?c->minimumWidth():c->minimumSizeHint().width();  // as layouts do
                if(c->width()<least-1)
                    return QString("%1 %2 '%3' squeezed %4<%5").arg(c->metaObject()->className(),c->objectName(),c->toolTip().left(20))
                        .arg(c->width()).arg(least);
                right=c->geometry().right()+1;
            }
            return right<=bar->width()?QString():QString("right %1 > bar %2").arg(right).arg(bar->width());
        };
        w.setViewerOnly(true,false); QTest::qWait(100);  // hidden panels give their width back on the next layout pass
        w.resize(360,800); QTest::qWait(150);
        QVERIFY2(w.width()<=400,qPrintable(QString::number(w.width())));
        QVERIFY(w.m_playBtn->isVisible()); QVERIFY(w.m_viewModeBtn->isVisible()); QVERIFY(w.m_fullscreenBtn->isVisible());
        QVERIFY(!w.m_volumeSlider->isVisible());
        w.showToast("A long status message that is much wider than a narrow portrait viewer would be");
        QVERIFY2(w.m_toast->geometry().left()>=0&&w.m_toast->geometry().right()<w.m_view->width(),
                 qPrintable(QString("toast %1..%2, viewer %3").arg(w.m_toast->x()).arg(w.m_toast->geometry().right()).arg(w.m_view->width())));
        { const QString why=barFits(); QVERIFY2(why.isEmpty(),qPrintable(why)); }
        QVERIFY(windowShot(w,QApplication::applicationDirPath()+"/qa-narrow-view-mode.png"));
        w.resize(1400,900); QTest::qWait(150);
        for(QWidget* c:w.m_transportCollapse) QVERIFY2(c->isVisible(),qPrintable(c->toolTip()));
        { const QString why=barFits(); QVERIFY2(why.isEmpty(),qPrintable(why)); }
        w.setViewerOnly(false,false); QTest::qWait(100);
        w.resize(300,900); QTest::qWait(150);
        QVERIFY2(w.width()<1000,qPrintable(QString::number(w.width())));
        { const QString why=barFits(); QVERIFY2(why.isEmpty(),qPrintable(why)); }
        w.m_dirty=false;
    }
    void mayaUsdSendAndPose() {
        // Maya's "Send to CHARONOS": --open-3d hands the exported USD to the running CHARONOS, which
        // turns the 3D viewport on and opens it with its textures, 24 animated frames and skeleton;
        // Pose mode then bends joints by dragging, with its own undo.
        QStringList args{"--open-3d","C:/x/scene.usda","clip.mp4"};
        QCOMPARE(Open3DRelay::takeOpen3DArg(args),QString("C:/x/scene.usda"));
        QCOMPARE(args,QStringList{"clip.mp4"});
        const QString usd=QStringLiteral(CHARONOS_TEST_FIXTURES "/maya_usd/charonos_usd_test.usda");
        QVERIFY(QFileInfo::exists(usd));
        MainWindow w; w.resize(1400,900); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        const QByteArray oldPipe=qgetenv("CHARONOS_OPEN3D_PIPE");
        qputenv("CHARONOS_OPEN3D_PIPE",QByteArray("charonos-open3d-test-")+QByteArray::number(QCoreApplication::applicationPid()));
        Open3DServer server; QVERIFY(server.listen());
        connect(&server,&Open3DServer::openRequested,&w,&MainWindow::openModel3DPath);
        std::atomic<int> sent{-1}, refused{-1};
        std::thread client([&]{
            refused=Open3DRelay::forward(QDir::temp().filePath("no-such-model.usda"))?1:0;  // the receiver only takes real 3D files
            sent=Open3DRelay::forward(usd)?1:0;
        });
        QTRY_VERIFY_WITH_TIMEOUT(sent>=0,10000);
        client.join();
        qputenv("CHARONOS_OPEN3D_PIPE",oldPipe);
        QCOMPARE(refused.load(),0); QCOMPARE(sent.load(),1);
        QTRY_VERIFY(w.isViewport3dActive());
        Viewport3DPanel* panel=w.viewport3d(); QVERIFY(panel);
        Viewport3DCanvas* canvas=panel->canvas();
        const Mesh3D& m=canvas->mesh();
        QVERIFY(m.hasRig()); QCOMPARE(m.animationFrameCount(),24); QCOMPARE(m.textureCount(),2);
        QCOMPARE(w.m_total3dFrames,24);
        QCOMPARE(m.animator->controllers.size(),qsizetype(1));
        // The timeline drives the animation (the ball rises from frame 1 to 12).
        const QVector3D ball0=m.vertices[m.animator->pieces[1].vertexStart];
        w.goToFrame(11); QCoreApplication::processEvents();
        QCOMPARE(canvas->animationFrame(),11);
        QVERIFY(m.vertices[m.animator->pieces[1].vertexStart].y()>ball0.y()+0.5f);
        w.goToFrame(0); QCoreApplication::processEvents();
        // Pose mode.
        auto* poseBtn=panel->findChild<QToolButton*>("Viewport3DPoseBtn"); QVERIFY(poseBtn); QVERIFY(poseBtn->isVisible());
        poseBtn->click(); QVERIFY(canvas->poseMode());
        auto* posePanel=panel->findChild<QWidget*>("Viewport3DPosePanel"); QVERIFY(posePanel); QTRY_VERIFY(posePanel->isVisible());
        QTest::qWait(50);
        bool vis=false; const QPointF jm=canvas->jointScreenPos(0,1,&vis); QVERIFY(vis);
        QCOMPARE(canvas->pickJoint(jm),qMakePair(0,1));
        const QPointF tipBefore=canvas->jointScreenPos(0,2);
        QVERIFY(tipBefore.y()<jm.y()-20);  // the arm points up on screen
        const QVector<QVector3D> verts0=m.vertices;
        // Drag a quarter turn clockwise around j_mid: the tip, above it, swings to its right.
        QTest::mousePress(canvas,Qt::LeftButton,{},jm.toPoint());
        QCOMPARE(canvas->selectedJointName(),QString("j_mid"));
        QTest::mouseMove(canvas,(jm+QPointF(0,-60)).toPoint());
        QTest::mouseMove(canvas,(jm+QPointF(42,-42)).toPoint());
        QTest::mouseMove(canvas,(jm+QPointF(60,0)).toPoint());
        QTest::mouseRelease(canvas,Qt::LeftButton,{},(jm+QPointF(60,0)).toPoint());
        const QPointF tipAfter=canvas->jointScreenPos(0,2);
        QVERIFY2(tipAfter.x()>jm.x()+20&&std::abs(tipAfter.y()-jm.y())<15,
                 qPrintable(QString("tip %1,%2 joint %3,%4").arg(tipAfter.x()).arg(tipAfter.y()).arg(jm.x()).arg(jm.y())));
        QVERIFY(m.vertices!=verts0);  // the skin follows
        QVERIFY(canvas->canUndoPose());
        QVERIFY(panel->grab().save(QApplication::applicationDirPath()+"/qa-maya-usd-pose.png"));
        // Ctrl+Z in the viewport undoes the drag; Ctrl+Y brings it back.
        canvas->setFocus();
        QTest::keyClick(canvas,Qt::Key_Z,Qt::ControlModifier);
        QVERIFY((canvas->jointScreenPos(0,2)-tipBefore).manhattanLength()<2);
        QTest::keyClick(canvas,Qt::Key_Y,Qt::ControlModifier);
        QVERIFY((canvas->jointScreenPos(0,2)-tipAfter).manhattanLength()<2);
        // Sliders set the selected joint's rotation; Reset All clears every joint.
        auto* sx=panel->findChild<QSlider*>("Viewport3DPoseSliderX"); QVERIFY(sx); QVERIFY(sx->isEnabled());
        sx->setValue(30);
        QVERIFY(std::abs(canvas->selectedJointEuler().x()-30.f)<0.6f);
        auto* resetAll=panel->findChild<QToolButton*>("Viewport3DPoseResetAll"); QVERIFY(resetAll);
        resetAll->click();
        QVERIFY(!m.animator->hasPose());
        QVERIFY((canvas->jointScreenPos(0,2)-tipBefore).manhattanLength()<2);
        // Leaving pose mode keeps plain clicks for annotations again.
        poseBtn->click(); QVERIFY(!canvas->poseMode()); QVERIFY(!posePanel->isVisible());
        w.m_dirty=false;
    }
    void animThumbsKeepCanvasShape() {
        // Easy 2D Animation: the frame previews (and layer thumbnails) have the canvas's own shape,
        // not always 16:9; the strip's cells keep one size so its layout and scrolling do not change.
        MainWindow w; w.resize(1400,900); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        const QList<QSize> canvases={{160,120},{90,120},{120,120},{192,108},{400,40}};
        for(const QSize& canvas:canvases) {
            w.createCanvas(QString("C%1x%2").arg(canvas.width()).arg(canvas.height()),canvas,4,24);
            QVERIFY(w.m_animDock);
            w.m_animDock->show(); QTest::qWait(30);
            for(bool bottom:{true,false}) {
                configureAnimList(w.m_animList,bottom);
                w.refreshAnimPanel(); QTest::qWait(30);
                const QSize box=bottom?QSize(layerui::kFrameThumbW,layerui::kFrameThumbH):QSize(layerui::kListThumbW,layerui::kListThumbH);
                QCOMPARE(w.m_animList->count(),5);  // 4 frames + the "+" tile
                for(int row:{0,4}) {
                    const QImage img=w.m_animList->item(row)->data(RoleFrameImage).value<QImage>();
                    const QString what=QString("%1x%2 %3 row %4: %5x%6").arg(canvas.width()).arg(canvas.height())
                        .arg(bottom?"strip":"list").arg(row).arg(img.width()).arg(img.height());
                    QVERIFY2(img.width()<=box.width()&&img.height()<=box.height(),qPrintable(what));
                    QVERIFY2(img.width()==box.width()||img.height()==box.height(),qPrintable(what));  // fills the box one way
                    const double want=double(canvas.width())/canvas.height(), got=double(img.width())/img.height();
                    QVERIFY2(std::abs(got-want)/want<0.08||std::min(img.width(),img.height())<=5,qPrintable(what));
                    QCOMPARE(w.m_animList->item(row)->sizeHint(),bottom?QSize(layerui::kItemW,layerui::kItemH):QSize(layerui::kListRowW,layerui::kListRowH));
                }
                if(bottom&&canvas==QSize(90,120)) {
                    // Painted: the canvas colour stops at the portrait slide's edge, the box beside it is the strip.
                    w.m_animList->clearSelection(); w.m_animList->setCurrentRow(-1);
                    QTest::qWait(30);
                    const QImage shot=w.m_animList->viewport()->grab().toImage();
                    const QRect cell=w.m_animList->visualRect(w.m_animList->model()->index(1,0));
                    const qreal dpr=shot.devicePixelRatio();
                    const QRect box(cell.left()+(cell.width()-layerui::kFrameThumbW)/2,cell.top()+6,layerui::kFrameThumbW,layerui::kFrameThumbH);
                    auto at=[&](QPoint pt){ return shot.pixelColor(int(pt.x()*dpr),int(pt.y()*dpr)); };
                    QCOMPARE(at(box.center()),QColor(Qt::white));
                    QVERIFY2(at(QPoint(box.left()+4,box.center().y()))!=QColor(Qt::white),qPrintable(at(QPoint(box.left()+4,box.center().y())).name()));
                    QVERIFY(shot.save(QApplication::applicationDirPath()+"/qa-anim-thumbs-portrait.png"));
                }
                // A drawn edit re-renders in the same shape.
                const QSize before=w.m_animList->item(0)->data(RoleFrameImage).value<QImage>().size();
                w.updateAnimThumbs(0);
                QCOMPARE(w.m_animList->item(0)->data(RoleFrameImage).value<QImage>().size(),before);
            }
            configureAnimList(w.m_animList,true);
            // Layer thumbnails: the canvas's shape too.
            w.refreshLayerPanel(); QTest::qWait(30);
            QVERIFY(w.m_layerList->count()>0);
            const QImage lt=w.m_layerList->item(0)->data(Qt::UserRole+1).value<QImage>();
            if(!lt.isNull()) {
                const double want=double(canvas.width())/canvas.height(), got=double(lt.width())/lt.height();
                QVERIFY2(std::abs(got-want)/want<0.1||std::min(lt.width(),lt.height())<=5,
                         qPrintable(QString("layer thumb %1x%2 for %3x%4").arg(lt.width()).arg(lt.height()).arg(canvas.width()).arg(canvas.height())));
                QVERIFY(lt.width()<=layerui::kThumbW&&lt.height()<=layerui::kThumbH);
            }
        }
        w.m_dirty=false;
    }
    void inOutPointsAreUndoable() {
        MainWindow w; w.resize(1400,900); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Loop",{160,90},48,24);
        w.setSolo(QString());
        using LS=MainWindow::LoopState;
        auto is=[&](bool on,int64_t in,int64_t out){ const LS s=w.loopState(); return s.on==on&&s.in==in&&s.out==out; };
        QVERIFY(is(false,0,0));
        w.goToFrame(5); w.setLoopIn(); QVERIFY(is(true,5,47)); QVERIFY(w.m_loopBtn->isChecked());
        w.goToFrame(20); w.setLoopOut(); QVERIFY(is(true,5,20));
        QCOMPARE(w.m_project.timeline.loopIn,5); QCOMPARE(w.m_project.timeline.loopOut,20);
        w.undo(); QVERIFY(is(true,5,47));
        w.undo(); QVERIFY(is(false,0,0)); QVERIFY(!w.m_loopBtn->isChecked());
        w.redo(); w.redo(); QVERIFY(is(true,5,20));
        w.toggleLoop(); QVERIFY(is(false,5,20)); w.undo(); QVERIFY(is(true,5,20));
        w.clearLoop(); QVERIFY(is(false,0,0)); w.undo(); QVERIFY(is(true,5,20));
        // Same In / Out again: no extra step.
        const auto steps=w.m_undo.size(); w.goToFrame(20); w.setLoopOut(); QCOMPARE(w.m_undo.size(),steps);
        // Mixed with a clip edit: each undo takes back its own step; clip undo leaves the loop alone.
        w.goToFrame(30); w.m_splitAction->trigger(); QCOMPARE(w.m_project.timeline.clips.size(),2);
        w.goToFrame(10); w.setLoopIn(); QVERIFY(is(true,10,20));
        w.undo(); QVERIFY(is(true,5,20)); QCOMPARE(w.m_project.timeline.clips.size(),2);
        w.undo(); QCOMPARE(w.m_project.timeline.clips.size(),1); QVERIFY(is(true,5,20));
        // Mark Clip (X) is one step too.
        w.goToFrame(0); w.markClip(); QVERIFY(is(true,0,47)); w.undo(); QVERIFY(is(true,5,20));
        // A source viewed on its own has its own In / Out, undoable while it is the one viewed.
        const QString src=w.m_project.timeline.clips.first().sourceId;
        w.setSolo(src); QVERIFY(is(false,0,0));
        w.goToFrame(3); w.setLoopIn(); QVERIFY(is(true,3,47));
        QCOMPARE(w.m_project.timeline.loopIn,5);  // the timeline's stays
        w.undo(); QVERIFY(is(false,0,0));
        w.redo(); QVERIFY(is(true,3,47));
        w.setSolo(QString()); QVERIFY(is(true,5,20));
        w.m_dirty=false;
    }
    void onionMenuCheckAndTimelineSplitMenu() {
        MainWindow w; w.resize(1400,900); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Shot A",{160,90},48,24);
        w.setSolo(QString());
        QVERIFY(w.m_onionAction); QVERIFY(w.m_onionAction->isCheckable());
        w.setOnion(true); QVERIFY(w.m_onionAction->isChecked()); QVERIFY(w.m_onionBtn->isChecked());
        w.m_onionAction->trigger(); QVERIFY(!w.m_onion); QVERIFY(!w.m_onionAction->isChecked()); QVERIFY(!w.m_onionBtn->isChecked());
        w.m_onionBtn->click(); QVERIFY(w.m_onion); QVERIFY(w.m_onionAction->isChecked());
        w.setOnion(false);
        QVERIFY(w.m_splitAction);
        QCOMPARE(w.m_splitAction->shortcut(),QKeySequence(Qt::CTRL|Qt::Key_B));
        auto popupHasSplit=[&](auto open) {
            bool found=false;
            QTimer::singleShot(80,[&] {
                if (QWidget* pop=QApplication::activePopupWidget()) { found=pop->actions().contains(w.m_splitAction); pop->close(); }
            });
            open();
            return found;
        };
        QVERIFY(popupHasSplit([&] { w.showTimelineMenu(10,w.mapToGlobal(QPoint(80,80))); }));         // ruler / scrub bar
        QVERIFY(popupHasSplit([&] { w.showClipMenu(QString(),10,w.mapToGlobal(QPoint(80,80))); }));   // empty timeline area
        QCOMPARE(w.m_project.timeline.clips.size(),1);
        w.goToFrame(20); w.m_splitAction->trigger();
        QCOMPARE(w.m_project.timeline.clips.size(),2);
        w.m_dirty=false;
    }
    // 1.2.9: clip adjustments (fx) - stack model, save / load, viewer (GPU) = export (CPU) maths,
    // opacity, bypass, and the Clip Properties editor (live preview, one undo step, cancel).
    void clipAdjustmentStack() {
        // Model: round trip, unknown kinds kept, values bounded.
        AdjustStack s;
        Adjustment bc=adjust::make(Adjustment::Kind::BrightnessContrast); bc.p[0]=.1; bc.p[1]=.3;
        Adjustment sat=adjust::make(Adjustment::Kind::Saturation); sat.p[0]=.5; sat.amount=.8;
        Adjustment ex=adjust::make(Adjustment::Kind::Exposure); ex.p[0]=-.5;
        Adjustment off=adjust::make(Adjustment::Kind::Saturation); off.p[0]=-1; off.enabled=false;
        s.items={bc,sat,ex,off};
        QJsonObject json=adjust::toJson(s);
        QJsonArray stack=json.value("stack").toArray(); stack.append(QJsonObject{{"kind","curves"},{"id","future"},{"points",3}}); json["stack"]=stack;
        AdjustStack back=adjust::fromJson(json);
        QCOMPARE(back.items.size(),5); QCOMPARE(back.items[4].kind,Adjustment::Kind::Unknown);
        QCOMPARE(adjust::toJson(back).value("stack").toArray().at(4).toObject().value("kind").toString(),QString("curves"));
        back.items.removeLast(); QCOMPARE(back,s);
        QCOMPARE(adjust::fromJson(QJsonObject{{"stack",QJsonArray{QJsonObject{{"kind","exposure"},{"stops",99}}}}}).items[0].p[0],4.0);
        QCOMPARE(adjust::shaderSlots(s).size(),3);                          // the switched-off one is not drawn

        MainWindow w; w.resize(1000,700); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        const QColor bg(100,150,200);
        w.createCanvas("Fx",{160,90},24,24,bg);
        w.setSolo(QString()); w.goToFrame(3);
        QCOMPARE(w.m_project.timeline.clips.size(),1);
        TimelineClip& clip=w.m_project.timeline.clips[0];
        const QString uid=clip.uid, sid=clip.sourceId;
        clip.adjust=s; w.m_layersKey.clear(); w.goToFrame(3);
        QCOMPARE(w.m_view->m_aAdjust,s);
        const QColor want=QColor::fromRgb(adjust::applyRgb(adjust::shaderSlots(s),bg.rgb()));
        QVERIFY(want!=bg);
        const bool gl=w.m_view->context() && w.m_view->context()->isValid();
        if (gl) {
            QTest::qWait(50);
            const QColor got=viewPixel(*w.m_view,{80,45});
            QVERIFY2(near(got,want,3),qPrintable(QString("viewer %1 cpu %2").arg(got.name(),want.name())));
            s.bypass=true; clip.adjust=s; w.m_layersKey.clear(); w.goToFrame(3); QTest::qWait(50);
            QVERIFY2(near(viewPixel(*w.m_view,{80,45}),bg,2),"bypass shows the original");
            s.bypass=false;
            // An opacity adjustment composites like the clip's own opacity.
            AdjustStack half; Adjustment op=adjust::make(Adjustment::Kind::Opacity); op.p[0]=.5; half.items={op};
            clip.adjust=half; w.m_layersKey.clear(); w.goToFrame(3); QTest::qWait(50);
            const QColor viaFx=viewPixel(*w.m_view,{80,45});
            clip.adjust={}; clip.opacity=.5; w.m_layersKey.clear(); w.goToFrame(3); QTest::qWait(50);
            QVERIFY(near(viaFx,viewPixel(*w.m_view,{80,45}),2)); QVERIFY(!near(viaFx,bg,10));
            clip.opacity=1;
            QVERIFY(w.m_view->grabFramebuffer().save(QApplication::applicationDirPath()+"/qa-clip-fx.png"));
        }
        // Export (CPU) gives the same colour.
        {
            clip.adjust=s;
            ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=3; job.last=3; job.fps=24;
            job.format=ExportJob::Format::PngSequence; job.output=temp.filePath("fx/frame");
            job.timeline=true; job.canvas=w.canvasSize();
            ExportJob::Layer l; l.sourceId=sid; l.local=3; l.rect=QRectF(QPointF(0,0),QSizeF(job.canvas)); l.adjust=s; l.primary=true;
            job.layers={{l}};
            std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString exportError;
            QVERIFY2(runExport(job,done,cancel,&exportError),qPrintable(exportError));
            const QImage out(temp.filePath("fx/frame_0000.png")); QVERIFY(!out.isNull());
            QVERIFY2(near(out.pixelColor(out.width()/2,out.height()/2),want,2),qPrintable(out.pixelColor(out.width()/2,out.height()/2).name()));
        }
        // Saved with the project.
        const QString path=temp.filePath("fx.frvm"); QString error; QVERIFY2(w.m_project.save(path,&error),qPrintable(error));
        { Project loaded; QVERIFY(loaded.load(path,&error)); QCOMPARE(loaded.timeline.clips.size(),1); QCOMPARE(loaded.timeline.clips[0].adjust,s); }
        // Clip Properties: + fx previews at once; Cancel puts the old stack back.
        clip.adjust={}; w.m_layersKey.clear(); w.goToFrame(3);
        auto inDialog=[&](auto body) {
            bool ran=false;
            QTimer::singleShot(100,[&] {
                QDialog* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());
                AdjustEditor* fx=d ? d->findChild<AdjustEditor*>() : nullptr;
                if (fx) { body(*d,*fx); ran=true; }
                if (d && d->isVisible()) d->reject();
            });
            w.showClipProperties(uid);
            return ran;
        };
        bool previewed=false;
        QVERIFY(inDialog([&](QDialog& d,AdjustEditor& fx) {
            fx.add(Adjustment::Kind::Saturation);
            previewed=w.m_view->m_aAdjust.items.size()==1;
            d.reject();
        }));
        QVERIFY(previewed);
        QVERIFY(w.m_project.timeline.clip(uid)->adjust.isEmpty()); QVERIFY(w.m_view->m_aAdjust.isEmpty());
        // OK commits one undo step.
        const int undos=int(w.m_undo.size());
        QVERIFY(inDialog([&](QDialog& d,AdjustEditor& fx) {
            fx.add(Adjustment::Kind::BrightnessContrast);
            QSlider* b=fx.findChild<QSlider*>("AdjustParam0"); if (b) b->setValue(25);
            fx.add(Adjustment::Kind::Exposure);
            QTest::qWait(80);
            QVERIFY(fx.findChild<QWidget*>("AdjustRow1") && fx.findChild<QWidget*>("AdjustRow1")->isVisible());
            QVERIFY(d.grab().save(QApplication::applicationDirPath()+"/qa-clip-fx-editor.png"));
            fx.findChildren<QToolButton*>("AdjustRemove").last()->click();
            QTest::qWait(30);
            d.accept();
        }));
        QCOMPARE(int(w.m_undo.size()),undos+1);
        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items.size(),1);
        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items[0].p[0],.25);
        QCOMPARE(w.m_view->m_aAdjust,w.m_project.timeline.clip(uid)->adjust);
        w.undo(); QVERIFY(w.m_project.timeline.clip(uid)->adjust.isEmpty());
        w.redo(); QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items.size(),1);
        w.m_dirty=false;
    }
    // 1.2.9 (fx stage 2): clip menu (add / bypass / copy / paste / remove), the timeline "fx" chip,
    // and MCP timeline set / list with `adjust`.
    void clipAdjustmentMenuChipAndMcp() {
        MainWindow w; w.resize(1300,850); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("FxA",{160,90},24,24,QColor(100,150,200));
        w.createCanvas("FxB",{160,90},24,24,QColor(200,120,80));
        w.setSolo(QString()); w.refreshTimelineEditor(true);
        QCOMPARE(w.m_project.timeline.clips.size(),2);
        const QString a=w.m_project.timeline.clips[0].uid, b=w.m_project.timeline.clips[1].uid;
        auto clipMenu=[&](const QString& uid, const char* action) {
            bool done=false;
            w.m_editor->setSelectedClips({uid});
            QTimer::singleShot(80,[&] {
                if (QWidget* pop=QApplication::activePopupWidget()) {
                    if (QAction* act=pop->findChild<QAction*>(action); act && act->isEnabled()) { act->trigger(); done=true; }
                    pop->close();
                }
            });
            w.showClipMenu(uid,0,w.mapToGlobal(QPoint(100,100)));
            QTest::qWait(20);
            return done;
        };
        // Add from the menu, then copy A's stack and paste it on B.
        QVERIFY(!clipMenu(a,"ClipFxCopy"));                                     // nothing to copy yet
        { bool added=false;
          w.m_editor->setSelectedClips({a});
          QTimer::singleShot(80,[&] {
              if (QWidget* pop=QApplication::activePopupWidget()) {
                  if (QMenu* fx=pop->findChild<QMenu*>("ClipFxMenu"))
                      for (QAction* sub : fx->actions()) if (sub->menu()) { sub->menu()->actions().first()->trigger(); added=true; break; }
                  pop->close();
              }
          });
          w.showClipMenu(a,0,w.mapToGlobal(QPoint(100,100))); QTest::qWait(20);
          QVERIFY(added); }
        QCOMPARE(w.m_project.timeline.clip(a)->adjust.items.size(),1);
        QCOMPARE(w.m_project.timeline.clip(a)->adjust.items[0].kind,Adjustment::Kind::BrightnessContrast);
        w.m_project.timeline.clip(a)->adjust.items[0].p[0]=.2;
        QVERIFY(clipMenu(a,"ClipFxCopy"));
        QVERIFY(clipMenu(b,"ClipFxPaste"));
        QCOMPARE(w.m_project.timeline.clip(b)->adjust,w.m_project.timeline.clip(a)->adjust);
        // Bypass is one undo step and keeps the stack.
        QVERIFY(clipMenu(b,"ClipFxBypass"));
        QVERIFY(w.m_project.timeline.clip(b)->adjust.bypass); QCOMPARE(w.m_project.timeline.clip(b)->adjust.items.size(),1);
        w.undo(); QVERIFY(!w.m_project.timeline.clip(b)->adjust.bypass);
        QVERIFY(clipMenu(b,"ClipFxClear")); QVERIFY(w.m_project.timeline.clip(b)->adjust.isEmpty());
        // The timeline shows an "fx" chip on A (bright) and none on B.
        w.m_project.timeline.clip(b)->adjust.bypass=false;
        w.refreshTimelineEditor(true);
        w.m_editor->resize(1200,260); if (w.m_editor->layout()) w.m_editor->layout()->activate();
        w.m_editor->canvas()->resize(1200,200); w.m_editor->zoomToFit(); QTest::qWait(30);
        const QImage tl=w.m_editor->grab().toImage();
        QVERIFY(tl.save(QApplication::applicationDirPath()+"/qa-timeline-fx-chip.png"));
        // MCP: set / list / errors.
        QString error;
        w.runTool("timeline",{{"action","set"},{"clip_uid",b},{"adjust",QJsonObject{{"stack",QJsonArray{
            QJsonObject{{"kind","saturation"},{"saturation",-1}},QJsonObject{{"kind","opacity"},{"opacity",.5},{"amount",.5}}}}}}},&error);
        QVERIFY2(error.isEmpty(),qPrintable(error));
        QCOMPARE(w.m_project.timeline.clip(b)->adjust.items.size(),2);
        QCOMPARE(adjust::opacityFactor(w.m_project.timeline.clip(b)->adjust),.75);
        const QJsonObject list=w.runTool("timeline",{{"action","list"}},&error).toObject(); QVERIFY(error.isEmpty());
        bool listed=false;
        for (const QJsonValue& v : list.value("clips").toArray())
            if (v.toObject().value("clip_uid").toString()==b)
                listed=v.toObject().value("adjust").toObject().value("stack").toArray().size()==2;
        QVERIFY(listed);
        w.runTool("timeline",{{"action","set"},{"clip_uid",b},{"adjust_bypass",true}},&error); QVERIFY(error.isEmpty());
        QVERIFY(w.m_project.timeline.clip(b)->adjust.bypass);
        w.runTool("timeline",{{"action","set"},{"clip_uid",b},{"adjust",QJsonObject{{"stack",QJsonArray{QJsonObject{{"kind","sharpen"}}}}}}},&error);
        QVERIFY(error.contains("sharpen"));
        QCOMPARE(w.m_project.timeline.clip(b)->adjust.items.size(),2);   // refused, unchanged
        error.clear();
        w.runTool("timeline",{{"action","set"},{"clip_uid",b},{"adjust",QJsonObject{}}},&error); QVERIFY(error.isEmpty());
        QVERIFY(w.m_project.timeline.clip(b)->adjust.isEmpty());
        w.m_dirty=false;
    }
    // 1.2.9: TIFF / WebP / TGA need the Qt Image Formats plugins (shipped by package.ps1): import of
    // each, and TIFF sequence export.
    void imageFormatsTiffWebpTga() {
        QImage img(32,18,QImage::Format_RGB32); img.fill(QColor(30,160,90));
        img.setPixelColor(31,17,QColor(250,10,10));  // not one flat colour
        MainWindow w; w.resize(1000,700); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        for (const QByteArray fmt : {QByteArray("tif"),QByteArray("webp"),QByteArray("tga")}) {
            const QString path=temp.filePath("fmt."+QString::fromLatin1(fmt));
            if (fmt=="tga") {  // Qt reads TGA but cannot write it: an uncompressed 24-bit one by hand
                QByteArray tga(18,0); tga[2]=2; tga[12]=char(img.width()); tga[14]=char(img.height()); tga[16]=24; tga[17]=0x20;
                for (int y=0;y<img.height();++y) for (int x=0;x<img.width();++x) {
                    const QColor c=img.pixelColor(x,y); tga.append(char(c.blue())); tga.append(char(c.green())); tga.append(char(c.red()));
                }
                tga.append(QByteArray(8,0)); tga.append("TRUEVISION-XFILE."); tga.append(char(0));  // TGA 2.0 footer
                QFile f(path); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(tga); f.close();
            } else {
                QImageWriter writer(path,fmt); writer.setQuality(100);
                QVERIFY2(writer.write(img),qPrintable(fmt+": "+writer.errorString()));
            }
            QImageReader reader(path); const QImage back=reader.read();
            QVERIFY2(!back.isNull(),qPrintable(fmt+": "+reader.errorString()+QString(" (%1 bytes, format '%2')").arg(QFileInfo(path).size()).arg(QString::fromLatin1(reader.format()))));
            QCOMPARE(back.size(),img.size());
            QVERIFY(near(back.pixelColor(5,5),QColor(30,160,90),4));
            QVERIFY(ImageSequenceSource::isImageFile(path));
            const int before=int(w.m_project.sources.size());
            QTimer::singleShot(1500,[] { if (QWidget* m=QApplication::activeModalWidget()) m->close(); });  // a "Can't Open" box would fail below
            w.importPaths({path});
            QCOMPARE(int(w.m_project.sources.size()),before+1);
        }
        // TIFF image-sequence export.
        w.setSolo(QString()); w.goToFrame(0);
        ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=0; job.last=0; job.fps=24;
        job.format=ExportJob::Format::TiffSequence; job.output=temp.filePath("tifseq/frame");
        std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString exportError;
        QVERIFY2(runExport(job,done,cancel,&exportError),qPrintable(exportError));
        QVERIFY(!QImage(temp.filePath("tifseq/frame_0000.tif")).isNull());
        w.m_dirty=false;
    }
    // 1.2.9 (fx stage 4): the fx menu right of Video, a source's own fx (every clip of it, the source
    // alone, undo, saved, dock, MCP) and the layer styles (drop shadow, outer glow, stroke).
    void fxMenuSourceAdjustmentsAndLayerStyles() {
        // Model: styles keep their colour, never change pixels, draw shadow < glow < stroke.
        Adjustment sh=adjust::make(Adjustment::Kind::DropShadow); sh.color=QColor(10,20,30);
        Adjustment st=adjust::make(Adjustment::Kind::Stroke); st.p[0]=6; st.color=QColor(255,0,0);
        Adjustment gw=adjust::make(Adjustment::Kind::OuterGlow);
        AdjustStack styles; styles.items={st,gw,sh};
        QCOMPARE(adjust::fromJson(adjust::toJson(styles)),styles);
        QVERIFY(adjust::shaderSlots(styles).isEmpty());
        QCOMPARE(adjust::styles(styles).size(),3);
        QCOMPARE(adjust::styles(styles)[0].kind,Adjustment::Kind::DropShadow);
        QCOMPARE(adjust::styles(styles)[2].kind,Adjustment::Kind::Stroke);
        { const float p[4]={6,0,0,0};
          QCOMPARE(adjust::styleCoverage(12,p,0,0,50,50,50,50,20,20),0.f);   // inside: the picture covers it
          QCOMPARE(adjust::styleCoverage(12,p,0,0,73,50,50,50,20,20),1.f);   // 3 px out: stroke
          QCOMPARE(adjust::styleCoverage(12,p,0,0,80,50,50,50,20,20),0.f); } // 10 px out: nothing
        { AdjustStack a; a.items={adjust::make(Adjustment::Kind::Invert)};
          AdjustStack b; b.items={adjust::make(Adjustment::Kind::Grayscale)};
          QCOMPARE(adjust::combined(a,b).items.size(),2); QCOMPARE(adjust::combined(a,b).items[0].kind,Adjustment::Kind::Invert);
          a.bypass=true; QCOMPARE(adjust::combined(a,b).items.size(),1); }

        MainWindow w; w.resize(1300,850); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        // The menu bar: fx sits right of Video.
        QStringList titles; for (QAction* a : w.menuBar()->actions()) titles<<a->text();
        const int video=int(titles.indexOf(Lang::translate("Video","비디오")));
        QVERIFY2(video>=0 && titles.value(video+1)=="fx",qPrintable(titles.join(" | ")));
        const QColor bg(100,150,200);
        w.createCanvas("SrcFx",{160,90},24,24,bg);
        w.setSolo(QString()); w.goToFrame(3);
        QCOMPARE(w.m_project.timeline.clips.size(),1);
        const QString uid=w.m_project.timeline.clips[0].uid, sid=w.m_project.timeline.clips[0].sourceId;
        QMenu* fxTop=w.findChild<QMenu*>("FxMenu"); QVERIFY(fxTop);
        auto trigger=[&](const char* sub, const char* addMenu, Adjustment::Kind k) {
            w.buildFxTopMenu(fxTop);
            QMenu* m=fxTop->findChild<QMenu*>(sub); if (!m || !m->isEnabled()) return false;
            QMenu* add=m->findChild<QMenu*>(addMenu); if (!add) return false;
            for (QAction* a : add->actions()) if (a->text()==AdjustEditor::kindName(k)) { a->trigger(); return true; }
            return false;
        };
        // Source fx from the fx menu: one undo step; the clip (timeline) shows it, the clip's own stack stays empty.
        const int undos=int(w.m_undo.size());
        QVERIFY(trigger("FxMenuSource","SourceFxAdd",Adjustment::Kind::Invert));
        QCOMPARE(int(w.m_undo.size()),undos+1);
        QCOMPARE(w.m_project.find(sid)->adjust.items.size(),1);
        QVERIFY(w.m_project.timeline.clip(uid)->adjust.isEmpty());
        QCOMPARE(w.m_view->m_aAdjust.items.size(),1);
        // Clip fx go after the source's.
        QVERIFY(trigger("FxMenuClip","ClipFxAdd",Adjustment::Kind::Exposure));
        w.m_project.timeline.clip(uid)->adjust.items[0].p[0]=.5; w.m_layersKey.clear(); w.goToFrame(3);
        QCOMPARE(w.m_view->m_aAdjust.items.size(),2);
        QCOMPARE(w.m_view->m_aAdjust.items[0].kind,Adjustment::Kind::Invert);
        const AdjustStack both=w.fxAt(w.m_project.timeline.clip(uid),sid,3);
        const QColor want=QColor::fromRgb(adjust::applyRgb(adjust::shaderSlots(both),bg.rgb()));
        QVERIFY(want!=bg);
        const bool gl=w.m_view->context() && w.m_view->context()->isValid();
        if (gl) { QTest::qWait(50); const QColor got=viewPixel(*w.m_view,{80,45});
                  QVERIFY2(near(got,want,3),qPrintable(QString("viewer %1 cpu %2").arg(got.name(),want.name()))); }
        auto exportAt=[&](const QString& name, const QRectF& rect) {
            ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=3; job.last=3; job.fps=24;
            job.format=ExportJob::Format::PngSequence; job.output=temp.filePath(name+"/frame");
            job.timeline=true; job.canvas=w.canvasSize();
            ExportJob::Layer l; l.sourceId=sid; l.local=3; l.rect=rect; l.adjust=w.fxAt(w.m_project.timeline.clip(uid),sid,3); l.primary=true;
            job.layers={{l}};
            std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString exportError;
            if (!runExport(job,done,cancel,&exportError)) qWarning()<<exportError;
            return QImage(temp.filePath(name+"/frame_0000.png"));
        };
        { const QImage out=exportAt("srcfx",QRectF(0,0,160,90)); QVERIFY(!out.isNull());
          QVERIFY2(near(out.pixelColor(80,45),want,2),qPrintable(out.pixelColor(80,45).name())); }
        // Saved with the source.
        { const QString path=temp.filePath("srcfx.frvm"); QString error; QVERIFY2(w.m_project.save(path,&error),qPrintable(error));
          Project loaded; QVERIFY(loaded.load(path,&error)); QVERIFY(loaded.find(sid)); QCOMPARE(loaded.find(sid)->adjust,w.m_project.find(sid)->adjust); }
        // Undo takes the clip's then the source's back; redo brings the source's.
        w.undo(); QVERIFY(w.m_project.timeline.clip(uid)->adjust.isEmpty()); QCOMPARE(w.m_project.find(sid)->adjust.items.size(),1);
        w.undo(); QVERIFY(w.m_project.find(sid)->adjust.isEmpty()); QVERIFY(w.m_view->m_aAdjust.isEmpty());
        w.redo(); QCOMPARE(w.m_project.find(sid)->adjust.items.size(),1); QCOMPARE(w.m_view->m_aAdjust.items.size(),1);
        // The source viewed alone shows its own fx.
        w.setSolo(sid); w.goToFrame(3); QCOMPARE(w.m_view->m_aAdjust.items.size(),1);
        w.setSolo(QString()); w.goToFrame(3);
        // Dock, Source target: edits the source's stack, one undo step after the pause.
        w.setPanelVisible(w.m_fxDock,true); QTest::qWait(30);
        w.m_fxTargetBox->setCurrentIndex(1); w.refreshFxPanel();
        QCOMPARE(w.m_fxSourceId,sid); QCOMPARE(w.m_fxEditor->stack(),w.m_project.find(sid)->adjust);
        const int undos2=int(w.m_undo.size());
        w.m_fxEditor->add(Adjustment::Kind::Saturation);
        QCOMPARE(w.m_project.find(sid)->adjust.items.size(),2);
        w.flushFxEdit(); QCOMPARE(int(w.m_undo.size()),undos2+1);
        w.undo(); QCOMPARE(w.m_project.find(sid)->adjust.items.size(),1);
        w.m_fxTargetBox->setCurrentIndex(0);
        // Source menu in the project tree.
        { QMenu m; w.addSourceActions(m,sid,-1); QMenu* fx=m.findChild<QMenu*>("SourceFxMenu"); QVERIFY(fx && fx->isEnabled());
          QVERIFY(fx->findChild<QAction*>("SourceFxBypass")); }
        // MCP.
        QString error;
        w.runTool("set_source_adjust",{{"source_id",sid},{"adjust",QJsonObject{{"stack",QJsonArray{QJsonObject{{"kind","grayscale"}}}}}}},&error);
        QVERIFY2(error.isEmpty(),qPrintable(error));
        QCOMPARE(w.m_project.find(sid)->adjust.items.size(),1); QCOMPARE(w.m_project.find(sid)->adjust.items[0].kind,Adjustment::Kind::Grayscale);
        w.runTool("set_source_adjust",{{"source_id",sid},{"adjust",QJsonObject{{"stack",QJsonArray{QJsonObject{{"kind","blur"}}}}}}},&error);
        QVERIFY(error.contains("blur")); error.clear();
        w.runTool("set_source_adjust",{{"source_id",sid},{"adjust",QJsonObject{}}},&error); QVERIFY(error.isEmpty());
        QVERIFY(w.m_project.find(sid)->adjust.isEmpty());

        // Layer styles around a picture-in-picture clip: viewer and export agree on the stroke.
        TimelineClip* c=w.m_project.timeline.clip(uid);
        c->adjust={}; c->scale=.5; w.m_layersKey.clear(); w.goToFrame(3);
        const QRectF rect=w.placementFor(*c,QSize(160,90),w.canvasSize());
        QCOMPARE(rect,QRectF(40,22.5,80,45));
        QColor shadowBefore;
        if (gl) { QTest::qWait(50); shadowBefore=viewPixel(*w.m_view,{110,78}); }
        AdjustStack styled; Adjustment red=adjust::make(Adjustment::Kind::Stroke); red.p[0]=6; red.color=QColor(255,0,0);
        Adjustment light=adjust::make(Adjustment::Kind::DropShadow); light.color=QColor(255,255,255); light.amount=1;  // shows on a dark background
        styled.items={light,red};
        c->adjust=styled; w.m_layersKey.clear(); w.goToFrame(3);
        if (gl) {
            QTest::qWait(50);
            const QColor stroke=viewPixel(*w.m_view,{123,45});
            QVERIFY2(near(stroke,QColor(255,0,0),3),qPrintable(stroke.name()));
            QVERIFY2(near(viewPixel(*w.m_view,{80,45}),bg,2),"the picture covers its styles");
            const QColor shadow=viewPixel(*w.m_view,{110,78});
            QVERIFY2(shadow.lightness()>shadowBefore.lightness()+100,qPrintable(QString("%1 vs %2").arg(shadow.name(),shadowBefore.name())));
            QVERIFY(w.m_view->grabFramebuffer().save(QApplication::applicationDirPath()+"/qa-fx-styles.png"));
        }
        { const QImage out=exportAt("styles",rect); QVERIFY(!out.isNull());
          QVERIFY2(near(out.pixelColor(123,45),QColor(255,0,0),3),qPrintable(out.pixelColor(123,45).name()));
          QVERIFY(near(out.pixelColor(80,45),bg,2));
          QVERIFY2(out.pixelColor(110,78).lightness()>150,qPrintable(out.pixelColor(110,78).name()));
          QVERIFY(out.save(QApplication::applicationDirPath()+"/qa-fx-styles-export.png")); }
        w.m_dirty=false;
    }
    // 1.2.9 (fx stage 3): Levels / Gamma / Hue / Color Balance / Invert / Grayscale (viewer = CPU),
    // amount keyframes, presets, and the Adjustments dock (live edit, one undo step after a pause).
    void clipAdjustmentKindsKeysPresetsDock() {
        auto one=[](Adjustment::Kind k, std::array<double,4> p={0,0,0,0}, bool useP=false) {
            Adjustment a=adjust::make(k); if (useP) a.p=p; AdjustStack s; s.items={a}; return s; };
        auto cpu=[](const AdjustStack& s, QColor c) { return QColor::fromRgb(adjust::applyRgb(adjust::shaderSlots(adjust::at(s,0)),c.rgb())); };
        const QColor bg(200,120,60);
        // CPU maths.
        QCOMPARE(cpu(one(Adjustment::Kind::Invert),bg),QColor(55,135,195));
        { const QColor g=cpu(one(Adjustment::Kind::Grayscale),bg); QCOMPARE(g.red(),g.green()); QCOMPARE(g.green(),g.blue()); }
        QCOMPARE(cpu(one(Adjustment::Kind::Hue,{120,0,0,0},true),QColor(255,0,0)),QColor(0,255,0));
        QCOMPARE(cpu(one(Adjustment::Kind::Levels,{0.2,0.8,0,1},true),QColor(51,128,204)),QColor(0,128,255));
        QCOMPARE(cpu(one(Adjustment::Kind::ColorBalance,{0.5,-0.5,0,0},true),QColor(100,100,100)),QColor(150,50,100));
        QCOMPARE(cpu(one(Adjustment::Kind::Gamma,{2,0,0,0},true),QColor(64,64,64)).red(),128);
        // Every kind round-trips by name.
        for (Adjustment::Kind k : adjust::kinds()) {
            const AdjustStack s=one(k); QCOMPARE(adjust::fromJson(adjust::toJson(s)),s);
            QCOMPARE(adjust::kindOf(adjust::kindKey(k)),k);
        }
        // Keys: linear between, held outside, saved.
        AdjustStack keyed=one(Adjustment::Kind::Invert);
        keyed.items[0].amountKeys={{10,0.0},{20,1.0}};
        QCOMPARE(adjust::amountAt(keyed.items[0],5),0.0); QCOMPARE(adjust::amountAt(keyed.items[0],15),0.5);
        QCOMPARE(adjust::amountAt(keyed.items[0],99),1.0);
        QCOMPARE(adjust::fromJson(adjust::toJson(keyed)),keyed);
        QCOMPARE(adjust::at(keyed,15).items[0].amount,0.5); QVERIFY(adjust::at(keyed,15).items[0].amountKeys.empty());

        MainWindow w; w.resize(1300,850); onLastScreen(w); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Kinds",{160,90},30,24,bg);
        w.setSolo(QString()); w.refreshTimelineEditor(true);
        const QString uid=w.m_project.timeline.clips[0].uid;
        auto setClip=[&](const AdjustStack& s, int frame) {
            w.m_project.timeline.clip(uid)->adjust=s; w.m_layersKey.clear(); w.goToFrame(frame); QTest::qWait(40); };
        const bool gl=w.m_view->context() && w.m_view->context()->isValid();
        if (gl) {
            const QVector<AdjustStack> cases={ one(Adjustment::Kind::Levels,{0.1,0.9,0.05,0.95},true), one(Adjustment::Kind::Gamma,{1.8,0,0,0},true),
                one(Adjustment::Kind::Hue,{75,0,0,0},true), one(Adjustment::Kind::ColorBalance,{-0.3,0.2,0.4,0},true),
                one(Adjustment::Kind::Invert), one(Adjustment::Kind::Grayscale) };
            for (const AdjustStack& s : cases) {
                setClip(s,3);
                const QColor got=viewPixel(*w.m_view,{80,45}), want=cpu(s,bg);
                QVERIFY2(near(got,want,3),qPrintable(QString("%1: viewer %2 cpu %3").arg(adjust::kindKey(s.items[0].kind),got.name(),want.name())));
            }
            // Keyed invert: original at frame 5, half way at 15, inverted at 25.
            setClip(keyed,5); QVERIFY(near(viewPixel(*w.m_view,{80,45}),bg,2));
            QCOMPARE(w.m_view->m_aAdjust.items[0].amount,0.0);
            setClip(keyed,25); QVERIFY(near(viewPixel(*w.m_view,{80,45}),QColor(55,135,195),2));
            setClip(keyed,15); QCOMPARE(w.m_view->m_aAdjust.items[0].amount,0.5);
        }
        // Presets: saved in settings, applied with new ids; the clip menu applies them too.
        AdjustStack look=one(Adjustment::Kind::Hue,{30,0,0,0},true); look.items << adjust::make(Adjustment::Kind::Grayscale);
        adjust::presets::save("QA Look",look);
        QVERIFY(adjust::presets::names().contains("QA Look"));
        const auto loaded=adjust::presets::load("QA Look"); QVERIFY(loaded);
        QCOMPARE(loaded->items.size(),2); QCOMPARE(loaded->items[0].p[0],30.0); QVERIFY(loaded->items[0].id!=look.items[0].id);
        setClip({},3);
        { bool applied=false; w.m_editor->setSelectedClips({uid});
          QTimer::singleShot(80,[&] {
              if (QWidget* pop=QApplication::activePopupWidget()) {
                  if (QMenu* m=pop->findChild<QMenu*>("ClipFxPresets"))
                      for (QAction* act : m->actions()) if (act->text()=="QA Look") { act->trigger(); applied=true; }
                  pop->close();
              } });
          w.showClipMenu(uid,0,w.mapToGlobal(QPoint(100,100))); QTest::qWait(20); QVERIFY(applied); }
        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items.size(),2);
        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items[1].kind,Adjustment::Kind::Grayscale);
        adjust::presets::remove("QA Look"); QVERIFY(!adjust::presets::names().contains("QA Look"));
        // Dock: follows the clip under the playhead, edits live, one undo step after a pause.
        w.setPanelVisible(w.m_fxDock,true); QTRY_VERIFY(w.m_fxDock->isVisible());
        w.m_editor->setSelectedClips({}); w.goToFrame(12);
        QCOMPARE(w.m_fxClipUid,uid);
        QCOMPARE(w.m_fxEditor->stack(),w.m_project.timeline.clip(uid)->adjust);
        QCOMPARE(w.m_fxEditor->frame(),int64_t(12));
        const int undos=int(w.m_undo.size());
        w.m_fxEditor->add(Adjustment::Kind::Invert);
        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items.size(),3);        // live
        QCOMPARE(int(w.m_undo.size()),undos);                                   // not yet an undo step
        w.m_fxEditor->toggleKey(2);                                              // key at source frame 12
        QTRY_COMPARE_WITH_TIMEOUT(int(w.m_undo.size()),undos+1,3000);            // both edits in one step
        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items[2].amountKeys.size(),size_t(1));
        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items[2].amountKeys.begin()->first,12);
        QTest::qWait(150);
        QVERIFY(windowShot(w,QApplication::applicationDirPath()+"/qa-fx-dock-window.png"));
        // Every row fits the dock's width (compact layout: no clipped sliders).
        {
            auto* sa=qobject_cast<QScrollArea*>(w.m_fxDock->widget());
            QVERIFY(sa);
            const int right=w.m_fxEditor->mapTo(sa->viewport(),QPoint(w.m_fxEditor->width(),0)).x();
            // Offscreen font metrics are not the real ones: widths only mean something on a real screen.
            if(QGuiApplication::platformName()!="offscreen") QVERIFY2(right<=sa->viewport()->width(),
                     qPrintable(QString("editor right %1 (needs %2), viewport %3, dock %4").arg(right)
                                .arg(w.m_fxEditor->minimumSizeHint().width()).arg(sa->viewport()->width()).arg(w.m_fxDock->width())));
        }
        QVERIFY(w.m_fxDock->grab().save(QApplication::applicationDirPath()+"/qa-fx-dock.png"));
        w.undo();

        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items.size(),2);
        QCOMPARE(w.m_fxEditor->stack().items.size(),2);                          // the dock follows undo
        // A pending dock edit is committed before undo, so undo takes back exactly that edit.
        w.m_fxEditor->add(Adjustment::Kind::Gamma);
        w.undo();
        QCOMPARE(w.m_project.timeline.clip(uid)->adjust.items.size(),2);
        w.m_dirty=false;
    }
    void playOnTwosAndThrees() {
        MainWindow w; w.createCanvas("Twos",{64,48},48,24);
        w.m_stepEvery=2; QCOMPARE(w.steppedFrameFor(7),int64_t(6)); QCOMPARE(w.steppedFrameFor(8),int64_t(8));
        w.m_stepEvery=3; QCOMPARE(w.steppedFrameFor(8),int64_t(6));
        w.m_stepEvery=0;
        w.playOnNs(2); QVERIFY(w.m_playing); QVERIFY(w.m_stepped); QCOMPARE(w.m_stepEvery,2);
        QTest::qWait(400); QCOMPARE(w.m_current%2,int64_t(0));
        w.stopPlayback(); QCOMPARE(w.m_stepEvery,0); QVERIFY(!w.m_stepped);
        w.m_dirty=false;
    }
    void iconsShareOneSize() {
        QImage sheet(16*56,int((Icons::names().size()+15)/16)*56,QImage::Format_ARGB32_Premultiplied); sheet.fill(QColor(0x26,0x26,0x24));
        QPainter p(&sheet); int i=0; QStringList report;
        for (const QString& name : Icons::names()) {
            const QPixmap pm=Icons::pixmap(name,Qt::white,48,1.0);
            const QImage img=pm.toImage();
            int l=48,t=48,r=-1,b=-1;
            for (int y=0;y<48;++y) for (int x=0;x<48;++x) if (qAlpha(img.pixel(x,y))>24) { l=std::min(l,x); r=std::max(r,x); t=std::min(t,y); b=std::max(b,y); }
            const double side=std::max(r-l+1,b-t+1)*24.0/48.0, cx=(l+r+1)/2.0*24/48, cy=(t+b+1)/2.0*24/48;
            report << QString("%1 %2").arg(name).arg(side,0,'f',1);
            QVERIFY2(side>=12.5 && side<=18.5,qPrintable(QString("%1 is %2 units").arg(name).arg(side)));
            QVERIFY2(std::abs(cx-12)<=0.75 && std::abs(cy-12)<=0.75,qPrintable(QString("%1 is off-centre").arg(name)));
            p.drawPixmap((i%16)*56+4,(i/16)*56+4,pm); p.setPen(QColor(255,255,255,40)); p.drawRect((i%16)*56+4,(i/16)*56+4,47,47); ++i;
        }
        p.end(); QVERIFY(sheet.save(QApplication::applicationDirPath()+"/qa-icons.png"));
        qInfo().noquote() << "icon sizes:" << report.join(", ");
    }
    void motionAnalysisFindsStopsAndExtremes() {
        std::map<int,QPointF> points;
        for (int f=0; f<=32; ++f) {                       // a ball thrown up, landing at 24, resting after
            const double t=std::min(f,24);
            points[f]=QPointF(.1+.02*t,.8-.0055*t*(24-t));
        }
        const auto a=MotionGraph::analyze(points,QSizeF(1000,1000));
        auto near=[&](int f,int tolerance) { for (int k : a.keys) if (std::abs(k-f)<=tolerance) return true; return false; };
        QVERIFY(near(0,0)); QVERIFY2(near(12,1),"apex"); QVERIFY2(near(24,2),"landing");
        QVERIFY(a.maxSpeed>0); QVERIFY(a.distance>0);
        MainWindow w; w.resize(1300,860); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Bounce",{640,360},40,24);
        Track t; t.id="ball"; t.name="Ball"; t.color=Track::colorFor(0); t.createdFrame=0; t.points=points; t.keys={0};
        w.m_project.sources.front().tracks={t}; w.m_selectedTrackId="ball";
        w.findChild<QAction*>("Window/MotionGraph")->trigger(); QTRY_VERIFY(w.m_graphDock->isVisible());
        w.goToFrame(12); QTest::qWait(150);
        const auto inWindow=MotionGraph::analyze(points,QSizeF(640,360));
        QCOMPARE(w.m_graph->analysis().keys,inWindow.keys);
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-motion-graph.png"));
        emit w.m_graph->bookmarkRequested(inWindow.keys);
        QCOMPARE(int(w.m_project.sources.front().bookmarks.size()),int(inWindow.keys.size()));
        w.m_dirty=false;
    }
    void frameNotesUndoAndExport() {
        MainWindow w; w.resize(1200,800); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Notes",{160,90},30,24);
        const QString id=w.m_project.sources.front().id;
        w.findChild<QAction*>("Window/Notes")->trigger(); QTRY_VERIFY(w.m_notesDock->isVisible());
        w.goToFrame(7); w.m_noteEdit->setPlainText("Anticipation needs 2 more frames"); w.goToFrame(9);   // moving commits the typed note
        QCOMPARE(w.m_project.find(id)->notes.at(7),QString("Anticipation needs 2 more frames"));
        QCOMPARE(w.m_notesList->count(),1);
        w.undo(); QVERIFY(!w.m_project.find(id)->notes.count(7)); w.redo(); QVERIFY(w.m_project.find(id)->notes.count(7));
        QCOMPARE(w.m_noteEdit->toPlainText(),QString("Anticipation needs 2 more frames"));   // editor follows undo / redo
        const QString path=temp.filePath("notes.frvm"); QString error; QVERIFY(w.m_project.save(path,&error));
        Project loaded; QVERIFY(loaded.load(path,&error)); QCOMPARE(loaded.sources.front().notes.at(7),QString("Anticipation needs 2 more frames"));
        w.goToFrame(7); QTest::qWait(60);
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-frame-notes.png"));
        w.m_dirty=false;
    }
    // Item #31: Markdown notes written with the format toolbar, rendered, and listed as cards.
    void frameNotesMarkdownPanel() {
        MainWindow w; w.resize(1500,950); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        // Item #32: with nothing open the header says so (it used to stay blank).
        w.findChild<QAction*>("Window/Notes")->trigger(); QTRY_VERIFY(w.m_notesDock->isVisible());
        QCOMPARE(w.m_noteLabel->text(),Lang::translate("No clip","클립 없음")); QVERIFY(!w.m_noteEdit->isEnabled());
        w.createCanvas("Notes",{160,90},30,24);
        const QString id=w.m_project.sources.front().id;
        QTRY_VERIFY(w.m_noteEdit->isEnabled());
        FrameNotesPanel* panel=w.m_notesPanel; MarkdownNoteEdit* ed=w.m_noteEdit;
        panel->setPreviewing(false);
        w.goToFrame(3); QTest::qWait(30);
        auto select=[&](int from,int to){ QTextCursor c=ed->textCursor(); c.setPosition(from); c.setPosition(to,QTextCursor::KeepAnchor); ed->setTextCursor(c); };
        // Inline buttons wrap the selection and a second click removes the markers again.
        ed->setPlainText("Arc too flat"); select(4,7);
        panel->formatAction("md-bold")->trigger();
        QCOMPARE(ed->toPlainText(),QString("Arc **too** flat")); QCOMPARE(ed->textCursor().selectedText(),QString("too"));
        panel->formatAction("md-bold")->trigger(); QCOMPARE(ed->toPlainText(),QString("Arc too flat"));
        panel->formatAction("md-underline")->trigger(); QCOMPARE(ed->toPlainText(),QString("Arc <u>too</u> flat"));
        panel->formatAction("md-italic")->trigger(); QCOMPARE(ed->toPlainText(),QString("Arc <u>*too*</u> flat"));
        panel->formatAction("md-italic")->trigger(); QCOMPARE(ed->toPlainText(),QString("Arc <u>too</u> flat"));
        ed->moveCursor(QTextCursor::Start); panel->formatAction("md-heading")->trigger();
        QCOMPARE(ed->toPlainText(),QString("# Arc <u>too</u> flat"));
        panel->formatAction("md-heading")->trigger(); QCOMPARE(ed->toPlainText(),QString("## Arc <u>too</u> flat"));
        // Ctrl+B in the editor formats (the window's Ctrl+B would split the clip).
        const int clipsBefore=int(w.m_project.timeline.clips.size());
        ed->setFocus(); select(10,13); QCOMPARE(ed->textCursor().selectedText(),QString("too"));
        QTest::keyClick(ed,Qt::Key_B,Qt::ControlModifier);
        QCOMPARE(ed->toPlainText(),QString("## Arc <u>**too**</u> flat"));
        QCOMPARE(int(w.m_project.timeline.clips.size()),clipsBefore);
        // Line buttons: checklist on two lines, Enter continues the list, Enter on an empty item ends it.
        ed->moveCursor(QTextCursor::End); ed->insertPlainText("\nfix the hand\nhold 2 frames");
        { QTextCursor c=ed->textCursor(); c.movePosition(QTextCursor::End); c.movePosition(QTextCursor::Up); c.movePosition(QTextCursor::StartOfBlock); c.movePosition(QTextCursor::End,QTextCursor::KeepAnchor); ed->setTextCursor(c); }
        panel->formatAction("md-checklist")->trigger();
        QCOMPARE(ed->toPlainText(),QString("## Arc <u>**too**</u> flat\n- [ ] fix the hand\n- [ ] hold 2 frames"));
        ed->moveCursor(QTextCursor::End); QTest::keyClick(ed,Qt::Key_Return); QTest::keyClicks(ed,"spacing");
        QVERIFY(ed->toPlainText().endsWith("- [ ] hold 2 frames\n- [ ] spacing"));
        QTest::keyClick(ed,Qt::Key_Return); QTest::keyClick(ed,Qt::Key_Return);
        QVERIFY(ed->toPlainText().endsWith("- [ ] spacing\n"));
        ed->insertPlainText("1. key\n"); ed->moveCursor(QTextCursor::Up); ed->moveCursor(QTextCursor::EndOfBlock);
        QTest::keyClick(ed,Qt::Key_Return); QTest::keyClicks(ed,"breakdown");
        QVERIFY(ed->toPlainText().contains("1. key\n2. breakdown"));
        // Ctrl+Enter saves the Markdown as typed.
        QTest::keyClick(ed,Qt::Key_Return,Qt::ControlModifier);
        const QString saved=w.m_project.find(id)->notes.at(3);
        QVERIFY(saved.startsWith("## Arc <u>**too**</u> flat\n- [ ] fix the hand"));
        // Rendering: heading, bold, underline and checklist markers survive into the preview.
        panel->setPreviewing(true); QVERIFY(panel->isPreviewing());
        QTextDocument* doc=panel->preview()->document();
        QCOMPARE(doc->begin().blockFormat().headingLevel(),2);
        bool boldUnder=false; int tasks=0;
        for(QTextBlock b=doc->begin();b.isValid();b=b.next()){
            if(b.blockFormat().intProperty(NoteMarkdown::TaskProperty)) ++tasks;   // Item #34: painted checkboxes
            for(auto it=b.begin();!it.atEnd();++it) if(it.fragment().text()=="too"&&it.fragment().charFormat().fontUnderline()&&it.fragment().charFormat().fontWeight()>=QFont::Bold) boldUnder=true;
        }
        QVERIFY(boldUnder); QCOMPARE(tasks,3);
        QVERIFY(!doc->toPlainText().contains("**")); QVERIFY(!doc->toPlainText().contains("<u>"));
        QVERIFY(w.m_notesDock->grab().save(QApplication::applicationDirPath()+"/qa-frame-notes-preview.png"));
        // Clicking a rendered checkbox ticks it in the note (undoable).
        { const QTextBlock tb=[&]{ for(QTextBlock b=doc->begin();b.isValid();b=b.next()) if(b.blockFormat().intProperty(NoteMarkdown::TaskProperty)) return b; return QTextBlock(); }();
          QVERIFY(tb.isValid());
          const QRectF br=doc->documentLayout()->blockBoundingRect(tb); const QTextLine line=tb.layout()->lineAt(0);
          const QPoint at(int(br.left()+line.x())-10,int(br.top()+line.y()+line.height()/2)-panel->preview()->verticalScrollBar()->value());
          QTest::mouseClick(panel->preview()->viewport(),Qt::LeftButton,{},at); }
        QTRY_VERIFY(w.m_project.find(id)->notes.at(3).contains("- [x] fix the hand"));
        w.undo(); QVERIFY(w.m_project.find(id)->notes.at(3).contains("- [ ] fix the hand"));
        w.redo(); QVERIFY(w.m_project.find(id)->notes.at(3).contains("- [x] fix the hand"));
        // Second note -> two cards, ordered by frame, with title / excerpt / checklist badge.
        panel->setPreviewing(false);
        w.goToFrame(12); QTest::qWait(30);
        ed->setPlainText("**Overlap** on the coat\nDrag 2 frames more"); QTest::keyClick(ed,Qt::Key_Return,Qt::ControlModifier);
        QTRY_COMPARE(w.m_notesList->count(),2);
        QTest::qWait(50);
        const auto cards=w.m_notesList->cards();
        QCOMPARE(cards[0]->entry().frame,3); QCOMPARE(cards[1]->entry().frame,12);
        QCOMPARE(NoteMarkdown::title(cards[0]->entry().text),QString("Arc too flat"));
        QCOMPARE(NoteMarkdown::title(cards[1]->entry().text),QString("Overlap on the coat"));
        QCOMPARE(NoteMarkdown::tasks(cards[0]->entry().text).done,1); QCOMPARE(NoteMarkdown::tasks(cards[0]->entry().text).total,3);
        QVERIFY(cards[1]->property("current").toBool()); QVERIFY(!cards[0]->property("current").toBool());
        QVERIFY(w.m_notesDock->grab().save(QApplication::applicationDirPath()+"/qa-frame-notes-cards.png"));
        // Click a card: it opens to the whole rendered note and the playhead jumps to that frame.
        QTest::mouseClick(cards[0],Qt::LeftButton,{},QPoint(cards[0]->width()/2,14));
        QTRY_VERIFY(cards[0]->isExpanded()); QVERIFY(!cards[1]->isExpanded());
        QTRY_COMPARE(w.m_noteFrame,3);
        QVERIFY(cards[0]->view()->isVisible());
        QVERIFY(cards[0]->view()->toPlainText().contains("hold 2 frames"));
        QVERIFY(cards[0]->view()->height()>=int(cards[0]->view()->document()->size().height()));
        QVERIFY(cards[0]->property("current").toBool());
        QVERIFY(w.m_notesDock->grab().save(QApplication::applicationDirPath()+"/qa-frame-notes-expanded.png"));
        QTest::mouseClick(cards[0],Qt::LeftButton,{},QPoint(cards[0]->width()/2,14));
        QTRY_VERIFY(!cards[0]->isExpanded());
        // Search filters the cards.
        auto* filter=panel->findChild<QLineEdit*>("NoteFilter"); QVERIFY(filter);
        filter->setText("coat"); QCOMPARE(w.m_notesList->visibleCount(),1);
        filter->clear(); QCOMPARE(w.m_notesList->visibleCount(),2);
        // Delete from the card's own button.
        QTest::mouseClick(cards[1],Qt::LeftButton,{},QPoint(cards[1]->width()/2,14));
        QTRY_VERIFY(cards[1]->isExpanded());
        QPushButton* del=nullptr; for(auto* b:cards[1]->findChildren<QPushButton*>()) if(b->accessibleName()==Lang::translate("Delete","삭제")) del=b;
        QVERIFY(del); del->click();
        QTRY_COMPARE(w.m_notesList->count(),1); QVERIFY(!w.m_project.find(id)->notes.count(12));
        w.m_dirty=false;
    }
    // Item #33: note titles, "View Frame Note" (menu + viewer), and the larger Details window.
    void frameNoteTitleMenuAndDetails() {
        MainWindow w; w.resize(1500,950); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Titles",{160,90},30,24);
        const QString id=w.m_project.sources.front().id;
        w.findChild<QAction*>("Window/Notes")->trigger(); QTRY_VERIFY(w.m_notesDock->isVisible());
        w.m_notesPanel->setPreviewing(false);
        // (1) Title + body; Enter in the title saves.
        w.goToFrame(4); QTest::qWait(30);
        QVERIFY(w.m_noteTitle->isEnabled());
        w.m_noteEdit->setPlainText("Arc is too flat\n- [ ] raise the hand");
        w.m_noteTitle->setFocus(); QTest::keyClicks(w.m_noteTitle,"Anticipation pass");
        QTest::keyClick(w.m_noteTitle,Qt::Key_Return);
        QVERIFY(w.m_project.find(id)->noteTitles.count(4));
        QCOMPARE(w.m_project.find(id)->noteTitles.at(4),QString("Anticipation pass"));
        QCOMPARE(w.m_project.find(id)->notes.at(4),QString("Arc is too flat\n- [ ] raise the hand"));
        QTRY_COMPARE(w.m_notesList->count(),1);
        QCOMPARE(NoteMarkdown::displayTitle(w.m_notesList->cards()[0]->entry().title,w.m_notesList->cards()[0]->entry().text),QString("Anticipation pass"));
        // Undo removes the note with its title, redo brings both back; moving between title and body does not save.
        w.undo(); QVERIFY(!w.m_project.find(id)->notes.count(4)); QVERIFY(!w.m_project.find(id)->noteTitles.count(4));
        QCOMPARE(w.m_noteTitle->text(),QString());
        w.redo(); QCOMPARE(w.m_project.find(id)->noteTitles.at(4),QString("Anticipation pass")); QCOMPARE(w.m_noteTitle->text(),QString("Anticipation pass"));
        const int undoDepth=int(w.m_undo.size());
        w.m_noteTitle->setFocus(); QTest::qWait(20); w.m_noteEdit->setFocus(); QTest::qWait(20); w.m_noteTitle->setFocus(); QTest::qWait(20);
        QCOMPARE(int(w.m_undo.size()),undoDepth);
        // A title alone is a note; it survives save / load, older-style files without titles still load.
        w.goToFrame(9); QTest::qWait(30);
        w.m_noteTitle->setText("Check timing here"); QTest::keyClick(w.m_noteTitle,Qt::Key_Return,Qt::ControlModifier);
        QVERIFY(w.m_project.find(id)->notes.count(9)); QCOMPARE(w.m_project.find(id)->notes.at(9),QString());
        QCOMPARE(w.m_project.find(id)->noteTitles.at(9),QString("Check timing here"));
        { const QString path=temp.filePath("titles.frvm"); QString error; QVERIFY(w.m_project.save(path,&error));
          Project loaded; QVERIFY(loaded.load(path,&error));
          QCOMPARE(loaded.sources.front().noteTitles.at(4),QString("Anticipation pass"));
          QCOMPARE(loaded.sources.front().noteTitles.at(9),QString("Check timing here"));
          QVERIFY(loaded.sources.front().notes.count(9)); }
        QTRY_COMPARE(w.m_notesList->count(),2);
        // (2) Edit > View Frame Note opens the note of the current frame.
        QAction* view=nullptr; for(QAction* a:w.findChildren<QAction*>()) if(a->text().startsWith(Lang::translate("View Frame Note","프레임 메모 보기"))) view=a;
        QVERIFY(view);
        w.goToFrame(4); QTest::qWait(30);
        view->trigger();
        QVERIFY(w.m_noteWindow); QTRY_VERIFY(w.m_noteWindow->isVisible());
        QCOMPARE(w.m_noteWindow->frame(),4); QCOMPARE(w.m_noteWindow->titleLabel()->text(),QString("Anticipation pass"));
        QVERIFY(w.m_noteWindow->view()->toPlainText().contains("raise the hand"));
        // (3) Bigger than the dock: larger text, its own window.
        QVERIFY(w.m_noteWindow->isWindow()); QVERIFY(w.m_noteWindow->width()>=420);
        QVERIFY(QFontInfo(w.m_noteWindow->view()->font()).pixelSize()>QFontInfo(w.m_noteEdit->font()).pixelSize());
        QTest::qWait(80);
        QVERIFY(w.m_noteWindow->grab().save(QApplication::applicationDirPath()+"/qa-frame-note-window.png"));
        // Next / previous walk the notes and move the playhead with them.
        w.m_noteWindow->step(1); QCOMPARE(w.m_noteWindow->frame(),9); QTRY_COMPARE(w.m_noteFrame,9);
        QCOMPARE(w.m_noteWindow->titleLabel()->text(),QString("Check timing here"));
        w.m_noteWindow->step(1); QCOMPARE(w.m_noteWindow->frame(),9);   // last one: stays
        w.m_noteWindow->step(-1); QCOMPARE(w.m_noteWindow->frame(),4);
        // A checkbox in the window ticks the note; the window follows edits.
        emit w.m_noteWindow->view()->taskToggled(0);
        QTRY_VERIFY(w.m_project.find(id)->notes.at(4).contains("- [x] raise the hand"));
        QTRY_VERIFY(w.m_noteWindow->view()->note().contains("- [x] raise the hand"));
        QCOMPARE(w.m_project.find(id)->noteTitles.at(4),QString("Anticipation pass"));   // the title is kept
        w.m_noteWindow->close(); QTRY_VERIFY(!w.m_noteWindow->isVisible());
        // The card's "Details" button opens the same window on that card's note.
        auto cards=w.m_notesList->cards(); QCOMPARE(cards.size(),2);
        QTest::mouseClick(cards[1],Qt::LeftButton,{},QPoint(cards[1]->width()/2,14)); QTRY_VERIFY(cards[1]->isExpanded());
        QPushButton* details=nullptr; for(auto* b:cards[1]->findChildren<QPushButton*>()) if(b->accessibleName()==Lang::translate("Details","자세히 보기")) details=b;
        QVERIFY(details); details->click();
        QTRY_VERIFY(w.m_noteWindow->isVisible()); QCOMPARE(w.m_noteWindow->frame(),9);
        // Deleting the note shown in the window says so instead of showing stale text.
        w.setNote(id,9,QString(),QString());
        QVERIFY(!w.m_noteWindow->hasNote());
        w.m_noteWindow->close();
        // On a frame without a note the menu explains it; the header Details button does the same.
        w.goToFrame(15); QTest::qWait(30); view->trigger(); QVERIFY(!w.m_noteWindow->isVisible());
        w.m_dirty=false;
    }
    void frameNotesCheckboxMenuAndFullScreenEditing() {
        // (1) Checklists use the application's checkbox, not Qt's thin square with an X.
        { MarkdownView v(false); v.resize(420,240); v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v));
          v.setNote("Intro\n- [ ] open item\n- [x] done item\n- plain bullet");
          int tasks=0, markers=0, done=0;
          for (QTextBlock b=v.document()->begin(); b.isValid(); b=b.next()) {
              if (b.blockFormat().marker()!=QTextBlockFormat::MarkerType::NoMarker) ++markers;
              const int st=b.blockFormat().intProperty(NoteMarkdown::TaskProperty);
              if (st) { ++tasks; QVERIFY(!b.textList()); }
              if (st==2) { ++done; QVERIFY(QTextCursor(b).charFormat().fontStrikeOut() || b.begin().fragment().charFormat().fontStrikeOut()); }
          }
          QCOMPARE(markers,0); QCOMPARE(tasks,2); QCOMPARE(done,1);
          const QVector<QRect> boxes=v.taskBoxes(); QCOMPARE(boxes.size(),2);
          for (const QRect& r:boxes) { QVERIFY(!r.isNull()); QVERIFY(r.width()>=14 && r.width()==r.height()); QVERIFY(r.left()>=0); }
          QVERIFY(boxes[1].top()>boxes[0].bottom());
          QTest::qWait(30);
          const QImage shot=v.viewport()->grab().toImage(); const qreal dpr=shot.devicePixelRatio();
          auto at=[&](const QRect& r){ return shot.pixelColor(int((r.left()+3)*dpr),int((r.top()+r.height()/2)*dpr)); };
          QVERIFY2(at(boxes[1]).lightness()>150, qPrintable(at(boxes[1]).name()));   // done: filled, light
          QVERIFY2(at(boxes[0]).lightness()<110, qPrintable(at(boxes[0]).name()));   // open: dark, outlined
          QVERIFY(shot.save(QApplication::applicationDirPath()+"/qa-note-checkboxes.png"));
          QSignalSpy toggled(&v,&MarkdownView::taskToggled);
          QTest::mouseClick(v.viewport(),Qt::LeftButton,{},boxes[1].center()); QCOMPARE(toggled.size(),1); QCOMPARE(toggled[0][0].toInt(),1);
          const QString ex=NoteMarkdown::plainExcerpt("T\n- [ ] a\n- [x] b");
          QVERIFY(!ex.contains(QChar(0x2610)) && !ex.contains(QChar(0x2611)) && !ex.contains(QChar(0x2612))); }

        MainWindow w; w.resize(1500,950); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Menus",{160,90},30,24);
        const QString id=w.m_project.sources.front().id;
        w.setNote(id,4,"Arc","Arc is too flat\n- [ ] raise the hand");
        w.setNote(id,9,"Timing","Hold 2 more frames");
        w.findChild<QAction*>("Window/Notes")->trigger(); QTRY_VERIFY(w.m_notesDock->isVisible());
        QTRY_COMPARE(w.m_notesList->count(),2);
        // (2) Right-click on a card opens its menu; on an expanded card's text too; on the empty list the list menu.
        auto cards=w.m_notesList->cards();
        { QContextMenuEvent ev(QContextMenuEvent::Mouse,QPoint(20,12),cards[0]->mapToGlobal(QPoint(20,12)));
          QApplication::sendEvent(cards[0],&ev);
          QTRY_VERIFY(QApplication::activePopupWidget());
          QCOMPARE(QApplication::activePopupWidget()->objectName(),QString("NoteContextMenu"));
          QVERIFY(QApplication::activePopupWidget()->grab().save(QApplication::applicationDirPath()+"/qa-note-context-menu.png"));
          QApplication::activePopupWidget()->close(); QTRY_VERIFY(!QApplication::activePopupWidget()); }
        w.m_notesList->expand(cards[0]); QTRY_VERIFY(cards[0]->view()->isVisible());
        { QWidget* body=cards[0]->view()->viewport(); const QPoint p(body->width()/2,4);
          QContextMenuEvent ev(QContextMenuEvent::Mouse,p,body->mapToGlobal(p));
          QApplication::sendEvent(body,&ev);
          QTRY_VERIFY(QApplication::activePopupWidget());
          QCOMPARE(QApplication::activePopupWidget()->objectName(),QString("NoteContextMenu"));
          QApplication::activePopupWidget()->close(); QTRY_VERIFY(!QApplication::activePopupWidget()); }
        auto act=[&](QMenu* m,const QString& name){ QAction* a=m->findChild<QAction*>(name); if(!a) for(QAction* x:m->actions()) if(x->objectName()==name) a=x; return a; };
        { std::unique_ptr<QMenu> m(w.m_notesList->buildContextMenu(cards[0],&w));
          for (const char* n:{"NoteMenu/Expand","NoteMenu/GoTo","NoteMenu/Details","NoteMenu/Edit","NoteMenu/Copy","NoteMenu/Delete"}) QVERIFY2(act(m.get(),n),n);
          QVERIFY(!act(m.get(),"NoteMenu/EditWindow"));   // Item #41 (6): "Edit" itself opens the note window
          act(m.get(),"NoteMenu/Copy")->trigger();
          QCOMPARE(QApplication::clipboard()->text(),QString("# Arc\n\nArc is too flat\n- [ ] raise the hand"));
          act(m.get(),"NoteMenu/Details")->trigger();
          QTRY_VERIFY(w.m_noteWindow && w.m_noteWindow->isVisible()); QCOMPARE(w.m_noteWindow->frame(),4);
          w.m_noteWindow->close(); }
        { std::unique_ptr<QMenu> m(w.m_notesList->buildContextMenu(nullptr,&w)); QCOMPARE(m->actions().size(),2); QVERIFY(m->actions()[1]->isEnabled()); }
        { std::unique_ptr<QMenu> m(w.m_notesList->buildContextMenu(w.m_notesList->cardFor(id,9),&w));
          act(m.get(),"NoteMenu/Delete")->trigger(); QVERIFY(!w.m_project.find(id)->notes.count(9)); QTRY_COMPARE(w.m_notesList->count(),1);
          w.undo(); QVERIFY(w.m_project.find(id)->notes.count(9)); QTRY_COMPARE(w.m_notesList->count(),2); }
        // (3) The note window edits in place: "Edit" from the menu, Ctrl+Enter saves.
        { std::unique_ptr<QMenu> m(w.m_notesList->buildContextMenu(w.m_notesList->cardFor(id,4),&w));
          act(m.get(),"NoteMenu/Edit")->trigger(); }
        QTRY_VERIFY(w.m_noteWindow->isVisible()); QVERIFY(w.m_noteWindow->isEditing());
        QCOMPARE(w.m_noteWindow->editor()->toPlainText(),QString("Arc is too flat\n- [ ] raise the hand"));
        QCOMPARE(w.m_noteWindow->titleEdit()->text(),QString("Arc"));
        QVERIFY(w.m_noteWindow->formatBar()->isVisible());
        QVERIFY(QFontInfo(w.m_noteWindow->editor()->font()).pixelSize()>QFontInfo(w.m_noteEdit->font()).pixelSize());
        w.m_noteWindow->editor()->moveCursor(QTextCursor::End);
        QTest::keyClick(w.m_noteWindow->editor(),Qt::Key_Return); QTest::keyClicks(w.m_noteWindow->editor(),"ease out");
        QTest::keyClick(w.m_noteWindow->editor(),Qt::Key_Return,Qt::ControlModifier);
        QVERIFY(!w.m_noteWindow->isEditing());
        QCOMPARE(w.m_project.find(id)->notes.at(4),QString("Arc is too flat\n- [ ] raise the hand\n- [ ] ease out"));
        QCOMPARE(w.m_project.find(id)->noteTitles.at(4),QString("Arc"));
        QTRY_VERIFY(w.m_noteWindow->view()->note().contains("ease out"));
        w.undo(); QCOMPARE(w.m_project.find(id)->notes.at(4),QString("Arc is too flat\n- [ ] raise the hand")); w.redo();
        // Cancel keeps the note as it was.
        QPushButton* editBtn=nullptr; for(auto* b:w.m_noteWindow->findChildren<QPushButton*>()) if(b->text()==Lang::translate("Edit","편집")) editBtn=b;
        QVERIFY(editBtn); editBtn->click(); QVERIFY(w.m_noteWindow->isEditing());
        w.m_noteWindow->editor()->setPlainText("thrown away"); w.m_noteWindow->finishEdit(false);
        QCOMPARE(w.m_project.find(id)->notes.at(4),QString("Arc is too flat\n- [ ] raise the hand\n- [ ] ease out"));
        // The window itself goes full screen (F11) and back.
        w.m_noteWindow->activateWindow(); QVERIFY(QTest::qWaitForWindowActive(w.m_noteWindow)); QVERIFY(!w.m_borderlessFullscreen);
        QTest::keyClick(w.m_noteWindow,Qt::Key_F11); QVERIFY(!w.m_borderlessFullscreen);   // the window's own F11, not the main window's
        QTRY_VERIFY(w.m_noteWindow->isFullScreen()); QVERIFY(w.m_noteWindow->fullScreenButton()->isChecked());
        QTest::qWait(150);
        QVERIFY(w.m_noteWindow->grab().save(QApplication::applicationDirPath()+"/qa-note-window-fullscreen.png"));
        w.m_noteWindow->toggleFullScreen(); QTRY_VERIFY(!w.m_noteWindow->isFullScreen());
        w.m_noteWindow->close(); QTRY_VERIFY(!w.m_noteWindow->isVisible());
        // Typing in the dock, then going full screen: the dock hides but the text is kept.
        w.goToFrame(12); QTest::qWait(30);
        w.m_noteEdit->setPlainText("written before full screen");
        w.toggleFullscreenMode(); QTRY_VERIFY(w.m_borderlessFullscreen || w.isFullScreen());
        QTRY_VERIFY(!w.m_notesDock->isVisible());
        QCOMPARE(w.m_project.find(id)->notes.at(12),QString("written before full screen"));
        // In full screen Ctrl+Shift+N writes in the note window over the viewer.
        w.goToFrame(20); QTest::qWait(30);
        QAction* write=nullptr; for(QAction* a:w.findChildren<QAction*>()) if(a->text().startsWith(Lang::translate("Add / Edit Frame Note...","프레임 메모 추가 / 편집..."))) write=a;
        QVERIFY(write); write->trigger();
        QTRY_VERIFY(w.m_noteWindow->isVisible()); QVERIFY(w.m_noteWindow->isEditing()); QCOMPARE(w.m_noteWindow->frame(),20);
        QVERIFY(!w.m_notesDock->isVisible()); QVERIFY(w.m_borderlessFullscreen || w.isFullScreen());
        w.m_noteWindow->titleEdit()->setText("Full screen note");
        w.m_noteWindow->editor()->setPlainText("**Push** the pose");
        QTest::qWait(80);
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-note-fullscreen-main.png"));
        QVERIFY(w.m_noteWindow->grab().save(QApplication::applicationDirPath()+"/qa-note-fullscreen-editor.png"));
        QTest::keyClick(w.m_noteWindow->editor(),Qt::Key_Escape);   // Esc finishes editing and keeps the text
        QVERIFY(!w.m_noteWindow->isEditing());
        QCOMPARE(w.m_project.find(id)->notes.at(20),QString("**Push** the pose"));
        QCOMPARE(w.m_project.find(id)->noteTitles.at(20),QString("Full screen note"));
        w.m_noteWindow->close();
        // A new note that is cancelled leaves nothing behind and closes the window.
        w.goToFrame(25); QTest::qWait(30); write->trigger();
        QTRY_VERIFY(w.m_noteWindow->isEditing()); w.m_noteWindow->finishEdit(false);
        QVERIFY(!w.m_project.find(id)->notes.count(25)); QTRY_VERIFY(!w.m_noteWindow->isVisible());
        w.toggleFullscreenMode(); QTRY_VERIFY(!w.m_borderlessFullscreen && !w.isFullScreen());
        QTRY_VERIFY(w.m_notesDock->isVisible());
        QTRY_COMPARE(w.m_notesList->count(),4);
        w.m_dirty=false;
    }
    void frameNotesColorHighlightAndWindowHeader() {
        // (3)(4) Text colour and highlight: wrap, replace (never nest), remove, word at the caret.
        { MarkdownNoteEdit e; e.setPlainText("make it red now");
          QTextCursor c=e.textCursor(); c.setPosition(8); c.setPosition(11,QTextCursor::KeepAnchor); e.setTextCursor(c);
          e.setTextColor("#ff6b6b");
          QCOMPARE(e.toPlainText(),QString("make it <span style=\"color:#ff6b6b\">red</span> now"));
          QCOMPARE(e.textCursor().selectedText(),QString("red"));
          e.setTextColor("#4dabf7");
          QCOMPARE(e.toPlainText(),QString("make it <span style=\"color:#4dabf7\">red</span> now"));
          e.setTextColor(QString());
          QCOMPARE(e.toPlainText(),QString("make it red now"));
          c=e.textCursor(); c.setPosition(6); e.setTextCursor(c);              // caret inside "it"
          e.setHighlight("#ffe066");
          QCOMPARE(e.toPlainText(),QString("make <span style=\"background-color:#ffe066\">it</span> red now"));
          e.setHighlight(QString()); QCOMPARE(e.toPlainText(),QString("make it red now"));
          e.document()->undo(); QCOMPARE(e.toPlainText(),QString("make <span style=\"background-color:#ffe066\">it</span> red now")); }
        // Rendered: the colour survives inside a heading, the highlight puts dark text on a light pen.
        { MarkdownView v(false); v.resize(420,200); v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v));
          v.setNote("## Arc <span style=\"color:#ff6b6b\">too flat</span>\nkeep <span style=\"background-color:#ffe066\">spacing</span> even");
          QColor redFg, markBg, markFg;
          for (QTextBlock b=v.document()->begin(); b.isValid(); b=b.next())
              for (auto it=b.begin(); !it.atEnd(); ++it) {
                  const QTextFragment f=it.fragment();
                  if (f.text().contains("too flat")) redFg=f.charFormat().foreground().color();
                  if (f.text().contains("spacing")) { markBg=f.charFormat().background().color(); markFg=f.charFormat().foreground().color(); }
              }
          QCOMPARE(redFg,QColor("#ff6b6b")); QCOMPARE(markBg,QColor("#ffe066")); QVERIFY(markFg.lightness()<60);
          QVERIFY(!v.document()->toPlainText().contains("<span"));
          QTest::qWait(30); QVERIFY(v.grab().save(QApplication::applicationDirPath()+"/qa-note-colors.png")); }
        QCOMPARE(NoteMarkdown::title("<span style=\"color:#ff6b6b\">Red</span> title"),QString("Red title"));

        MainWindow w; w.resize(1500,950); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Colors",{160,90},30,24);
        const QString id=w.m_project.sources.front().id;
        w.findChild<QAction*>("Window/Notes")->trigger(); QTRY_VERIFY(w.m_notesDock->isVisible());
        w.m_notesPanel->setPreviewing(false);
        w.goToFrame(3); QTest::qWait(30);
        // The format bar has both menus; choosing a swatch colours the selection in the editor.
        QAction* color=w.m_notesPanel->formatAction("md-color"); QAction* mark=w.m_notesPanel->formatAction("highlighter");
        QVERIFY(color && color->menu() && mark && mark->menu());
        QCOMPARE(color->menu()->actions().size(),10); QCOMPARE(mark->menu()->actions().size(),7);   // swatches, separator, none
        for (QAction* m : {color,mark}) { m->menu()->popup(w.m_notesDock->mapToGlobal(QPoint(10,10))); QTRY_VERIFY(m->menu()->isVisible()); QTest::qWait(60);
            QVERIFY(m->menu()->grab().save(QApplication::applicationDirPath()+QString("/qa-note-%1-menu.png").arg(m->property("format").toString()))); m->menu()->hide(); }
        w.m_noteEdit->setPlainText("hold the pose");
        { QTextCursor c=w.m_noteEdit->textCursor(); c.setPosition(9); c.setPosition(13,QTextCursor::KeepAnchor); w.m_noteEdit->setTextCursor(c); }
        color->menu()->actions()[0]->trigger();
        QCOMPARE(w.m_noteEdit->toPlainText(),QString("hold the <span style=\"color:#ff6b6b\">pose</span>"));
        { QTextCursor c=w.m_noteEdit->textCursor(); c.setPosition(0); c.setPosition(4,QTextCursor::KeepAnchor); w.m_noteEdit->setTextCursor(c); }
        mark->menu()->actions()[0]->trigger();
        QVERIFY(w.m_noteEdit->toPlainText().startsWith("<span style=\"background-color:#ffe066\">hold</span>"));
        QTest::keyClick(w.m_noteEdit,Qt::Key_Return,Qt::ControlModifier);
        QVERIFY(w.m_project.find(id)->notes.at(3).contains("color:#ff6b6b"));
        QTRY_COMPARE(w.m_notesList->count(),1);
        QCOMPARE(NoteMarkdown::displayExcerpt("T",w.m_project.find(id)->notes.at(3)),QString("hold the pose"));
        QTest::qWait(50); QVERIFY(w.m_notesDock->grab().save(QApplication::applicationDirPath()+"/qa-note-color-dock.png"));
        // (2) The Bold button is drawn with a heavier stroke than the other format icons.
        { auto ink=[](const QString& name){ const QImage im=Icons::pixmap(name,Qt::white,32,1.0).toImage(); qint64 sum=0;
              for(int y=0;y<im.height();++y) for(int x=0;x<im.width();++x) sum+=qAlpha(im.pixel(x,y)); return sum; };
          QVERIFY2(ink("md-bold")>ink("md-italic")*2, qPrintable(QString("%1 vs %2").arg(ink("md-bold")).arg(ink("md-italic")))); }
        // (1) In the note window the full-screen button is as tall as the title field and level with it.
        w.editNoteInWindow(id,3);
        QTRY_VERIFY(w.m_noteWindow->isVisible()); QVERIFY(w.m_noteWindow->isEditing()); QTest::qWait(60);
        QLineEdit* title=w.m_noteWindow->titleEdit(); QToolButton* full=w.m_noteWindow->fullScreenButton();
        QCOMPARE(full->height(),title->height());
        QCOMPARE(full->mapTo(w.m_noteWindow,QPoint(0,0)).y(),title->mapTo(w.m_noteWindow,QPoint(0,0)).y());
        QVERIFY(w.m_noteWindow->formatBar()->findChildren<QToolButton*>().size()>=14);
        QVERIFY(w.m_noteWindow->grab().save(QApplication::applicationDirPath()+"/qa-note-window-header.png"));
        w.m_noteWindow->finishEdit(false); QCOMPARE(full->height(),28);
        w.m_noteWindow->close();
        w.m_dirty=false;
    }
    void mcpServerProtocolAndTools() {
        MainWindow w; w.resize(1000,700); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        QVERIFY(w.m_mcp);
        auto call=[&](const QString& method,const QJsonObject& params) {
            return w.m_mcp->handle(QJsonObject{{"jsonrpc","2.0"},{"id",7},{"method",method},{"params",params}});
        };
        const QJsonObject init=call("initialize",{{"protocolVersion","2025-06-18"},{"capabilities",QJsonObject()},{"clientInfo",QJsonObject{{"name","qa"},{"version","1"}}}});
        QCOMPARE(init["result"].toObject()["protocolVersion"].toString(),QString("2025-06-18"));
        QCOMPARE(init["id"].toInt(),7);
        QVERIFY(w.m_mcp->handle(QJsonObject{{"jsonrpc","2.0"},{"method","notifications/initialized"}}).isEmpty());
        const QJsonArray tools=call("tools/list",{})["result"].toObject()["tools"].toArray();
        QVERIFY(tools.size()>=20);
        for (const QJsonValue& t : tools) QCOMPARE(t.toObject()["inputSchema"].toObject()["type"].toString(),QString("object"));
        auto tool=[&](const QString& name,const QJsonObject& args) { return call("tools/call",{{"name",name},{"arguments",args}})["result"].toObject(); };
        QVERIFY(tool("get_frame_image",{})["isError"].toBool());               // no media yet
        const QJsonObject opened=tool("open_media",{{"paths",QJsonArray{QApplication::applicationDirPath()+"/qa-yuv-quads.mp4"}}});
        QVERIFY2(!opened["isError"].toBool(),qPrintable(QJsonDocument(opened).toJson()));
        const QJsonObject image=tool("get_frame_image",{{"frame",3},{"max_size",160}});
        QVERIFY2(!image["isError"].toBool(),qPrintable(QJsonDocument(image).toJson()));
        const QJsonObject part=image["content"].toArray()[0].toObject(); QCOMPARE(part["type"].toString(),QString("image"));
        QImage png; QVERIFY(png.loadFromData(QByteArray::fromBase64(part["data"].toString().toLatin1()),"PNG"));
        QCOMPARE(png.width(),160); QVERIFY(png.pixelColor(40,22).red()>200);
        QVERIFY(!tool("add_annotation",{{"type","arrow"},{"frame",5},{"x",.1},{"y",.1},{"x2",.4},{"y2",.4},{"color","#00ff00"}})["isError"].toBool());
        QCOMPARE(int(w.m_project.sources.front().annotations.count(5)),1);
        QVERIFY(!tool("notes",{{"action","set"},{"frame",5},{"text","Hold this pose 2 more frames"}})["isError"].toBool());
        QCOMPARE(w.m_project.sources.front().notes.at(5),QString("Hold this pose 2 more frames"));
        const QJsonObject state=tool("get_state",{})["structuredContent"].toObject();
        QCOMPARE(state["frame"].toInt(),5); QCOMPARE(state["clip"].toObject()["note"].toString(),QString("Hold this pose 2 more frames"));
        QVERIFY(!tool("timeline",{{"action","list"}})["isError"].toBool());
        QVERIFY(!tool("set_onion",{{"enabled",true},{"video_before",2},{"step",2}})["isError"].toBool()); QVERIFY(w.m_onion); QCOMPARE(w.m_onionStep,2);
        const QString png2=temp.filePath("ai-frame.png");
        QVERIFY(!tool("export_frame",{{"path",png2},{"frame",5}})["isError"].toBool()); QVERIFY(QImage(png2).width()==320);
        QVERIFY(tool("export_frame",{{"path",png2},{"frame",6}})["isError"].toBool());                     // never overwrites silently
        QVERIFY(!tool("export_frame",{{"path",png2},{"frame",6},{"overwrite",true}})["isError"].toBool());
        QVERIFY(tool("unknown_tool",{})["isError"].toBool());
        QCOMPARE(call("bogus/method",{})["error"].toObject()["code"].toInt(),-32601);
        w.undo(); QVERIFY(!w.m_project.sources.front().notes.count(5));     // AI edits are undoable
        QVERIFY(McpServer::configJson().contains("charonos-mcp.exe"));
        w.m_dirty=false;
    }
    void shortcutsWindowAndPropertiesAreSafe() {
        MainWindow w; w.resize(1100,800); w.createCanvas("Keys",{64,48},24,24);
        bool seen=false;
        QTimer::singleShot(120,[&] {
            auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()); QVERIFY(d);
            QCOMPARE(d->objectName(),QString("ShortcutsDialog"));
            seen=true;
            QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-shortcuts.png"));
            auto* search=d->findChild<QLineEdit*>("ShortcutSearch"); QVERIFY(search); search->setText("split");
            QTest::qWait(30); QVERIFY(d->grab().save(QApplication::applicationDirPath()+"/qa-shortcuts-search.png"));
            d->accept();
        });
        w.showShortcuts(); QVERIFY(seen);
        // Editing the FPS in Properties rebuilds the panel from that box's own signal (crashed before 1.0).
        w.m_tabs->setCurrentIndex(1);
        auto* spin=w.m_props->findChild<QDoubleSpinBox*>(); QVERIFY(spin);
        spin->setValue(12); QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QCOMPARE(w.viewFps(),12.0); QVERIFY(w.m_props->findChild<QDoubleSpinBox*>());
        w.m_dirty=false;
    }
    void timelineEngineOverwriteRippleAndLayers() {
        const QHash<QString,int64_t> lengths{{"a",48},{"b",24},{"c",30}};
        const tl::LengthFn len=[&](const QString& id) { return lengths.value(id); };
        TimelineDoc doc; doc.clips<<TimelineClip::of("a")<<TimelineClip::of("b");
        tl::normalize(doc,len);
        const QString a=doc.clips[0].uid, b=doc.clips[1].uid;
        QCOMPARE(tl::span(*doc.clip(b),len).start,int64_t(48));                      // 1.0 clips land back to back
        QCOMPARE(tl::duration(doc,len),int64_t(72));
        // gap-preserving move: an empty stretch opens and stays
        QVERIFY(tl::moveOverwrite(doc,{b},10,0,0,false,len));
        QCOMPARE(tl::span(*doc.clip(b),len).start,int64_t(58));
        const auto gap=tl::gapAt(doc,tl::Kind::Video,0,50,len); QCOMPARE(gap.first,int64_t(48)); QCOMPARE(gap.second,int64_t(58));
        const Sequence seq=tl::primary(doc,len,{});
        QCOMPARE(seq.total,int64_t(82)); QCOMPARE(seq.segments.size(),3); QVERIFY(seq.segments[1].isGap()); QVERIFY(!seq.at(50)->clipId.size());
        TimelineDoc closed=doc; QVERIFY(tl::closeGap(closed,tl::Kind::Video,0,50,len)); QCOMPARE(tl::span(*closed.clip(b),len).start,int64_t(48));
        // overwrite: dropping b back over a trims a's tail
        QVERIFY(tl::moveOverwrite(doc,{b},-20,0,0,false,len));
        QCOMPARE(tl::span(*doc.clip(a),len).count,int64_t(38)); QCOMPARE(doc.clip(a)->out,37);
        // ripple insert pushes and cuts the clip under the insertion point
        TimelineDoc ins=doc; QVERIFY(tl::insertClips(ins,{TimelineClip::of("c")},10,0,0,true,len));
        QCOMPARE(tl::duration(ins,len),int64_t(92)); QCOMPARE(ins.videoClipCount(),4);
        // lift leaves the gap, ripple delete closes it
        TimelineDoc lift=doc; QVERIFY(tl::remove(lift,{a},false,len)); QCOMPARE(tl::span(*lift.clip(b),len).start,int64_t(38));
        TimelineDoc rip=doc; QVERIFY(tl::remove(rip,{a},true,len)); QCOMPARE(tl::span(*rip.clip(b),len).start,int64_t(0));
        // trims: normal trims stop at the neighbour, ripple trims push it
        TimelineDoc t=doc;
        QCOMPARE(tl::clampTrim(t,{a},1,5,false,len),int64_t(0));
        QVERIFY(tl::trim(t,{a},1,5,true,len)); QCOMPARE(tl::span(*t.clip(b),len).start,int64_t(43));
        QVERIFY(tl::trim(t,{b},-1,4,false,len)); QCOMPARE(tl::span(*t.clip(b),len).start,int64_t(47)); QCOMPARE(t.clip(b)->in,4);
        // cuts keep picture and sound linked, head with head and tail with tail
        TimelineDoc linked;
        { TimelineClip v=TimelineClip::of("a"), s=TimelineClip::of("a",TimelineClip::Kind::Audio); v.link=s.uid; s.link=v.uid; linked.clips<<v<<s; }
        tl::normalize(linked,len);
        QStringList tails; QVERIFY(tl::split(linked,tl::withLinks(linked,{linked.clips[0].uid}),20,len,&tails)); QCOMPARE(tails.size(),2);
        const TimelineClip* vt=linked.clip(tails[0]); QVERIFY(vt && linked.clip(vt->link)); QCOMPARE(linked.clip(vt->link)->link,vt->uid);
        // tracks: a picture-in-picture inset on V2 leaves V1 editable; layers come bottom first
        TimelineDoc mt; TimelineClip base=TimelineClip::of("a"), pip=TimelineClip::of("b");
        base.start=0; pip.track=1; pip.start=10; pip.scale=0.3; mt.clips<<base<<pip; tl::normalize(mt,len);
        QCOMPARE(tl::primary(mt,len,{}).at(15)->clipId,base.uid);
        const auto layers=tl::layersAt(mt,15,len,{}); QCOMPARE(layers.size(),2); QCOMPARE(layers[0].clip->uid,base.uid); QCOMPARE(layers[1].local,int64_t(5));
        mt.clip(pip.uid)->scale=1.0; QCOMPARE(tl::primary(mt,len,{}).at(15)->clipId,pip.uid);     // full frame on top wins
        mt.videoTracks[1].visible=false; QCOMPARE(tl::primary(mt,len,{}).at(15)->clipId,base.uid); // hidden track
        // ripple move = reorder at a clip boundary
        TimelineDoc ro; ro.clips<<TimelineClip::of("a")<<TimelineClip::of("b")<<TimelineClip::of("c"); tl::normalize(ro,len);
        const QString rc=ro.clips[2].uid;
        QCOMPARE(tl::insertionPoint(ro,{rc},tl::Kind::Video,0,5,len),int64_t(0));
        QVERIFY(tl::moveInsert(ro,{rc},0,0,0,len)); QCOMPARE(tl::span(*ro.clip(rc),len).start,int64_t(0)); QCOMPARE(tl::duration(ro,len),int64_t(102));
        QVERIFY(tl::swapNeighbour(ro,rc,1,len)); QCOMPARE(tl::span(*ro.clip(rc),len).start,int64_t(48));
        QCOMPARE(tl::editPoints(ro,len),QVector<int64_t>({0,48,78,102}));
        // duplicate with Alt-drag semantics: originals stay, copies get new uids
        TimelineDoc dup=ro; QStringList made; QVERIFY(tl::moveOverwrite(dup,{rc},100,0,0,true,len,&made));
        QCOMPARE(made.size(),1); QVERIFY(dup.clip(rc)); QCOMPARE(tl::span(*dup.clip(made[0]),len).start,int64_t(148));
        // locked tracks don't move
        TimelineDoc lk=ro; lk.videoTracks[0].locked=true; QVERIFY(!tl::moveOverwrite(lk,{rc},5,0,0,false,len));
    }

    void projectV7RoundTripAndLegacyTimeline() {
        Project p; Source s; s.id="s1"; s.media.kind=MediaRef::Kind::Canvas; s.media.width=64; s.media.height=48; s.media.fileName="Canvas"; s.frameCount=30; s.fps=24;
        p.sources<<s;
        TimelineClip v=TimelineClip::of("s1"); v.start=12; v.track=1; v.opacity=0.5; v.blend=BlendMode::Difference; v.scale=0.4; v.posX=0.2; v.posY=-0.1;
        v.color=QColor("#5cae63"); v.name="Pose"; v.enabled=false;
        TimelineClip a=TimelineClip::of("s1",TimelineClip::Kind::Audio); a.start=12; a.gainDb=-6; a.muted=true; a.fadeIn=3; a.fadeOut=4; a.track=0;
        a.link=v.uid; v.link=a.uid;
        p.timeline.clips<<v<<a;
        p.timeline.videoTracks<<TrackState{"Overlay",true,true};
        p.timeline.audioTracks[0].solo=true; p.timeline.audioTracks[0].gainDb=-3;
        p.timeline.noteTracks<<TrackState{}; p.timeline.noteTracks[1].visible=false;
        p.timeline.width=1280; p.timeline.height=720;
        const QString path=temp.filePath("v7.frvm"); QString error; QVERIFY2(p.save(path,&error),qPrintable(error));
        QFile f(path); QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject root=QJsonDocument::fromJson(f.readAll()).object(); f.close();
        QCOMPARE(root["version"].toInt(),7);
        const QJsonObject tl0=root["timelines"].toArray()[0].toObject();
        QCOMPARE(tl0["clips"].toArray().size(),1); QCOMPARE(tl0["audioClips"].toArray().size(),1);   // builds before 1.1 only see the picture
        Project q; QVERIFY(q.load(path,&error));
        QVERIFY(!q.timeline.linkAudioOnOpen);
        QCOMPARE(q.timeline.clips.size(),2);
        const TimelineClip* qv=q.timeline.clip(v.uid); const TimelineClip* qa=q.timeline.clip(a.uid); QVERIFY(qv && qa);
        QCOMPARE(*qv,v); QCOMPARE(*qa,a);
        QCOMPARE(q.timeline.videoTracks.size(),2); QCOMPARE(q.timeline.videoTracks[1].name,QString("Overlay")); QVERIFY(q.timeline.videoTracks[1].locked);
        QVERIFY(q.timeline.audioTracks[0].solo); QCOMPARE(q.timeline.audioTracks[0].gainDb,-3.0); QVERIFY(!q.timeline.noteTracks[1].visible);
        QCOMPARE(q.timeline.width,1280); QCOMPARE(q.timeline.height,720);
        // A 1.0 (v6) project: clips without positions play back to back, sound becomes linked clips on open.
        QJsonObject legacy{{"format","FrameReview"},{"version",6},
            {"sources",QJsonArray{QJsonObject{{"id","s1"},{"media",QJsonObject{{"type","canvas"},{"width",64},{"height",48},{"fileName","Old"}}},{"fps",24},{"frameCount",30}}}},
            {"timelines",QJsonArray{QJsonObject{{"name","Old"},{"sources",QJsonArray{"s1","s1"}},
                {"clips",QJsonArray{QJsonObject{{"uid","c1"},{"source","s1"},{"in",0},{"out",9}},QJsonObject{{"uid","c2"},{"source","s1"},{"in",20},{"out",-1}}}}}}}};
        const QString old=temp.filePath("old.frvm"); QFile o(old); QVERIFY(o.open(QIODevice::WriteOnly)); o.write(QJsonDocument(legacy).toJson()); o.close();
        Project r; QVERIFY(r.load(old,&error));
        QVERIFY(r.timeline.linkAudioOnOpen); QCOMPARE(r.timeline.clips.size(),2); QCOMPARE(r.timeline.clips[0].start,qint64(-1));
        tl::normalize(r.timeline,[](const QString&) { return int64_t(30); });
        QCOMPARE(r.timeline.clip("c2")->start,qint64(10));                                    // right after c1 (10 frames)
        QCOMPARE(tl::duration(r.timeline,[](const QString&) { return int64_t(30); }),int64_t(20));
        // The window opens it the same way.
        MainWindow w; QVERIFY(w.loadProject(old));
        QCOMPARE(w.m_seq.total,int64_t(20)); QCOMPARE(w.m_project.timeline.clip("c2")->start,qint64(10));
        w.m_dirty=false;
    }

    void annotationClipsMoveTrimSplitDuplicateAndLanes() {
        auto stroke=[](const QString& id) { Annotation a; a.id=id; a.type="stroke"; a.points={{.1,.1},{.2,.2}}; a.color=Qt::red; return a; };
        auto text=[](const QString& id) { Annotation a; a.id=id; a.type="text"; a.text="Arc!"; a.x=.5; a.y=.5; a.color=Qt::yellow; return a; };
        Source s; s.id="n"; s.frameCount=40;
        s.annotations[0]={stroke("s1"),stroke("s2")};
        s.annotations[10]={text("t1")};
        s.annotations[20]={};
        QVector<NoteClip> cl=notes::clips(s,40);
        QCOMPARE(cl.size(),2);
        const NoteClip draw=*std::find_if(cl.begin(),cl.end(),[](const NoteClip& n) { return n.kind=="draw"; });
        const NoteClip txt=*std::find_if(cl.begin(),cl.end(),[](const NoteClip& n) { return n.kind=="text"; });
        QCOMPARE(draw.first,0); QCOMPARE(draw.last,9); QCOMPARE(draw.ids.size(),2); QCOMPARE(draw.icon,QString("pencil")); QCOMPARE(draw.lane,0);
        QCOMPARE(txt.first,10); QCOMPARE(txt.last,19); QCOMPARE(txt.icon,QString("text")); QCOMPARE(txt.label,QString("Arc!"));
        // move the text later: it shows only there now
        QVERIFY(notes::move(s,40,txt.key,25,0));
        QVERIFY(s.renderable(15).isEmpty()); QCOMPARE(s.renderable(30).size(),1); QCOMPARE(s.renderable(30)[0].annotation->id,QString("t1"));
        QVERIFY(s.renderable(35).isEmpty()); QCOMPARE(s.renderable(5).size(),2);
        // trim the drawing to five frames
        cl=notes::clips(s,40);
        const QString drawKey=std::find_if(cl.begin(),cl.end(),[](const NoteClip& n) { return n.kind=="draw"; })->key;
        QVERIFY(notes::trim(s,40,drawKey,0,4)); QVERIFY(s.renderable(7).isEmpty()); QCOMPARE(s.renderable(4).size(),2);
        // cut the text clip: two clips, the second one with its own objects
        cl=notes::clips(s,40);
        const QString textKey=std::find_if(cl.begin(),cl.end(),[](const NoteClip& n) { return n.kind=="text"; })->key;
        QString second; QVERIFY(notes::split(s,40,textKey,30,&second));
        cl=notes::clips(s,40); QCOMPARE(cl.size(),3);
        QCOMPARE(s.renderable(31)[0].annotation->text,QString("Arc!")); QVERIFY(s.renderable(31)[0].annotation->id!="t1");
        // a copy over the original is stacked on the next lane and draws on top
        cl=notes::clips(s,40);
        const QString d2=std::find_if(cl.begin(),cl.end(),[](const NoteClip& n) { return n.kind=="draw"; })->key;
        QString copy; QVERIFY(notes::duplicate(s,40,d2,2,&copy));
        cl=notes::clips(s,40);
        const NoteClip dup=*std::find_if(cl.begin(),cl.end(),[&](const NoteClip& n) { return n.key==copy; });
        QCOMPARE(dup.lane,1); QCOMPARE(dup.first,2); QCOMPARE(dup.last,6);
        const auto at3=s.renderable(3); QCOMPARE(at3.size(),4);
        QVERIFY(dup.ids.contains(at3.back().annotation->id));                                     // higher lane = drawn last
        // the lane can be chosen; the original keeps its own
        QVERIFY(notes::move(s,40,copy,2,3)); cl=notes::clips(s,40);
        QCOMPARE(std::find_if(cl.begin(),cl.end(),[&](const NoteClip& n) { return n.key==copy; })->lane,3);
        // colour label, delete
        QVERIFY(notes::setColor(s,40,copy,QColor("#4cb05c"),false));
        cl=notes::clips(s,40); QCOMPARE(std::find_if(cl.begin(),cl.end(),[&](const NoteClip& n) { return n.key==copy; })->color,QColor("#4cb05c"));
        QVERIFY(notes::erase(s,40,{copy})); QCOMPARE(s.renderable(3).size(),2);
        // a new stroke at an existing key joins the clip drawn there
        Annotation more=stroke("s3"); notes::placeNew(s,40,0,more,true); s.annotations[0].append(more);
        cl=notes::clips(s,40); const NoteClip joined=*std::find_if(cl.begin(),cl.end(),[](const NoteClip& n) { return n.kind=="draw" && n.first==0; });
        QCOMPARE(joined.ids.size(),3);
        // 1.0 compatibility: the result is still plain keys with lanes kept in unknown-to-1.0 fields
        const QJsonArray json=annotationsToJson(s.annotations.begin()->second);
        QVERIFY(json[0].toObject().contains("clip")); QVERIFY(json[0].toObject().contains("lane"));
    }

    void multiTrackViewerCompositesAndGaps() {
        MainWindow w; w.resize(1200,820); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.setOnion(false);  // an earlier test leaves onion skin on (saved setting); ghosts would tint the pixels
        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-silhouette.mp4"}); w.importPaths({dir+"/qa-blue-tone.mp4"});
        QCOMPARE(w.m_project.sources.size(),2);
        const QString sil=w.m_project.sources[0].id, blue=w.m_project.sources[1].id;
        w.setSolo(QString());
        QCOMPARE(w.m_project.timeline.videoClipCount(),2);
        const QString blueClip=videoClipOf(w,blue);
        const TimelineClip* bc=w.m_project.timeline.clip(blueClip); QVERIFY(bc && !bc->link.isEmpty());       // its sound came along, linked
        QVERIFY(w.m_project.timeline.clip(bc->link)->isAudio()); QCOMPARE(w.m_project.timeline.clip(bc->link)->start,bc->start);
        // V2 picture-in-picture over V1 (top right, 35%)
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::moveOverwrite(d,tl::withLinks(d,{blueClip}),10-48,1,0,false,w.lengthFn()); }));
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { TimelineClip* c=d.clip(blueClip); c->scale=0.35; c->posX=0.3; c->posY=-0.3; return true; }));
        QCOMPARE(w.m_seq.total,int64_t(48));
        w.goToFrame(20);
        QTRY_VERIFY_WITH_TIMEOUT(w.m_view->m_a.frame && w.m_view->m_above.size()==1 && w.m_view->m_above[0].tex.frame,10000);
        QCOMPARE(w.locate(20).source->id,sil);                                                   // the full frame stays the edited picture
        QCOMPARE(w.m_view->mediaSize(),QSize(320,180));
        QTest::qWait(80);
        QVERIFY(w.m_view->grab().save(dir+"/qa-multitrack-pip.png"));
        QVERIFY2(near(viewPixel(*w.m_view,{256,36}),QColor(0x20,0x60,0xC0),40),qPrintable(viewPixel(*w.m_view,{256,36}).name()));  // V2 on top
        QVERIFY(near(viewPixel(*w.m_view,{40,160}),QColor(0xD8,0xD0,0xC0),30));                 // V1 elsewhere
        QVERIFY(w.m_view->grab().save(dir+"/qa-multitrack-pip.png"));
        // Difference blend, full frame: |blue - beige| everywhere outside the moving block
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { TimelineClip* c=d.clip(blueClip); c->scale=1; c->posX=c->posY=0; c->blend=BlendMode::Difference; return true; }));
        w.goToFrame(21);
        QCOMPARE(w.locate(21).source->id,blue);                                                  // full frame on top is edited now
        QTRY_VERIFY_WITH_TIMEOUT(w.m_view->m_a.frame && w.m_view->m_below.size()==1 && w.m_view->m_below[0].tex.frame,10000);
        QTest::qWait(80);
        QVERIFY2(near(viewPixel(*w.m_view,{300,170}),QColor(0xB8,0x70,0x00),40),qPrintable(viewPixel(*w.m_view,{300,170}).name()));
        QVERIFY(w.m_view->grab().save(dir+"/qa-multitrack-difference.png"));
        // Hide V2: V1 alone again
        w.setTrackState(0,1,TrackState{QString(),false});
        QCOMPARE(w.locate(21).source->id,sil);
        w.setTrackState(0,1,TrackState{});
        // Gaps: lift V1, the first ten frames are empty and black
        const QString silClip=videoClipOf(w,sil);
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::remove(d,{silClip},false,w.lengthFn()); }));
        QCOMPARE(w.m_seq.total,int64_t(34)); QVERIFY(w.m_seq.at(5)->isGap());
        w.goToFrame(5);
        QCOMPARE(w.m_current,int64_t(5)); QVERIFY(!w.m_view->m_a.frame); QCOMPARE(w.m_timeline->currentFrame(),qint64(5));
        w.goToFrame(12); QTRY_VERIFY_WITH_TIMEOUT(w.m_view->m_a.frame!=nullptr,10000);
        // Only the inset is left: it is the edited picture, and its annotations follow its transform.
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { TimelineClip* c=d.clip(blueClip); c->scale=0.35; c->posX=0.3; c->posY=-0.3; c->blend=BlendMode::Normal; return true; }));
        w.goToFrame(12);
        QCOMPARE(w.m_view->primaryRect(),QRectF(200,4.5,112,63));
        const QPointF a0=w.m_view->annoToWidget(0).map(QPointF(0,0)), c0=w.m_view->mediaToWidget().map(QPointF(200,4.5));
        QVERIFY(std::abs(a0.x()-c0.x())<0.5 && std::abs(a0.y()-c0.y())<0.5);
        QCOMPARE(w.m_view->layerMedia(0),QSize(320,180));
        w.undo();
        w.undo(); QCOMPARE(w.m_seq.total,int64_t(48)); QVERIFY(!w.m_seq.at(5)->isGap());
        w.m_dirty=false;
    }

    void sourceTreeDragCopiesToTimelineAndUndo() {
        MainWindow w; w.resize(1400,900); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-media.mp4"});
        const auto ids=w.importPaths({dir+"/qa-blue-tone.mp4",dir+"/qa-audio-loop.mp4"},false);
        QCOMPARE(ids.size(),2);
        w.setSolo(QString()); showEditor(w); w.m_editor->setSnap(true); w.m_editor->setRipple(false);
        QVERIFY(w.m_tree->dragEnabled()); QCOMPARE(w.m_tree->dragDropMode(),QAbstractItemView::DragDrop);
        QCOMPARE(w.m_tree->defaultDropAction(),Qt::CopyAction);
        QModelIndexList indices;
        for (const QString& id : ids)
            for (QTreeWidgetItemIterator it(w.m_tree); *it; ++it)
                if ((*it)->data(0,RoleKind).toString()=="source" && (*it)->data(0,RoleId).toString()==id)
                    indices << w.m_tree->indexFromItem(*it);
        QCOMPARE(indices.size(),2);
        std::unique_ptr<QMimeData> mime(w.m_tree->model()->mimeData(indices));
        QWidget* canvas=w.m_editor->canvas(); const QPoint pt=w.m_editor->trackPoint(0,0,24).toPoint();
        auto sendDrop=[&] {
            QDragEnterEvent enter(pt,Qt::CopyAction|Qt::MoveAction,mime.get(),Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(canvas,&enter); QVERIFY(enter.isAccepted());
            QDragMoveEvent move(pt,Qt::CopyAction|Qt::MoveAction,mime.get(),Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(canvas,&move); QVERIFY(move.isAccepted()); QCOMPARE(move.dropAction(),Qt::CopyAction);
            QDropEvent drop(pt,Qt::CopyAction|Qt::MoveAction,mime.get(),Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(canvas,&drop); QVERIFY(drop.isAccepted()); QCOMPARE(drop.dropAction(),Qt::CopyAction);
        };
        sendDrop(); QCOMPARE(w.m_project.timeline.videoClipCount(),3); QCOMPARE(w.m_project.sources.size(),3);
        QCOMPARE(w.m_project.timeline.clip(videoClipOf(w,ids[0]))->start,qint64(24));
        QCOMPARE(w.m_project.timeline.clip(videoClipOf(w,ids[1]))->start,qint64(48));
        QCOMPARE(w.m_seq.total,int64_t(96));
        w.undo(); QCOMPARE(w.m_project.timeline.videoClipCount(),1); QCOMPARE(w.m_project.sources.size(),3);
        w.redo(); QCOMPARE(w.m_project.timeline.videoClipCount(),3);
        TrackState locked; locked.locked=true; w.setTrackState(0,0,locked);
        QDragEnterEvent enter(pt,Qt::CopyAction,mime.get(),Qt::LeftButton,Qt::NoModifier); QApplication::sendEvent(canvas,&enter);
        QDragMoveEvent move(pt,Qt::CopyAction,mime.get(),Qt::LeftButton,Qt::NoModifier); QApplication::sendEvent(canvas,&move);
        QVERIFY(!move.isAccepted()); QCOMPARE(w.m_project.timeline.videoClipCount(),3);
        // The lower Sources tab uses QListWidget's payload and supports copying out too.
        w.setTrackState(0,0,TrackState{});
        QCOMPARE(w.m_clipList->dragDropMode(),QAbstractItemView::DragDrop);
        mime.reset(w.m_clipList->model()->mimeData({w.m_clipList->model()->index(0,0)}));
        const QPoint next=w.m_editor->trackPoint(0,0,96).toPoint();
        QDragEnterEvent listEnter(next,Qt::CopyAction|Qt::MoveAction,mime.get(),Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&listEnter); QVERIFY(listEnter.isAccepted());
        QDragMoveEvent listMove(next,Qt::CopyAction|Qt::MoveAction,mime.get(),Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&listMove); QVERIFY(listMove.isAccepted());
        w.m_view->setFocus(); QTRY_VERIFY(w.m_view->hasFocus());
        QDropEvent listDrop(next,Qt::CopyAction|Qt::MoveAction,mime.get(),Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&listDrop); QVERIFY(listDrop.isAccepted()); QCOMPARE(listDrop.dropAction(),Qt::CopyAction);
        QCOMPARE(w.m_project.timeline.videoClipCount(),4); QCOMPARE(w.m_project.sources.size(),3);
        QTRY_VERIFY(canvas->hasFocus());
        QTest::keyClick(QApplication::focusWidget(),Qt::Key_Delete);
        QCOMPARE(w.m_project.timeline.videoClipCount(),3);
        w.undo(); QCOMPARE(w.m_project.timeline.videoClipCount(),4);
        w.undo(); QCOMPARE(w.m_project.timeline.videoClipCount(),3);
        w.m_editor->zoomToFit(); QTest::qWait(60);
        QVERIFY(windowShot(w,dir+"/qa-source-drag-drop.png"));
        w.m_dirty=false;
    }

    void mixedFpsTimelineKeepsDurationPitchAndEdits() {
        MainWindow w;
        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-audio-loop.mp4"});
        w.importPaths({dir+"/qa-60-tone.mp4"});
        w.importPaths({dir+"/qa-30-tone.mp4"});
        w.importPaths({dir+"/qa-2997-tone.mp4"});
        w.setSolo(QString());
        const QString id=w.m_project.sources[1].id, uid=videoClipOf(w,id);
        QTRY_VERIFY_WITH_TIMEOUT(w.m_audioClips.count(id),15000);
        const auto len=w.lengthFn(); const auto s=tl::span(*w.m_project.timeline.clip(uid),len);
        QCOMPARE(s.start,int64_t(48)); QCOMPARE(s.count,int64_t(24)); QCOMPARE(s.last(),int64_t(59));
        QCOMPARE(w.locate(60).local,int64_t(30)); QCOMPARE(w.visibleLayers(60).front().local,int64_t(30));
        QCOMPARE(w.m_seq.total,int64_t(121)); // 2 s + 1 s + 1 s + 30/29.97 s (rounded up to 25 frames)
        const auto seq=w.timelineSequence(); QCOMPARE(Sequence::globalIn(*seq.at(60),30),int64_t(60));
        auto pitch=[&](const AudioMix& mix,double time) {
            const int n=12000; std::vector<float> buf(n*2,0); mix.render(time,1.0/48000,n,buf.data());
            int rises=0; for (int i=1;i<n;++i) if (buf[(i-1)*2]<=0 && buf[i*2]>0) ++rises;
            return rises*48000.0/n;
        };
        QVERIFY(std::abs(pitch(*w.timelineMix(),2.2)-880)<8); // previously 352 Hz (24/60 speed)
        QTRY_VERIFY_WITH_TIMEOUT(w.m_audioClips.count(w.m_project.sources[2].id) && w.m_audioClips.count(w.m_project.sources[3].id),15000);
        QVERIFY(std::abs(pitch(*w.timelineMix(),3.2)-660)<8);
        QVERIFY(std::abs(pitch(*w.timelineMix(),4.2)-550)<8);
        const auto pair=tl::withLinks(w.m_project.timeline,{uid});
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::split(d,pair,55,w.lengthFn()); }));
        const auto head=tl::span(*w.m_project.timeline.clip(uid),w.lengthFn()); QCOMPARE(head.count,int64_t(7));
        QCOMPARE(w.locate(60).local,int64_t(30));
        QVERIFY(std::abs(pitch(*w.timelineMix(),2.2)-880)<8); // crosses the fractional source-frame split
        const QString saved=temp.filePath("mixed-rate.frvm"); QString error;
        QVERIFY2(w.m_project.save(saved,&error),qPrintable(error)); Project loaded; QVERIFY(loaded.load(saved,&error));
        QCOMPARE(loaded.timeline.clips,w.m_project.timeline.clips);
        w.undo();
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::trim(d,pair,-1,5,false,w.lengthFn()); }));
        const auto trimmed=tl::span(*w.m_project.timeline.clip(uid),w.lengthFn());
        QCOMPARE(trimmed.count,int64_t(19)); QCOMPARE(trimmed.in,int64_t(12));
        QVERIFY(std::abs(trimmed.timeStart-5.0/24)<1e-6);
        QCOMPARE(w.locate(60).local,int64_t(30));
        w.undo();
        w.setViewFps(30); QCOMPARE(w.m_seq.total,int64_t(151));
        QCOMPARE(w.m_project.timeline.clip(uid)->start,qint64(60)); QCOMPARE(w.locate(75).local,int64_t(30));
        QVERIFY(std::abs(pitch(*w.timelineMix(),2.2)-880)<8);
        w.undo(); QCOMPARE(w.m_project.timeline.fps,24.0); QCOMPARE(w.locate(60).local,int64_t(30));
        w.m_dirty=false;
    }

    void mixedFpsExportPreservesToneAfterCut() {
        MainWindow w; const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-audio-loop.mp4"}); w.importPaths({dir+"/qa-60-tone.mp4"}); w.setSolo(QString());
        const QString first=w.m_project.sources[0].id, second=w.m_project.sources[1].id;
        QTRY_VERIFY_WITH_TIMEOUT(w.m_audioClips.count(first) && w.m_audioClips.count(second),15000);
        const QString uid=videoClipOf(w,second);
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::split(d,tl::withLinks(d,{uid}),55,w.lengthFn()); }));
        ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=0; job.last=71; job.fps=24;
        job.format=ExportJob::Format::Mp4H264; job.output=dir+"/qa-mixed-fps-export.mp4";
        job.timeline=true; job.canvas=w.canvasSize(); job.timelineFps=24; job.mix=w.timelineMix();
        for (int64_t g=0;g<=job.last;++g) {
            std::vector<ExportJob::Layer> frame;
            for (const auto& p : w.visibleLayers(g)) frame.push_back({p.clip->sourceId,p.local,p.rect,p.clip->opacity,p.clip->blend,p.clip->uid==w.m_seq.at(g)->clipId});
            job.layers.push_back(frame);
        }
        std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString error;
        QVERIFY2(runExport(job,done,cancel,&error),qPrintable(error)); QCOMPARE(done.load(),int64_t(72));
        const auto out=AudioClip::decode(job.output,&error); QVERIFY2(out!=nullptr,qPrintable(error));
        auto pitch=[&](double time) {
            const int begin=int((time-out->startTime)*out->rate), n=12000; int rises=0;
            for (int i=begin+1;i<begin+n;++i) if (out->pcm[size_t(i-1)*2]<=0 && out->pcm[size_t(i)*2]>0) ++rises;
            return rises*out->rate/double(n);
        };
        QVERIFY(std::abs(pitch(.2)-440)<8); QVERIFY(std::abs(pitch(2.2)-880)<8);
        QVERIFY(std::abs(out->duration()-3.0)<.06);
        w.m_dirty=false;
    }

    void variableFpsUsesElapsedTimeAndExactSplit() {
        auto info=std::make_shared<MediaInfo>(); info->frameCount=6; info->fps=6; info->variableFrameRate=true;
        info->frameTimes={1.0,1.05,1.2,1.3,1.65,1.8};
        SourceTiming t(6); t.info=info; t.fps=24;
        const tl::LengthFn len=[t](const QString&) { return t; };
        TimelineDoc d; TimelineClip c=TimelineClip::of("vfr"); c.start=0; d.clips<<c;
        const auto s=tl::span(c,len); QCOMPARE(s.count,int64_t(24)); // 0.9667 s rounds up
        const auto seq=tl::primary(d,len,{}); QCOMPARE(seq.at(7)->sourceFrame(7),int64_t(2));
        QCOMPARE(tl::layersAt(d,7,len,{}).front().local,int64_t(2));
        QVERIFY(tl::split(d,{c.uid},7,len)); QCOMPARE(tl::duration(d,len),int64_t(24));
        QCOMPARE(tl::layersAt(d,8,len,{}).front().local,int64_t(3));
        QVERIFY(std::abs(d.clips[0].sourceEnd-(1+7.0/24))<1e-6);
    }

    void timelineSoundMixGainMuteSoloFades() {
        // The mixer on its own: constant 0.5 in, gain and fades out.
        auto pcm=std::make_shared<AudioClip>(); pcm->pcm.assign(size_t(AudioClip::kRate)*2*2,16384); pcm->startTime=0;
        AudioMix mix; mix.fps=24;
        AudioMix::Item it; it.pcm=pcm; it.start=0; it.count=24; for (int k=0;k<=24;++k) it.times.push_back(k/24.0); it.gain=1.0;
        mix.items.push_back(it);
        std::vector<float> buf(4800*2,0.f); mix.render(0.5,1.0/48000,4800,buf.data()); QVERIFY(std::abs(buf[100]-0.5f)<0.01f);
        mix.items[0].gain=dbToGain(-6.0206); std::fill(buf.begin(),buf.end(),0.f); mix.render(0.5,1.0/48000,4800,buf.data()); QVERIFY(std::abs(buf[100]-0.25f)<0.01f);
        mix.items[0].gain=1.0; mix.items[0].fadeIn=12; std::fill(buf.begin(),buf.end(),0.f); mix.render(0.25,1.0/48000,1,buf.data()); QVERIFY(std::abs(buf[0]-0.25f)<0.02f);
        std::fill(buf.begin(),buf.end(),0.f); mix.render(1.5,1.0/48000,10,buf.data()); QCOMPARE(buf[0],0.f);  // after the clip: silence
        // In the window: sound clips, track mute / solo, clip gain, waveform peaks.
        MainWindow w;
        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-audio-loop.mp4"}); w.importPaths({dir+"/qa-blue-tone.mp4"});
        const QString loop=w.m_project.sources[0].id, tone=w.m_project.sources[1].id;
        w.setSolo(QString());
        QTRY_VERIFY_WITH_TIMEOUT(w.m_audioClips.count(loop) && w.m_audioClips.count(tone),15000);
        QVERIFY(w.m_peaks.count(loop)); QCOMPARE(w.m_peaks.at(loop).size(),qsizetype(48*TimelineEditor::kPeakBins));
        QVERIFY(*std::max_element(w.m_peaks.at(loop).begin(),w.m_peaks.at(loop).end())>0.2f);       // 440 Hz at 1/8 amplitude
        QCOMPARE(int(w.timelineMix()->items.size()),2);
        // the tone's sound on A2, independent of its picture
        QString toneSound; for (const TimelineClip& c : w.m_project.timeline.clips) if (c.isAudio() && c.sourceId==tone) toneSound=c.uid;
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::moveOverwrite(d,{toneSound},-48,0,1,false,w.lengthFn()); }));
        QCOMPARE(w.m_project.timeline.clip(toneSound)->track,1); QCOMPARE(w.m_project.timeline.clip(toneSound)->start,qint64(0));
        QCOMPARE(w.m_project.timeline.clip(videoClipOf(w,tone))->start,qint64(48));            // the picture stayed
        w.setTrackState(1,0,TrackState{QString(),false});                                       // mute A1
        QCOMPARE(int(w.timelineMix()->items.size()),1);
        w.setTrackState(1,0,TrackState{});
        TrackState solo; solo.solo=true; w.setTrackState(1,1,solo);                             // solo A2
        QCOMPARE(int(w.timelineMix()->items.size()),1); QCOMPARE(w.timelineMix()->items[0].pcm,std::shared_ptr<const AudioClip>(w.m_audioClips.at(tone)));
        w.setTrackState(1,1,TrackState{});
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { d.clip(toneSound)->gainDb=-6; d.clip(toneSound)->muted=false; return true; }));
        bool found=false; for (const auto& i : w.timelineMix()->items) if (i.pcm==w.m_audioClips.at(tone)) { found=true; QVERIFY(std::abs(i.gain-0.501)<0.01); }
        QVERIFY(found);
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { d.clip(toneSound)->muted=true; return true; }));
        QCOMPARE(int(w.timelineMix()->items.size()),1);
        // Export: the mix is what is written.
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { d.clip(toneSound)->muted=false; return true; }));
        ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=0; job.last=w.m_seq.total-1; job.fps=24;
        job.format=ExportJob::Format::Mp4H264; job.output=temp.filePath("mix.mp4"); job.audioClips=w.m_audioClips;
        job.timeline=true; job.canvas=w.canvasSize(); job.timelineFps=24; job.mix=w.timelineMix();
        for (int64_t g=job.first; g<=job.last; ++g) {
            std::vector<ExportJob::Layer> frame;
            for (const auto& p : w.visibleLayers(g)) frame.push_back({p.clip->sourceId,p.local,p.rect,p.clip->opacity,p.clip->blend,w.m_seq.at(g) && p.clip->uid==w.m_seq.at(g)->clipId});
            job.layers.push_back(frame);
        }
        std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString error;
        QVERIFY2(runExport(job,done,cancel,&error),qPrintable(error));
        const auto out=AudioClip::decode(job.output,&error); QVERIFY(out);
        auto rms=[&](double t0,double t1) { double sum=0; int64_t n=0; for (int64_t i=int64_t(t0*48000); i<int64_t(t1*48000) && i<out->frames(); ++i,++n) sum+=std::pow(out->pcm[size_t(i)*2]/32768.0,2); return n? std::sqrt(sum/n):0.0; };
        QVERIFY2(rms(0.1,0.9)>0.05,qPrintable(QString::number(rms(0.1,0.9))));                  // 440 Hz + 880 Hz under the first second
        QVERIFY(rms(2.2,2.9)<0.2);                                                               // only the loop's tail remains (it ends at 2 s)
        w.m_dirty=false;
    }

    void silhouetteFiltersCpuAndGpu() {
        // CPU (export / verification): a dark block on a light background.
        QImage frame(320,180,QImage::Format_RGB32); frame.fill(QColor(0xD8,0xD0,0xC0));
        QPainter(&frame).fillRect(QRect(100,60,40,60),QColor(0x30,0x28,0x20));
        AnalysisFilter f; f.mode=AnalysisFilter::Mode::Silhouette;
        const double thr=analysis::otsu(frame); QVERIFY(thr>0.2 && thr<0.75);
        QImage out=analysis::apply(frame,f,thr);
        QVERIFY(near(out.pixelColor(120,90),f.ink,8)); QVERIFY(near(out.pixelColor(10,10),f.paper,8));
        QVector<QImage> shots;
        for (int x : {20,80,140,200,260}) { QImage s=frame.copy(); s.fill(QColor(0xD8,0xD0,0xC0)); QPainter(&s).fillRect(QRect(x,60,40,60),QColor(0x30,0x28,0x20)); shots<<s; }
        const QImage plate=analysis::backgroundPlate(shots); QVERIFY(near(plate.pixelColor(110,90),QColor(0xD8,0xD0,0xC0),4));  // the walker is gone
        f.mode=AnalysisFilter::Mode::MovingSilhouette; out=analysis::apply(frame,f,f.threshold(),plate);
        QVERIFY(near(out.pixelColor(120,90),f.ink,8)); QVERIFY(near(out.pixelColor(250,30),f.paper,8));
        f.mode=AnalysisFilter::Mode::Edges; out=analysis::apply(frame,f,f.threshold());
        QVERIFY(near(out.pixelColor(100,90),f.ink,60)); QVERIFY(near(out.pixelColor(120,90),f.paper,8));
        QImage prev=frame.copy(); prev.fill(QColor(0xD8,0xD0,0xC0)); QPainter(&prev).fillRect(QRect(96,60,40,60),QColor(0x30,0x28,0x20));
        f.mode=AnalysisFilter::Mode::MotionHighlight; out=analysis::apply(frame,f,f.threshold(),prev);
        QVERIFY(near(out.pixelColor(138,90),f.accent,40)); QVERIFY(!near(out.pixelColor(120,90),f.accent,60));
        f.mode=AnalysisFilter::Mode::Notan; out=analysis::apply(frame,f,thr); QVERIFY(near(out.pixelColor(120,90),f.ink,4));
        // GPU (viewer): the same picture through the shader.
        MainWindow w; w.resize(1100,760); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.setOnion(false);
        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-silhouette.mp4"});
        const QString id=w.m_project.sources[0].id;
        w.goToFrame(24); QTRY_VERIFY_WITH_TIMEOUT(w.m_view->m_a.frame!=nullptr,10000);
        w.setFilterMode(AnalysisFilter::Mode::Silhouette);
        QTRY_VERIFY(w.m_otsu.contains(id));
        QTest::qWait(60);
        QVERIFY(w.m_view->grab().save(dir+"/qa-filter-silhouette.png"));
        // block at frame 24: x = 20 + 100 * 1 s
        QVERIFY2(near(viewPixel(*w.m_view,{140,90}),w.m_filter.ink,30),qPrintable(viewPixel(*w.m_view,{140,90}).name()));
        QVERIFY2(near(viewPixel(*w.m_view,{30,20}),w.m_filter.paper,30),qPrintable(viewPixel(*w.m_view,{30,20}).name()));
        QVERIFY(w.m_view->grab().save(dir+"/qa-filter-silhouette.png"));
        w.setFilterMode(AnalysisFilter::Mode::MovingSilhouette);
        QTRY_VERIFY_WITH_TIMEOUT(w.m_plates.contains(id),20000);
        QTest::qWait(80);
        QVERIFY2(near(viewPixel(*w.m_view,{140,90}),w.m_filter.ink,40),qPrintable(viewPixel(*w.m_view,{140,90}).name()));
        QVERIFY2(near(viewPixel(*w.m_view,{280,160}),w.m_filter.paper,30),qPrintable(viewPixel(*w.m_view,{280,160}).name()));
        QVERIFY(w.m_view->grab().save(dir+"/qa-filter-moving.png"));
        w.setFilterMode(AnalysisFilter::Mode::MotionHighlight);
        QTRY_VERIFY_WITH_TIMEOUT(w.m_view->m_aRef.frame!=nullptr,10000);
        QTest::qWait(60);
        QVERIFY2(near(viewPixel(*w.m_view,{158,90}),w.m_filter.accent,70),qPrintable(viewPixel(*w.m_view,{158,90}).name()));  // leading edge moved
        QVERIFY(w.m_view->grab().save(dir+"/qa-filter-motion.png"));
        w.setFilterMode(AnalysisFilter::Mode::Edges); QTest::qWait(60);
        QVERIFY(w.m_view->grab().save(dir+"/qa-filter-edges.png"));
        // Export with the filter burned in matches the viewer.
        ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=24; job.last=24; job.fps=24;
        job.format=ExportJob::Format::PngSequence; job.output=temp.filePath("filter/frame");
        w.setFilterMode(AnalysisFilter::Mode::Silhouette); job.filter=w.m_filter; job.filterThreshold=w.effectiveThreshold();
        std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString error;
        QVERIFY2(runExport(job,done,cancel,&error),qPrintable(error));
        const QImage png(temp.filePath("filter/frame_0000.png"));
        QVERIFY(near(png.pixelColor(140,90),w.m_filter.ink,30)); QVERIFY(near(png.pixelColor(30,20),w.m_filter.paper,30));
        w.setFilterMode(AnalysisFilter::Mode::None);
        w.m_dirty=false;
    }

    void timelineDeleteUsesRealFocusAndRespectsNoteLocks() {
        MainWindow w; w.resize(1400,950); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.activateWindow(); QTRY_VERIFY(w.isActiveWindow());
        w.createCanvas("Delete A",{320,180},24,24); w.createCanvas("Delete B",{320,180},24,24); w.setSolo(QString());
        const QString first=w.m_project.sources[0].id;
        w.goToFrame(0); w.onAnnotationCreated(rect("delete-note"));
        showEditor(w); w.m_editor->setRipple(false); w.m_editor->setSnap(false);
        QWidget* canvas=w.m_editor->canvas();
        const QString uid=videoClipOrder(w)[0], next=videoClipOrder(w)[1];
        QTest::mouseClick(canvas,Qt::LeftButton,{},w.m_editor->clipPoint(uid,.5).toPoint());
        QTRY_VERIFY(canvas->hasFocus()); QCOMPARE(w.m_editor->selectedClip(),uid);
        QTest::keyClick(QApplication::focusWidget(),Qt::Key_Delete,Qt::KeypadModifier);
        QVERIFY(!w.m_project.timeline.clip(uid)); QCOMPARE(w.m_project.timeline.clip(next)->start,qint64(24));
        w.undo();
        QTest::mouseClick(canvas,Qt::LeftButton,{},w.m_editor->clipPoint(uid,.5).toPoint());
        // Menu/global Delete must use the same timeline context, even when invoked directly.
        w.deleteContextual(); QVERIFY(!w.m_project.timeline.clip(uid)); w.undo();
        QTest::mouseClick(canvas,Qt::LeftButton,{},w.m_editor->clipPoint(uid,.5).toPoint());
        QTest::keyClick(QApplication::focusWidget(),Qt::Key_Delete,Qt::ShiftModifier);
        QCOMPARE(w.m_project.timeline.clip(next)->start,qint64(0)); w.undo();
        const auto note=notes::clips(*w.m_project.find(first),24).front();
        auto clickNote=[&] { QTest::mouseClick(canvas,Qt::LeftButton,{},w.m_editor->notePoint(first,note.key,.5).toPoint()); };
        clickNote(); QTRY_VERIFY(canvas->hasFocus()); QCOMPARE(w.m_editor->selectedNoteKey(),note.key);
        TrackState locked; locked.locked=true; w.setTrackState(2,note.lane,locked);
        QTest::keyClick(QApplication::focusWidget(),Qt::Key_Delete); QVERIFY(!notes::clips(*w.m_project.find(first),24).isEmpty());
        w.setTrackState(2,note.lane,TrackState{}); clickNote();
        QTest::keyClick(QApplication::focusWidget(),Qt::Key_Delete);
        QVERIFY(notes::clips(*w.m_project.find(first),24).isEmpty()); QCOMPARE(w.m_project.timeline.videoClipCount(),2);
        w.undo(); QVERIFY(!notes::clips(*w.m_project.find(first),24).isEmpty());
        // Viewer Delete continues to delete annotations, leaving timeline media alone.
        w.m_view->setFocus(); w.m_view->setSelection({"delete-note"}); w.deleteContextual();
        QCOMPARE(w.m_project.timeline.videoClipCount(),2);
        w.m_dirty=false;
    }

    void annotationLaneMouseResizePersistsAndResets() {
        QSettings settings; const QVariant before=settings.value("timeline/noteLaneHeights");
        const auto restore=qScopeGuard([&] { if (before.isValid()) settings.setValue("timeline/noteLaneHeights",before); else settings.remove("timeline/noteLaneHeights"); });
        settings.remove("timeline/noteLaneHeights");
        TimelineEditor editor; editor.resize(1100,850);
        TimelineDoc doc; doc.noteTracks << TrackState{};
        editor.setModel(doc,{},"Annotation lane resize"); editor.show(); QVERIFY(QTest::qWaitForWindowExposed(&editor));
        QWidget* canvas=editor.canvas();
        auto boundary=[&](int lane) { const auto p=editor.trackPoint(2,lane,0); return QPointF(45,p.y()+editor.annotationLaneHeight(lane)/2.0); };
        QCOMPARE(editor.annotationLaneHeight(0),40); QCOMPARE(editor.annotationLaneHeight(1),40);
        const double videoBefore=editor.trackPoint(0,0,0).y();
        QTest::mouseMove(canvas,boundary(1).toPoint()); QTRY_COMPARE(canvas->cursor().shape(),Qt::SizeVerCursor);
        dragOn(canvas,boundary(1),boundary(1)+QPointF(0,60));
        QCOMPARE(editor.annotationLaneHeight(1),100); QCOMPARE(editor.annotationLaneHeight(0),40);
        QCOMPARE(editor.trackPoint(0,0,0).y(),videoBefore+60); QVERIFY(editor.doc().sameLayout(doc));
        { TimelineEditor reopened; QCOMPARE(reopened.annotationLaneHeight(1),100); QCOMPARE(reopened.annotationLaneHeight(0),40); }
        dragOn(canvas,boundary(0),boundary(0)-QPointF(0,200)); QCOMPARE(editor.annotationLaneHeight(0),24);
        dragOn(canvas,boundary(0),boundary(0)+QPointF(0,500)); QCOMPARE(editor.annotationLaneHeight(0),240);
        QTest::mouseDClick(canvas,Qt::LeftButton,{},boundary(0).toPoint()); QCOMPARE(editor.annotationLaneHeight(0),40);
        { TimelineEditor reopened; QCOMPARE(reopened.annotationLaneHeight(0),40); QCOMPARE(reopened.annotationLaneHeight(1),100); }
        editor.resize(1100,320); QTest::qWait(40);
        dragOn(canvas,boundary(1),boundary(1)+QPointF(0,100));
        QVERIFY(editor.m_vscroll->maximum()>0); // growing lanes updates the scrollable content
        QVERIFY(editor.grab().save(QApplication::applicationDirPath()+"/qa-resizable-note-lanes.png"));
    }

    void timelineEditorMouseKeysAndUndo() {
        MainWindow w; w.resize(1500,950); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Shot A",{160,90},48,24); w.createCanvas("Shot B",{160,90},24,24); w.setSolo(QString());
        showEditor(w);
        w.m_editor->setSnap(false); w.m_editor->setRipple(false); w.m_editor->setTool(TimelineEditor::Tool::Select);
        QWidget* c=w.m_editor->canvas(); QVERIFY(c);
        const QString b=videoClipOrder(w)[1];
        // drag B twelve frames later: a gap opens before it
        const double fx=w.m_editor->trackPoint(0,0,60).x()-w.m_editor->trackPoint(0,0,48).x();
        const QPointF grab=w.m_editor->clipPoint(b,0.5);
        dragOn(c,grab,grab+QPointF(fx,0));
        QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(60)); QCOMPARE(w.m_seq.total,int64_t(84)); QVERIFY(w.m_seq.at(50)->isGap());
        w.undo(); QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(48));
        // drag B up onto a new V2 (above the top video track)
        const QPointF up=w.m_editor->clipPoint(b,0.5);
        dragOn(c,up,QPointF(up.x(),w.m_editor->trackPoint(2,0,0).y()));
        QCOMPARE(w.m_project.timeline.clip(b)->track,1); QCOMPARE(w.m_project.timeline.videoTracks.size(),2);
        w.undo(); QCOMPARE(w.m_project.timeline.clip(b)->track,0);
        // trim B's head by 4 frames (no ripple): its In moves, it stays put otherwise
        const double fx4=w.m_editor->trackPoint(0,0,52).x()-w.m_editor->trackPoint(0,0,48).x();
        const QPointF head=w.m_editor->clipPoint(b,0);
        dragOn(c,head,head+QPointF(fx4,0));
        QCOMPARE(w.m_project.timeline.clip(b)->in,4); QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(52));
        w.undo();
        // blade: click A at frame 20
        const QString a=videoClipOrder(w)[0];
        w.m_editor->setTool(TimelineEditor::Tool::Blade);
        const QPointF cut=w.m_editor->trackPoint(0,0,20)-QPointF((w.m_editor->trackPoint(0,0,21).x()-w.m_editor->trackPoint(0,0,20).x())/2,0);
        press(c,cut); release(c,cut);
        QCOMPARE(w.m_project.timeline.videoClipCount(),3); QCOMPARE(w.m_project.timeline.clip(a)->out,19);
        w.m_editor->setTool(TimelineEditor::Tool::Select);
        // Delete lifts (gap stays), Shift+Delete ripples
        const QString tail=videoClipOrder(w)[1];
        const QPointF t=w.m_editor->clipPoint(tail,0.5); press(c,t); release(c,t);
        QCOMPARE(w.m_editor->selectedClips(),QStringList{tail});
        key(c,Qt::Key_Delete);
        QCOMPARE(w.m_project.timeline.videoClipCount(),2); QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(48)); QVERIFY(w.m_seq.at(30)->isGap());
        w.undo();
        const QPointF t2=w.m_editor->clipPoint(tail,0.5); press(c,t2); release(c,t2);
        key(c,Qt::Key_Delete,Qt::ShiftModifier);
        QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(20)); QCOMPARE(w.m_seq.total,int64_t(44));
        w.undo(); QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(48));
        // keys while the timeline has focus
        key(c,Qt::Key_S); QVERIFY(w.m_editor->snap()); key(c,Qt::Key_S); QVERIFY(!w.m_editor->snap());
        key(c,Qt::Key_B); QCOMPARE(w.m_editor->tool(),TimelineEditor::Tool::Blade); key(c,Qt::Key_V); QCOMPARE(w.m_editor->tool(),TimelineEditor::Tool::Select);
        // nudge with Alt+arrow, disable with D
        const QPointF nb=w.m_editor->clipPoint(b,0.5); press(c,nb); release(c,nb);
        key(c,Qt::Key_Right,Qt::AltModifier); QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(49));
        key(c,Qt::Key_D); QVERIFY(!w.m_project.timeline.clip(b)->enabled); QVERIFY(w.m_seq.at(55)->isGap());
        w.undo(); w.undo(); QVERIFY(w.m_project.timeline.clip(b)->enabled); QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(48));
        // copy / paste at the playhead
        press(c,w.m_editor->clipPoint(b,0.5)); release(c,w.m_editor->clipPoint(b,0.5)); w.m_editor->setCurrent(72);
        key(c,Qt::Key_C,Qt::ControlModifier); key(c,Qt::Key_V,Qt::ControlModifier);
        QCOMPARE(w.m_project.timeline.videoClipCount(),4); QCOMPARE(w.m_seq.total,int64_t(96));
        // ripple mode: dragging a clip earlier reorders
        w.undo(); w.m_editor->setRipple(true);
        const QPointF rb=w.m_editor->clipPoint(b,0.5);
        dragOn(c,rb,QPointF(w.m_editor->trackPoint(0,0,1).x(),rb.y()));
        QCOMPARE(w.m_project.timeline.clip(b)->start,qint64(0)); QCOMPARE(w.m_seq.total,int64_t(72));
        w.m_editor->setRipple(false);
        QVERIFY(windowShot(w,QApplication::applicationDirPath()+"/qa-timeline-multitrack.png"));
        w.m_dirty=false;
    }

    void annotationLanesInEditorAndViewer() {
        MainWindow w; w.resize(1400,900); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Notes",{320,180},40,24); w.setSolo(QString());
        const QString id=w.m_project.sources[0].id;
        w.goToFrame(0); w.onAnnotationCreated(rect("r1"));
        w.m_continueDrawing=true; w.goToFrame(10); w.onAnnotationCreated(rect("r2")); w.m_continueDrawing=false;
        QVector<NoteClip> cl=notes::clips(*w.m_project.find(id),40);
        QCOMPARE(cl.size(),2);
        const NoteClip first=cl[0].first==0 ? cl[0] : cl[1], second=cl[0].first==0 ? cl[1] : cl[0];
        QCOMPARE(first.lane,0); QCOMPARE(second.lane,1); QCOMPARE(first.icon,QString("rect"));
        QVERIFY(w.m_reviewKeys.contains(0) && w.m_reviewKeys.contains(10));                      // red markers on the scrub bar stay
        showEditor(w); w.m_editor->setSnap(false);
        const QPointF block=w.m_editor->notePoint(id,second.key,0.5); QVERIFY(!block.isNull());
        // hide lane N2: r2 disappears from the viewer, r1 stays
        w.goToFrame(15);
        // drawn on the picture: the rectangle's left edge (x = 0.12) is red
        w.m_view->setShowAnnotations(true); QTest::qWait(40);
        const QColor edge=viewPixel(*w.m_view,{0.12*320,0.32*180});
        QVERIFY2(edge.red()>150 && edge.green()<90,qPrintable(edge.name()));
        auto ids=[&] { QStringList out; for (const auto& i : w.m_view->m_layers[0]) out<<i.annotation.id; return out; };
        QCOMPARE(ids(),QStringList({"r1","r2"}));
        w.setTrackState(2,1,TrackState{QString(),false}); QCOMPARE(ids(),QStringList({"r1"}));
        w.setTrackState(2,1,TrackState{});
        // drag the r2 block five frames later in the timeline
        QWidget* c=w.m_editor->canvas();
        const double fx=w.m_editor->trackPoint(0,0,15).x()-w.m_editor->trackPoint(0,0,10).x();
        dragOn(c,block,block+QPointF(fx,0));
        QVERIFY(w.m_project.find(id)->renderable(12).size()==1); QCOMPARE(w.m_project.find(id)->renderable(16).size(),2);
        w.undo(); QCOMPARE(w.m_project.find(id)->renderable(12).size(),2);
        // trim r1 with its tail handle to end at frame 5
        cl=notes::clips(*w.m_project.find(id),40);
        const NoteClip r1=*std::find_if(cl.begin(),cl.end(),[](const NoteClip& n) { return n.first==0; });
        const QPointF tailPt=w.m_editor->notePoint(id,r1.key,1);
        const QPointF to(w.m_editor->trackPoint(0,0,6).x()-(w.m_editor->trackPoint(0,0,6).x()-w.m_editor->trackPoint(0,0,5).x())/2,tailPt.y());
        dragOn(c,tailPt,to);
        QVERIFY(w.m_project.find(id)->renderable(8).size()<=1); QCOMPARE(w.m_project.find(id)->renderable(3).size(),1);
        // clicking a block selects its objects in the viewer
        w.undo();
        const QPointF sel=w.m_editor->notePoint(id,r1.key,0.2); press(c,sel); release(c,sel);
        QCOMPARE(w.m_view->selectedIds(),QStringList({"r1"}));
        QVERIFY(windowShot(w,QApplication::applicationDirPath()+"/qa-annotation-lanes.png"));
        w.m_dirty=false;
    }

    void editPointsShuttleMarkAndGapPlayback() {
        MainWindow w; w.createCanvas("A",{64,48},48,24); w.createCanvas("B",{64,48},24,24); w.setSolo(QString());
        w.goToFrame(0); w.jumpEditPoint(1); QCOMPARE(w.m_current,int64_t(48)); w.jumpEditPoint(-1); QCOMPARE(w.m_current,int64_t(0));
        w.goToFrame(50); w.markClip(); QCOMPARE(w.m_project.timeline.loopIn,48); QCOMPARE(w.m_project.timeline.loopOut,71); QVERIFY(w.m_project.timeline.loopEnabled);
        w.clearLoop();
        w.goToFrame(60); w.shuttle(-1); QTRY_VERIFY_WITH_TIMEOUT(w.m_current<56,3000); w.shuttle(0); QVERIFY(!w.m_shuttleTimer.isActive());
        w.shuttle(-1); w.shuttle(-1); QCOMPARE(w.m_shuttle,-2); w.togglePlay(); QCOMPARE(w.m_shuttle,0);
        // playback runs through an empty stretch
        const QString a=videoClipOrder(w)[0];
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::remove(d,{a},false,w.lengthFn()); }));
        w.goToFrame(0); w.togglePlay(); QVERIFY(w.m_playing);
        QTRY_VERIFY_WITH_TIMEOUT(w.m_current>48,5000);
        w.stopPlayback();
        w.m_dirty=false;
    }

    void mcpTimelineAnnotationClipsAndFilterTools() {
        MainWindow w; w.createCanvas("AI",{320,180},30,24); w.createCanvas("AI2",{320,180},20,24); w.setSolo(QString());
        QString error;
        QJsonObject list=w.runTool("timeline",{{"action","list"}},&error).toObject(); QVERIFY(error.isEmpty());
        QCOMPARE(list["clips"].toArray().size(),2); QCOMPARE(list["video_tracks"].toArray().size(),1);
        const QString second=list["clips"].toArray()[1].toObject()["clip_uid"].toString();
        list=w.runTool("timeline",{{"action","place"},{"clip_uid",second},{"frame",40},{"track",1}},&error).toObject(); QVERIFY2(error.isEmpty(),qPrintable(error));
        QCOMPARE(w.m_project.timeline.clip(second)->start,qint64(40)); QCOMPARE(w.m_project.timeline.clip(second)->track,1);
        w.runTool("timeline",{{"action","set"},{"clip_uid",second},{"opacity",0.5},{"blend","difference"}},&error); QVERIFY(error.isEmpty());
        QCOMPARE(w.m_project.timeline.clip(second)->opacity,0.5); QCOMPARE(w.m_project.timeline.clip(second)->blend,BlendMode::Difference);
        w.runTool("timeline",{{"action","place"},{"clip_uid",second},{"frame",40},{"track",0}},&error);
        w.runTool("timeline",{{"action","close_gap"},{"frame",35},{"track",0}},&error); QVERIFY2(error.isEmpty(),qPrintable(error));
        QCOMPARE(w.m_project.timeline.clip(second)->start,qint64(30));
        w.undo(); QCOMPARE(w.m_project.timeline.clip(second)->start,qint64(40));                 // AI edits are undoable
        w.goToFrame(2); w.onAnnotationCreated(rect("ai-note"));
        const QJsonObject notesList=w.runTool("annotation_clips",{{"action","list"}},&error).toObject(); QVERIFY(error.isEmpty());
        QCOMPARE(notesList["clips"].toArray().size(),1);
        const QString key=notesList["clips"].toArray()[0].toObject()["key"].toString();
        w.runTool("annotation_clips",{{"action","trim"},{"key",key},{"first",2},{"last",6}},&error); QVERIFY2(error.isEmpty(),qPrintable(error));
        QVERIFY(w.m_project.sources[0].renderable(8).isEmpty()); QCOMPARE(w.m_project.sources[0].renderable(5).size(),1);
        const QJsonObject filter=w.runTool("set_filter",{{"mode","silhouette"},{"threshold",0.4}},&error).toObject(); QVERIFY(error.isEmpty());
        QCOMPARE(w.m_filter.mode,AnalysisFilter::Mode::Silhouette); QCOMPARE(filter["threshold"].toDouble(),0.4);
        w.runTool("set_filter",{{"mode","none"}},&error); QVERIFY(!w.m_filter.enabled());
        QVERIFY(w.runTool("timeline",{{"action","bogus"}},&error).isNull());
        w.m_dirty=false;
    }

    void timelineExportComposesTracks() {
        MainWindow w; w.resize(1000,700);
        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-silhouette.mp4"}); w.importPaths({dir+"/qa-blue-tone.mp4"});
        const QString blue=w.m_project.sources[1].id; w.setSolo(QString());
        const QString blueClip=videoClipOf(w,blue);
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::moveOverwrite(d,tl::withLinks(d,{blueClip}),-48,1,0,false,w.lengthFn()); }));
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { TimelineClip* c=d.clip(blueClip); c->scale=0.35; c->posX=0.3; c->posY=-0.3; return true; }));
        ExportJob job; job.project=w.m_project; job.sequence=w.m_seq; job.first=5; job.last=6; job.fps=24;
        job.format=ExportJob::Format::PngSequence; job.output=temp.filePath("layers/frame");
        job.timeline=true; job.canvas=w.canvasSize(); job.timelineFps=24;
        for (int64_t g=job.first; g<=job.last; ++g) {
            std::vector<ExportJob::Layer> frame;
            for (const auto& p : w.visibleLayers(g)) frame.push_back({p.clip->sourceId,p.local,p.rect,p.clip->opacity,p.clip->blend,p.clip->uid==w.m_seq.at(g)->clipId});
            job.layers.push_back(frame);
        }
        std::atomic<int64_t> done{0}; std::atomic<bool> cancel{false}; QString error;
        QVERIFY2(runExport(job,done,cancel,&error),qPrintable(error));
        const QImage png(temp.filePath("layers/frame_0000.png")); QCOMPARE(png.size(),QSize(320,180));
        QVERIFY(near(png.pixelColor(256,36),QColor(0x20,0x60,0xC0),30));                         // V2 inset on top
        QVERIFY(near(png.pixelColor(40,160),QColor(0xD8,0xD0,0xC0),30));                          // V1 behind it
        w.m_dirty=false;
    }

    void qaShowcaseTimeline() {
        // A realistic edit for the QA sheet: picture + sound, an inset on V2 with its sound on A2,
        // annotation clips of every kind on their lanes, a gap, and the silhouette filter.
        MainWindow w; w.resize(1600,1000); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.setOnion(false);
        const QString dir=QApplication::applicationDirPath();
        w.importPaths({dir+"/qa-audio-loop.mp4"}); w.importPaths({dir+"/qa-silhouette.mp4"}); w.importPaths({dir+"/qa-blue-tone.mp4"});
        const QString loop=w.m_project.sources[0].id, sil=w.m_project.sources[1].id, blue=w.m_project.sources[2].id;
        w.setSolo(QString());
        QTRY_VERIFY_WITH_TIMEOUT(w.m_audioClips.count(loop) && w.m_audioClips.count(blue),15000);
        const QString blueClip=videoClipOf(w,blue), silClip=videoClipOf(w,sil);
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::moveOverwrite(d,tl::withLinks(d,{blueClip}),30-96,1,1,false,w.lengthFn()); }));
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { TimelineClip* c=d.clip(blueClip); c->scale=0.35; c->posX=0.3; c->posY=-0.3; c->name="Ref inset"; return true; }));
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { return tl::moveOverwrite(d,{silClip},12,0,0,false,w.lengthFn()); }));  // a gap before it
        QString blueSound; for (const TimelineClip& c : w.m_project.timeline.clips) if (c.isAudio() && c.sourceId==blue) blueSound=c.uid;
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { d.clip(blueSound)->gainDb=-6; d.clip(blueSound)->fadeIn=6; d.clip(blueSound)->fadeOut=6; return true; }));
        // annotations on the first clip: a drawing, a text, then shapes drawn over them
        Annotation stroke; stroke.id="qa-stroke"; stroke.type="stroke"; stroke.color=QColor(0xe5,0x48,0x3e); stroke.size=4;
        for (int i=0;i<20;++i) stroke.points<<QPointF(.2+i*.02,.6-std::sin(i/19.0*3.14159)*.3);
        w.goToFrame(4); w.onAnnotationCreated(stroke);
        Annotation text; text.id="qa-text"; text.type="text"; text.text="Arc peak"; text.x=.55; text.y=.15; text.fontSize=22; text.color=Qt::white; text.useBg=true; text.bgColor="#000000";
        w.goToFrame(14); w.onAnnotationCreated(text);
        w.m_continueDrawing=true; w.goToFrame(20);
        Annotation box=rect("qa-rect"); box.color=QColor(0x4a,0x86,0xe0); w.onAnnotationCreated(box);
        w.m_continueDrawing=false;
        showEditor(w);
        w.resizeDocks({w.m_editorDock},{430},Qt::Vertical); QTest::qWait(60); w.m_editor->zoomToFit();
        w.m_editor->setSelectedClips({blueClip});
        w.goToFrame(36);
        QTRY_VERIFY_WITH_TIMEOUT(w.m_view->m_a.frame && w.m_view->layerCount()==1 && w.m_view->m_above[0].tex.frame,10000);
        QTest::qWait(150);
        QVERIFY(windowShot(w,dir+"/qa-timeline-1.1.png"));
        QVERIFY(!w.m_peaks.at(loop).isEmpty());
        w.setFilterMode(AnalysisFilter::Mode::Silhouette); QTest::qWait(150);
        QVERIFY(windowShot(w,dir+"/qa-silhouette-app.png"));
        w.setFilterMode(AnalysisFilter::Mode::None);
        w.m_dirty=false;
    }
    void perfTwoLayerPlayback() {
        // UHD long-GOP on V1 with an HD B-frame inset on V2: both decode while the timeline plays.
        const QString uhd="C:/dev/testmedia/uhd_h264_longgop.mp4", hd="C:/dev/testmedia/hd_h264_bframes.mp4";
        if (!QFileInfo::exists(uhd) || !QFileInfo::exists(hd)) QSKIP("local test media not present");
        MainWindow w; w.resize(1400,900); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.setOnion(false);
        w.importPaths({uhd}); w.importPaths({hd});
        const QString inset=videoClipOf(w,w.m_project.sources[1].id);
        w.setSolo(QString());
        QVERIFY(w.editTimeline([&](TimelineDoc& d) { TimelineClip* c=d.clip(inset); c->track=1; c->start=0; c->scale=0.35; c->posX=0.3; c->posY=-0.3; return true; }));
        w.m_realtime=false;
        w.goToFrame(0); QTRY_VERIFY_WITH_TIMEOUT(w.layersReady(0),15000);
        w.togglePlay();
        QTest::qWait(1500);                                 // warm-up: decoders reach the playhead
        const int64_t f0=w.m_current; QElapsedTimer t; t.start();
        QTest::qWait(4000);
        const double fps=(w.m_current-f0)*1000.0/t.elapsed();
        w.stopPlayback();
        qInfo().noquote()<<QString("Two-layer playback (UHD V1 + HD V2 inset): %1 fps of %2").arg(fps,0,'f',1).arg(w.viewFps());
        QVERIFY2(fps>w.viewFps()*0.8,qPrintable(QString::number(fps)));
        w.m_dirty=false;
    }
    void realProjectsFromEarlierVersionsOpen() {
        // Projects saved by earlier builds on this machine (read only; re-saved into the temp folder).
        const QFileInfoList files=QDir("C:/dev/testmedia").entryInfoList({"*.frvm"},QDir::Files);
        if (files.isEmpty()) QSKIP("no earlier projects on this machine");
        for (const QFileInfo& fi : files) {
            Project p; QString error; QVERIFY2(p.load(fi.absoluteFilePath(),&error),qPrintable(fi.fileName()+": "+error));
            int keys=0; for (const Source& s : p.sources) keys+=int(s.annotations.size());
            const QString copy=temp.filePath("again-"+fi.fileName()); QVERIFY(p.save(copy,&error));
            Project q; QVERIFY(q.load(copy,&error));
            int keys2=0; for (const Source& s : q.sources) keys2+=int(s.annotations.size());
            QCOMPARE(keys2,keys); QCOMPARE(q.timeline.videoClipCount(),p.timeline.videoClipCount());
            bool allMedia=true; for (const Source& s : p.sources) allMedia=allMedia && s.media.exists();
            if (!allMedia) continue;
            MainWindow w; QVERIFY(w.loadProject(fi.absoluteFilePath()));
            QVERIFY(w.m_seq.total>0);
            int open=0; for (const Source& s : w.m_project.sources) open+=int(s.annotations.size());
            QCOMPARE(open,keys);
            qInfo().noquote()<<QString("%1: %2 sources, %3 clips, %4 annotation keys, %5 frames").arg(fi.fileName()).arg(p.sources.size())
                                .arg(w.m_project.timeline.clips.size()).arg(keys).arg(w.m_seq.total);
            w.m_dirty=false;
        }
    }
    void setupLayerStack(MainWindow& w, const QStringList& ids) {
        Session& s=w.layerSession();
        s.layers.clear(); s.activeLayerId.clear();
        for (const QString& id : ids) {
            Layer l; l.id=id; l.name=id; l.visible=true; l.locked=false; l.opacity=1.0; s.layers.append(l);
        }
        s.activeLayerId=ids.isEmpty()?QString():ids.last();
        w.m_layerFocusId=s.activeLayerId;
        w.invalidateLayerThumbs();
        w.refreshLayerPanel();
        w.refreshAnnotations();
    }
    QStringList visibleAnnotationIds(MainWindow& w) {
        QStringList out; for (const auto& i : w.m_view->m_layers[0]) out<<i.annotation.id; return out;
    }
    const Annotation* findAnnotation(MainWindow& w, const QString& id) {
        for (const Source& src : w.m_project.sources)
            for (const auto& [frame,list] : src.annotations)
                for (const Annotation& a : list) if (a.id==id) return &a;
        return nullptr;
    }
    int layerRow(MainWindow& w, const QString& id) {
        for (int i=0;i<w.m_layerList->count();++i)
            if (w.m_layerList->item(i)->data(Qt::UserRole).toString()==id) return i;
        return -1;
    }
    QToolButton* layerButton(MainWindow& w, const QString& tooltip) {
        for (QToolButton* b : w.m_layerDock->findChildren<QToolButton*>())
            if (b->toolTip().contains(tooltip,Qt::CaseInsensitive)) return b;
        return nullptr;
    }
    void layerVisibilityIsolationRepro() {
        MainWindow w; w.resize(1200,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Layers",{320,180},40,24); w.setSolo(QString()); w.goToFrame(0);
        w.m_layerDock->show(); QTest::qWait(30);
        setupLayerStack(w,QStringList({"L1","L2"}));
        QCOMPARE(w.activeLayerId(),QStringLiteral("L2"));

        // The exact repro: draw on L2, hide L2, switch to L1, draw again.
        w.onAnnotationCreated(rect("on_l2"));
        QVERIFY(visibleAnnotationIds(w).contains("on_l2"));
        Session& s=w.layerSession();
        const int row2=layerRow(w,"L2");
        QVERIFY(row2>=0);
        const QRect eye=layerRowLayout(w.m_layerList->visualItemRect(w.m_layerList->item(row2))).eye;
        QTest::mouseClick(w.m_layerList->viewport(),Qt::LeftButton,{},eye.center());
        QVERIFY(!s.layer("L2")->visible);
        // Hiding the active layer retargets new drawings instead of swallowing them.
        QCOMPARE(w.activeLayerId(),QStringLiteral("L1"));
        w.onAnnotationCreated(rect("on_l1"));
        QVERIFY(visibleAnnotationIds(w).contains("on_l1"));
        QVERIFY(!visibleAnnotationIds(w).contains("on_l2"));
        QCOMPARE(findAnnotation(w,"on_l1")->layerId,QStringLiteral("L1"));
        QCOMPARE(findAnnotation(w,"on_l2")->layerId,QStringLiteral("L2"));

        // A hidden layer is never a valid drawing target, even if explicitly activated.
        const int before=w.m_project.sources[0].renderable(0).size();
        w.toggleLayerVisible("L1");
        w.onAnnotationCreated(rect("hidden_active_stroke"));
        QCOMPARE(w.m_project.sources[0].renderable(0).size(),before);
        w.setActiveLayer("L2");
        w.onAnnotationCreated(rect("explicit_hidden_stroke"));
        QCOMPARE(w.m_project.sources[0].renderable(0).size(),before);

        if (!s.layer("L1")->visible) w.toggleLayerVisible("L1");
        if (!s.layer("L2")->visible) w.toggleLayerVisible("L2");
        QStringList shown=visibleAnnotationIds(w);
        QVERIFY(shown.contains("on_l1") && shown.contains("on_l2"));
        w.m_dirty=false;
    }

    void layerOperationsKeepOwnershipIsolated() {
        MainWindow w; w.resize(1200,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Layers",{320,180},40,24); w.setSolo(QString()); w.goToFrame(0);
        w.m_layerDock->show(); QTest::qWait(30);
        setupLayerStack(w,QStringList({"A","B","C"}));
        w.setActiveLayer("A"); w.onAnnotationCreated(rect("a1"));
        w.setActiveLayer("B"); w.onAnnotationCreated(rect("b1"));
        QCOMPARE(findAnnotation(w,"a1")->layerId,QStringLiteral("A"));
        QCOMPARE(findAnnotation(w,"b1")->layerId,QStringLiteral("B"));

        Session& s=w.layerSession();
        QToolButton* del=layerButton(w,"Delete Layer"); QVERIFY(del);
        // Delete an empty layer: unrelated annotations are untouched.
        QVERIFY(layerRow(w,"C")>=0);
        w.m_layerList->setCurrentRow(layerRow(w,"C"));
        del->click();
        QCOMPARE(s.layers.size(),2);
        QCOMPARE(findAnnotation(w,"a1")->layerId,QStringLiteral("A"));
        QCOMPARE(findAnnotation(w,"b1")->layerId,QStringLiteral("B"));

        // Delete an annotated layer: its drawings move to a visible fallback only.
        w.m_layerList->setCurrentRow(layerRow(w,"B"));
        del->click();
        QVERIFY(!s.layer("B"));
        QCOMPARE(findAnnotation(w,"b1")->layerId,QStringLiteral("A"));
        QCOMPARE(findAnnotation(w,"a1")->layerId,QStringLiteral("A"));
        QVERIFY(layers::visible(s,findAnnotation(w,"b1")->layerId));

        // Renaming and reordering must not change ownership.
        const int rowA=layerRow(w,"A"); QVERIFY(rowA>=0);
        s.layer("A")->name=QStringLiteral("Renamed"); w.refreshLayerPanel();
        QCOMPARE(findAnnotation(w,"a1")->layerId,QStringLiteral("A"));
        QToolButton* up=layerButton(w,"Move Layer Up"); QVERIFY(up);
        w.m_layerList->setCurrentRow(layerRow(w,"A")); up->click();
        QCOMPARE(findAnnotation(w,"a1")->layerId,QStringLiteral("A"));
        QCOMPARE(findAnnotation(w,"b1")->layerId,QStringLiteral("A"));

        // Independent toggling while switching the active layer back and forth.
        for (int i=0;i<6;++i) {
            w.toggleLayerVisible("A");
            w.setActiveLayer("A");
            w.onAnnotationCreated(rect(QString("a%1").arg(i)));
            w.toggleLayerVisible("A");
            w.toggleLayerVisible("A");
        }
        for (const Source& src : w.m_project.sources)
            for (const auto& [frame,list] : src.annotations)
                for (const Annotation& a : list) {
                    const Layer* owner=s.layer(a.layerId);
                    QVERIFY2(owner,"annotation must have an existing owning layer");
                    int owners=0;
                    for (const Layer& l : s.layers) if (l.id==a.layerId) ++owners;
                    QCOMPARE(owners,1);  // exactly one layer owns this id
                }
        w.m_dirty=false;
    }

    void layerUndoRedoAndPersistence() {
        MainWindow w; w.resize(1200,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Layers",{320,180},40,24); w.setSolo(QString()); w.goToFrame(0);
        w.m_layerDock->show(); QTest::qWait(30);
        setupLayerStack(w,QStringList({"L1","L2"}));
        w.setActiveLayer("L1"); w.onAnnotationCreated(rect("u1"));
        w.setActiveLayer("L2"); w.onAnnotationCreated(rect("u2"));
        QCOMPARE(findAnnotation(w,"u1")->layerId,QStringLiteral("L1"));
        QCOMPARE(findAnnotation(w,"u2")->layerId,QStringLiteral("L2"));
        w.undo(); w.undo();
        QVERIFY(!findAnnotation(w,"u1") && !findAnnotation(w,"u2"));
        w.redo(); w.redo();
        QCOMPARE(findAnnotation(w,"u1")->layerId,QStringLiteral("L1"));
        QCOMPARE(findAnnotation(w,"u2")->layerId,QStringLiteral("L2"));

        // Visibility changes are undoable and isolated to their own layer.
        Session& s=w.layerSession();
        w.toggleLayerVisible("L2");
        QVERIFY(!s.layer("L2")->visible); QVERIFY(s.layer("L1")->visible);
        w.undo();
        QVERIFY(s.layer("L2")->visible); QVERIFY(s.layer("L1")->visible);
        w.redo();
        QVERIFY(!s.layer("L2")->visible); QVERIFY(s.layer("L1")->visible);
        w.undo();

        // Save / reopen keeps ownership, flags and active layer.
        const QString path=temp.filePath("layers.frvm");
        QString err; QVERIFY(w.m_project.save(path,&err)); w.m_dirty=false;
        MainWindow reopened; QVERIFY(reopened.loadProject(path));
        Session& rs=reopened.layerSession();
        QCOMPARE(rs.layers.size(),2);
        QVERIFY(rs.layer("L1")->visible); QVERIFY(rs.layer("L2")->visible);
        QCOMPARE(reopened.activeLayerId(),QStringLiteral("L2"));
        QCOMPARE(findAnnotation(reopened,"u1")->layerId,QStringLiteral("L1"));
        QCOMPARE(findAnnotation(reopened,"u2")->layerId,QStringLiteral("L2"));

        // Switching projects must not leak focus state from another project.
        MainWindow other; other.createCanvas("Other",{160,90},10,24);
        setupLayerStack(other,QStringList({"X","Y"})); other.m_dirty=false;
        const QString otherPath=temp.filePath("other.frvm");
        QVERIFY(other.m_project.save(otherPath,&err));
        QVERIFY(reopened.loadProject(otherPath));
        QCOMPARE(reopened.activeLayerId(),QStringLiteral("Y"));
        QVERIFY(reopened.layerSession().layer("X")); QVERIFY(!reopened.layerSession().layer("L1"));
        QVERIFY(reopened.loadProject(path));
        QCOMPARE(reopened.activeLayerId(),QStringLiteral("L2"));
        QVERIFY(!reopened.layerSession().layer("X"));

        // Rapid switching and toggling: each layer was toggled six times from the visible state.
        for (int i=0;i<12;++i) {
            w.setActiveLayer(i%2 ? "L1" : "L2");
            w.toggleLayerVisible(i%2 ? "L2" : "L1");
        }
        QVERIFY(w.layerSession().layer("L1")->visible);
        QVERIFY(w.layerSession().layer("L2")->visible);
        QVERIFY(visibleAnnotationIds(w).contains("u1"));
        QVERIFY(visibleAnnotationIds(w).contains("u2"));
        w.m_dirty=false; reopened.m_dirty=false; other.m_dirty=false;
    }

    void layerHiddenCommitSitesAndMcp() {
        MainWindow w; w.resize(1200,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("Layers",{320,180},40,24); w.setSolo(QString()); w.goToFrame(0);
        w.m_layerDock->show(); QTest::qWait(30);
        setupLayerStack(w,QStringList({"V","H"}));
        QVERIFY(w.m_mcp);
        auto call=[&](const QString& method,const QJsonObject& params) {
            return w.m_mcp->handle(QJsonObject{{"jsonrpc","2.0"},{"id",7},{"method",method},{"params",params}});
        };
        call("initialize",{{"protocolVersion","2025-06-18"},{"capabilities",QJsonObject()},{"clientInfo",QJsonObject{{"name","qa"},{"version","1"}}}});
        auto tool=[&](const QString& name,const QJsonObject& args) {
            return call("tools/call",{{"name",name},{"arguments",args}})["result"].toObject();
        };

        // Paste and image insertion must refuse a hidden active layer too, not just drawing.
        w.m_layerFocusId.clear();
        w.setActiveLayer("H");
        w.toggleLayerVisible("H");
        QVERIFY(!w.layerSession().layer("H")->visible);
        w.setActiveLayer("H");  // explicitly activate a hidden layer
        w.m_clipboard.clear(); w.m_clipboard.append(rect("pasted_hidden"));
        w.pasteClipboard();
        QVERIFY(!findAnnotation(w,"pasted_hidden"));

        // MCP cannot leave hidden layer active via set_layer, and reports refusal honestly.
        w.toggleLayerVisible("H");
        const QJsonObject hid=tool("set_layer",{{"layer_id","H"},{"visible",false},{"active",true}});
        QVERIFY(!hid["isError"].toBool());
        QVERIFY(w.activeLayerId()!="H");
        const QJsonObject refused=tool("add_annotation",{{"type","rect"},{"layer_id","H"},{"frame",0},{"x",.1},{"y",.1},{"w",.2},{"h",.2}});
        QVERIFY(refused["isError"].toBool());

        // Deleting a layer remaps every store, including compare canvases.
        w.m_project.session().compareCanvases[0][0].append(rect("cmp_on_h"));
        w.m_project.session().compareCanvases[0][0].first().layerId="H";
        const QJsonObject deleted=tool("delete_layer",{{"layer_id","H"}});
        QVERIFY2(!deleted["isError"].toBool(),qPrintable(QJsonDocument(deleted).toJson()));
        QVERIFY(!w.layerSession().layer("H"));
        for (const Annotation& a : w.m_project.session().compareCanvases[0][0])
            QVERIFY(a.layerId!="H");
        w.m_dirty=false;
    }

    void resolutionLabelFollowsSourceMetadata() {
        MainWindow w; w.resize(1200,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.createCanvas("HD",{1920,1080},10,24); w.setSolo(QString()); w.goToFrame(0);
        QCOMPARE(w.m_resBtn->text(),QStringLiteral("1080p"));

        w.createCanvas("UHD",{3840,2160},10,24);
        const QString uhd=w.m_project.sources.back().id;
        w.setSolo(uhd); w.goToFrame(0);
        QCOMPARE(w.m_resBtn->text(),QStringLiteral("2160p"));
        QVERIFY(w.m_resMenu->actions().at(1)->text()!=QStringLiteral("Source"));  // steps unchanged

        // A selected downsample step stays visible until Original is chosen again.
        w.setPlaybackResolution(720);
        QCOMPARE(w.m_resBtn->text(),QStringLiteral("720p"));
        w.setPlaybackResolution(0);
        QCOMPARE(w.m_resBtn->text(),QStringLiteral("2160p"));

        // Switching back to the other source uses that source's own metadata.
        w.setSolo(w.m_project.sources.front().id); w.goToFrame(0);
        QCOMPARE(w.m_resBtn->text(),QStringLiteral("1080p"));
        w.m_dirty=false;
    }

    void helpMenuDownloadEntry() {
        MainWindow w; w.resize(1000,700); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        QAction* download=w.findChild<QAction*>(QStringLiteral("DownloadCharonos"));
        QVERIFY(download);
        QVERIFY(download->text().contains(QStringLiteral("Download CHARONOS")));
        QVERIFY2(download->icon().isNull(),"the download entry must be plain text");
        QCOMPARE(download->data().toString(),QStringLiteral("https://baek121088.github.io/CHARONOS/#download"));
        QVERIFY(w.findChild<QAction*>(QStringLiteral("CheckForUpdates")));  // other Help items preserved
        for (QAction* a : w.findChildren<QAction*>())
            QVERIFY2(!a->text().contains(QStringLiteral("Releases on GitHub")),
                     "obsolete Help entry must be gone");
        // The action's handler calls Platform::openExternal with the official download URL;
        // it is intentionally not triggered here so the test does not launch a browser.
    }

    // ================================================================ 1.2.9 (Item #41)
    // Answers the next colour dialog: checks its OK / Cancel size, picks `color` and accepts.
    static void answerColorPicker(QColor color, QSize* okSize) {
        auto* t=new QTimer; t->setInterval(20);
        QObject::connect(t,&QTimer::timeout,[t,color,okSize]{
            auto* dlg=qobject_cast<QColorDialog*>(QApplication::activeModalWidget());
            if (!dlg || dlg->objectName()!="ColorPicker" || !dlg->isVisible()) return;
            t->stop(); t->deleteLater();
            if (auto* box=dlg->findChild<QDialogButtonBox*>()) if (QPushButton* ok=box->button(QDialogButtonBox::Ok)) *okSize=ok->size();
            dlg->setCurrentColor(color); dlg->accept();
        });
        t->start();
    }
    void item41NotesKeepLineBreaksAndOpenInWindow() {
        // (1) Every Enter is a line break, also after saving and rendering.
        QCOMPARE(NoteMarkdown::withLineBreaks("line one\nline two"),QString("line one  \nline two"));
        QCOMPARE(NoteMarkdown::withLineBreaks("- a\n- b"),QString("- a  \n- b"));
        QCOMPARE(NoteMarkdown::withLineBreaks("```\ncode\nmore\n```"),QString("```\ncode\nmore\n```"));
        QCOMPARE(NoteMarkdown::withLineBreaks("one\n\ntwo"),QString("one\n\ntwo"));
        { QTextDocument doc; NoteMarkdown::render(&doc,"line one\nline two",14);
          QCOMPARE(doc.toPlainText().split(QRegularExpression("[\\n\\x{2028}]")).size(),2); }
        MainWindow w; w.resize(1300,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.raise(); w.activateWindow(); QVERIFY(QTest::qWaitForWindowActive(&w));
        QVERIFY(w.createCanvas("Notes",{640,360},40,24)); const QString id=w.m_project.sources.front().id;
        if (!w.m_notesDock->isVisible()) w.m_notesDock->show();
        QTRY_VERIFY(w.m_notesDock->isVisible());
        // (6) The dock only lists saved notes: compact header buttons, no editor in the dock.
        FrameNotesPanel* panel=w.m_notesPanel;
        QVERIFY(panel->addButton() && panel->editNoteButton() && panel->detailsButton());
        for (QToolButton* b:{panel->addButton(),panel->editNoteButton(),panel->detailsButton()}) {
            QVERIFY(b->isVisible()); QVERIFY2(b->width()<=30 && b->height()<=30,qPrintable(b->objectName()));
        }
        QVERIFY(!w.m_noteEdit->isVisible());
        w.goToFrame(6); QTest::qWait(30);
        QVERIFY(!panel->editNoteButton()->isEnabled());   // nothing to edit on this frame yet
        QTest::mouseClick(panel->addButton(),Qt::LeftButton);
        QTRY_VERIFY(w.m_noteWindow && w.m_noteWindow->isVisible()); QVERIFY(w.m_noteWindow->isEditing());
        w.m_noteWindow->titleEdit()->setText("Spacing");
        auto* ed=w.m_noteWindow->editor(); ed->setFocus();
        QTest::keyClicks(ed,"line one"); QTest::keyClick(ed,Qt::Key_Return); QTest::keyClicks(ed,"line two");
        QTest::keyClick(ed,Qt::Key_Return,Qt::ControlModifier);
        QVERIFY(!w.m_noteWindow->isEditing());
        QCOMPARE(w.m_project.find(id)->notes.at(6),QString("line one\nline two"));
        QTRY_COMPARE(w.m_notesList->count(),1);
        FrameNoteCard* card=w.m_notesList->cardFor(id,6); QVERIFY(card);
        w.m_notesList->expand(card); QTRY_VERIFY(card->view()->isVisible());
        QCOMPARE(card->view()->document()->toPlainText().split(QRegularExpression("[\\n\\x{2028}]")).size(),2);
        // Saved and loaded again: still two lines.
        const QString path=temp.filePath("item41-notes.frvm"); w.m_projectPath=path; QVERIFY(w.saveProject(false));
        { Project loaded; QString error; QVERIFY2(loaded.load(path,&error),qPrintable(error));
          QCOMPARE(loaded.sources.front().notes.at(6),QString("line one\nline two")); }
        w.m_noteWindow->close(); QTRY_VERIFY(!w.m_noteWindow->isVisible());
        QTRY_VERIFY(panel->editNoteButton()->isEnabled());
        QTest::mouseClick(panel->editNoteButton(),Qt::LeftButton);
        QTRY_VERIFY(w.m_noteWindow->isVisible()); QVERIFY(w.m_noteWindow->isEditing());
        QCOMPARE(w.m_noteWindow->editor()->toPlainText(),QString("line one\nline two"));
        w.m_noteWindow->finishEdit(false); w.m_noteWindow->close();
        // (11) Delete removes the selected note card (undoable)...
        w.goToFrame(12); QTest::qWait(30);
        w.activateWindow(); QVERIFY(QTest::qWaitForWindowActive(&w));
        emit card->clicked();   // the card was open: this closes it, and still selects it for Delete
        QCOMPARE(w.m_deleteContext,MainWindow::DeleteContext::Notes);
        QTest::keyClick(w.m_notesList,Qt::Key_Delete);
        QTRY_VERIFY(!w.m_project.find(id)->notes.count(6));
        w.undo(); QVERIFY(w.m_project.find(id)->notes.count(6));
        // ...and the selected source in the project panel.
        QVERIFY(w.createCanvas("Second",{640,360},10,24)); QTRY_COMPARE(w.m_project.sources.size(),size_t(2));
        const QString second=w.m_project.sources.back().id;
        QTreeWidgetItem* item=nullptr;
        for (QTreeWidgetItemIterator it(w.m_tree);*it;++it) if ((*it)->data(0,RoleId).toString()==second) item=*it;
        QVERIFY(item); w.m_tree->scrollToItem(item); w.m_tree->setCurrentItem(item);
        QTest::mouseClick(w.m_tree->viewport(),Qt::LeftButton,{},w.m_tree->visualItemRect(item).center());
        QTRY_COMPARE(w.m_deleteContext,MainWindow::DeleteContext::Sources);
        QTest::keyClick(w.m_tree,Qt::Key_Delete);
        QTRY_VERIFY(!w.m_project.find(second));
        QVERIFY(w.m_project.find(id));
        w.m_dirty=false;
    }
    void item41TextColorPickerAndShapeEditor() {
        QSettings().remove("shape");
        MainWindow w; w.resize(1300,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.raise(); w.activateWindow(); QVERIFY(QTest::qWaitForWindowActive(&w));
        QVERIFY(w.createCanvas("Shapes",{640,360},40,24)); QTRY_VERIFY(w.m_view->m_a.frame);
        auto* v=w.m_view; Source& s=w.m_project.sources.front();
        // (2)(3) Text colour: the dialog's OK is large, and the picked colour is used for the next text.
        w.goToFrame(3); w.setTool(Tool::Text);
        const QPointF at=v->mediaToWidget().map(QPointF(160,120));
        press(v,at); release(v,at); QTRY_VERIFY(v->isEditingText());
        QTest::keyClicks(v->m_textEdit,"first");
        QSize okSize; const QColor picked(40,170,90);
        answerColorPicker(picked,&okSize);
        QTest::mouseClick(v->findChild<QPushButton*>("TextColor"),Qt::LeftButton);
        QTRY_VERIFY(okSize.isValid());
        QVERIFY2(okSize.width()>=112 && okSize.height()>=38,qPrintable(QString("%1x%2").arg(okSize.width()).arg(okSize.height())));
        QCOMPARE(v->m_textAnn.color,picked);
        QTest::mouseClick(v->findChild<QPushButton*>("TextDone"),Qt::LeftButton); QVERIFY(!v->isEditingText());
        QCOMPARE(QSettings().value("noteColor").toString(),picked.name());
        w.setTool(Tool::Select); w.setTool(Tool::Pen); w.setTool(Tool::Text);   // tool changes keep it
        w.goToFrame(8);
        const QPointF at2=v->mediaToWidget().map(QPointF(160,290));   // away from the first text: a new one
        press(v,at2); release(v,at2); QTRY_VERIFY(v->isEditingText());
        QCOMPARE(v->m_textAnn.color,picked);
        QTest::keyClicks(v->m_textEdit,"second");
        QTest::mouseClick(v->findChild<QPushButton*>("TextDone"),Qt::LeftButton);
        { QCOMPARE(s.annotations.at(3).front().text,QString("first"));   // a new text, not an edit of the first
          const Annotation* second=nullptr; for (const Annotation& x:s.annotations.at(8)) if (x.text=="second") second=&x;
          QVERIFY(second); QCOMPARE(second->color,picked); }
        // A new window (next start) still uses it.
        { MainWindow again; QCOMPARE(again.m_color,picked); QCOMPARE(again.m_view->m_color,picked); again.m_dirty=false; }
        // (8) Drawing a shape opens the compact shape editor.
        w.goToFrame(14); w.setTool(Tool::Rect);
        dragOn(v,v->mediaToWidget().map(QPointF(200,100)),v->mediaToWidget().map(QPointF(420,260)));
        QTRY_VERIFY(v->isEditingShape()); QVERIFY(v->m_shapeOptions->isVisible());
        QVERIFY2(v->m_shapeOptions->height()<=84,qPrintable(QString::number(v->m_shapeOptions->height())));
        for (const char* n:{"ShapeThickness","ShapeColor","ShapeOpacity","ShapeFill","ShapeFillColor","ShapeFillOpacity","ShapeRadius","ShapeDone","ShapeCancel"})
            QVERIFY2(v->m_shapeOptions->findChild<QWidget*>(n),n);
        v->findChild<QDoubleSpinBox*>("ShapeThickness")->setValue(9);
        v->findChild<QCheckBox*>("ShapeFill")->setChecked(true);
        v->findChild<QSpinBox*>("ShapeFillOpacity")->setValue(50);
        v->findChild<QSpinBox*>("ShapeRadius")->setValue(18);
        QSize fillOk; answerColorPicker(QColor(30,60,200),&fillOk);
        QTest::mouseClick(v->findChild<QPushButton*>("ShapeFillColor"),Qt::LeftButton);
        QTRY_VERIFY(fillOk.isValid());
        QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-item41-shape-editor.png"));
        QTest::mouseClick(v->findChild<QPushButton*>("ShapeDone"),Qt::LeftButton);
        QVERIFY(!v->isEditingShape()); QVERIFY(!v->m_shapeOptions->isVisible());
        Annotation shape=s.annotations.at(14).back();
        QCOMPARE(shape.type,QString("rect")); QCOMPARE(shape.size,9.0); QVERIFY(shape.useBg);
        QCOMPARE(QColor(shape.bgColor),QColor(30,60,200)); QCOMPARE(shape.bgOpacity,.5); QCOMPARE(shape.bgRadius,18.0);
        { const QJsonObject j=shape.toJson(); const Annotation back=Annotation::fromJson(j);
          QVERIFY(back.useBg); QCOMPARE(back.bgRadius,18.0); QCOMPARE(back.bgOpacity,.5); }
        // Cancel restores the shape; the next rectangle starts with the last fill and corner radius.
        v->editShape(shape.id); QVERIFY(v->isEditingShape());
        v->findChild<QDoubleSpinBox*>("ShapeThickness")->setValue(40);
        QTest::mouseClick(v->findChild<QPushButton*>("ShapeCancel"),Qt::LeftButton);
        QCOMPARE(s.annotations.at(14).back().size,9.0);
        w.setTool(Tool::Rect);
        dragOn(v,v->mediaToWidget().map(QPointF(60,60)),v->mediaToWidget().map(QPointF(150,150)));
        QTRY_VERIFY(v->isEditingShape());
        QTest::keyClick(v->findChild<QDoubleSpinBox*>("ShapeThickness"),Qt::Key_Escape);
        QVERIFY(!v->isEditingShape());
        const Annotation next=s.annotations.at(14).back();
        QVERIFY(next.id!=shape.id); QVERIFY(next.useBg); QCOMPARE(next.bgRadius,18.0);
        // Double-click on a shape with the Select tool edits it again.
        w.setTool(Tool::Select);
        const QPointF edge=v->annoXf().map(QPointF(200,180));
        QTest::mouseDClick(v,Qt::LeftButton,{},edge.toPoint());
        QTRY_VERIFY(v->isEditingShape());
        QCOMPARE(v->m_shapeEditId,shape.id);
        v->finishShapeEdit(false);
        w.m_dirty=false;
    }
    void item41ResizeHandlesRadiusAndUniformLines() {
        Viewport v; v.resize(900,640); v.setMediaSize(QSize(320,180));
        auto image=std::make_shared<QImage>(320,180,QImage::Format_RGB32); image->fill(Qt::black); v.setFrame(VideoFrame::share(*image));
        v.show(); QVERIFY(QTest::qWaitForWindowExposed(&v));
        const auto xf=v.annoXf();
        // (5) A corner resizes width and height together around the opposite corner.
        Annotation a=rect("corner"); a.x=.2; a.y=.2; a.w=.3; a.h=.3; a.size=0;   // no stroke margin in the box
        v.setAnnotations({{a,false}}); v.setSelection({a.id});
        auto g=v.gizmo(); const QPointF fixed=g.box[0];
        // (the outline keeps a fixed padding around the shape; the shape itself scales uniformly)
        const QRectF b0=AnnotationPainter::boundingBox(v.items().front().annotation,QSizeF(320,180));
        drag(v,xf.map(g.box[2]),xf.map(g.box[2]+QPointF(b0.width()*.5,0)));   // only to the right: still uniform
        g=v.gizmo();
        { const Annotation c=v.items().front().annotation;
          QVERIFY2(c.scale>1.1 && c.stretchX==1.0 && c.stretchY==1.0,qPrintable(QString("%1 %2 %3").arg(c.scale).arg(c.stretchX).arg(c.stretchY))); }
        QVERIFY(QLineF(g.box[0],fixed).length()<.01);   // the opposite corner stays put
        // Shift on a corner resizes freely.
        const auto gs=g; drag(v,xf.map(gs.box[2]),xf.map(gs.box[2]+QPointF(30,0)),Qt::ShiftModifier);
        g=v.gizmo(); QVERIFY(std::abs(QLineF(g.box[0],g.box[3]).length()-QLineF(gs.box[0],gs.box[3]).length())<.5);
        // A side handle moves only that side (the other side is the anchor, no mirroring).
        const QPointF leftMid=(g.box[0]+g.box[3])/2, rightMid=(g.box[1]+g.box[2])/2;
        drag(v,xf.map(leftMid),xf.map(leftMid-QPointF(20,0)));
        g=v.gizmo(); QVERIFY(QLineF((g.box[1]+g.box[2])/2,rightMid).length()<.01);
        QVERIFY(QLineF((g.box[0]+g.box[3])/2,leftMid-QPointF(20,0)).length()<.6);
        // (4) Corner rounding handle on rectangles and text with a background.
        Annotation r=rect("round"); r.x=.1; r.y=.1; r.w=.5; r.h=.6;
        v.setAnnotations({{r,false}}); v.setSelection({r.id}); g=v.gizmo();
        QPointF handle; QVERIFY(v.radiusHandle(g,&handle));
        QSignalSpy edits(&v,&Viewport::annotationsEdited);
        const QPointF diag=(g.box[2]-g.box[0])/QLineF(g.box[0],g.box[2]).length();
        drag(v,xf.map(handle),xf.map(handle+diag*25));
        QCOMPARE(edits.count(),1);
        const Annotation rounded=v.items().front().annotation;
        QVERIFY2(rounded.bgRadius>10,qPrintable(QString::number(rounded.bgRadius)));
        QVERIFY(AnnotationPainter::shapeCornerRadius(rounded,QSizeF(160,108))>10);
        Annotation text=rect("label"); text.type="text"; text.text="Label"; text.fontSize=30;
        QVERIFY(!AnnotationPainter::hasCornerRadius(text)); text.useBg=true; text.bgColor="#202020"; QVERIFY(AnnotationPainter::hasCornerRadius(text));
        // The rounded corner leaves the outer corner pixel empty.
        { QImage img(320,180,QImage::Format_ARGB32_Premultiplied); img.fill(Qt::transparent);
          Annotation filled=rounded; filled.useBg=true; filled.bgColor="#00ff00"; filled.bgOpacity=1;
          QPainter p(&img); AnnotationPainter::paint(p,filled,QSizeF(320,180),1,false); p.end();
          const QRectF bb=AnnotationPainter::boundingBox(filled,QSizeF(320,180));
          QCOMPARE(qAlpha(img.pixel(int(bb.left()+2),int(bb.top()+2))),0);
          QVERIFY(qGreen(img.pixel(int(bb.center().x()),int(bb.center().y())))>200); }
        // (7) Stretching a shape keeps its line thickness the same on every side.
        for (const QString& type:{QString("rect"),QString("circle")}) {
            Annotation s=rect("stretched"); s.type=type; s.x=.25; s.y=.4; s.w=.2; s.h=.1; s.cx=.35; s.cy=.45; s.rx=.1; s.ry=.05;
            s.size=6; s.color=Qt::white; s.stretchY=3;
            QImage img(400,400,QImage::Format_ARGB32_Premultiplied); img.fill(Qt::transparent);
            QPainter p(&img); p.setRenderHint(QPainter::Antialiasing,false);
            AnnotationPainter::paint(p,s,QSizeF(400,400),1,false); p.end();
            const QRectF bb=AnnotationPainter::boundingBox(s,QSizeF(400,400));
            auto run=[&](bool vertical){   // opaque run length across the top (vertical) / left side
                int n=0; const int cx=int(bb.center().x()), cy=int(bb.center().y());
                for (int i=0;i<200;++i) { const int x=vertical?cx:int(bb.left())-10+i, y=vertical?int(bb.top())-10+i:cy;
                    if (x<0||y<0||x>=400||y>=400) continue; if (qAlpha(img.pixel(x,y))>128) ++n; else if (n) break; }
                return n; };
            const int top=run(true), left=run(false);
            QVERIFY2(top>=4 && left>=4 && std::abs(top-left)<=2,qPrintable(type+QString(": top %1 left %2").arg(top).arg(left)));
        }
    }
    void item41CompareWithOneVideoPlusAndGrid() {
        MainWindow w; w.resize(1300,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.raise(); w.activateWindow(); QVERIFY(QTest::qWaitForWindowActive(&w));
        QVERIFY(w.createCanvas("A",{640,360},30,24,Qt::white)); const QString a=w.m_project.sources.front().id;
        w.setSolo(a); QTRY_VERIFY(w.m_view->m_a.frame);
        auto* v=w.m_view;
        // (9) Compare opens with one video; B is an empty pane with a "+".
        w.setCompareMode(CompareMode::SideBySide);
        QCOMPARE(w.m_compareMode,CompareMode::SideBySide); QVERIFY(w.m_compareId.isEmpty());
        QVERIFY(v->compareSlotEmpty(1)); QVERIFY(!v->compareSlotEmpty(0));
        const QPointF plusB=v->compareSlotWidgetRect(1).center();
        QCOMPARE(v->compareHotAt(plusB),1);
        QTest::qWait(60); QVERIFY(w.grab().save(QApplication::applicationDirPath()+"/qa-item41-compare-one.png"));
        QSignalSpy addB(v,&Viewport::compareSlotAddRequested);
        press(v,plusB); release(v,plusB);
        QCOMPARE(addB.count(),1); QCOMPARE(addB.front().at(0).toInt(),1);
        QTRY_VERIFY(QApplication::activePopupWidget());
        QMenu* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget()); QVERIFY(menu);
        QCOMPARE(menu->objectName(),QString("CompareAddMenu"));
        auto find=[](QMenu* m,const QString& n){ for (QAction* x:m->actions()) if (x->objectName()==n) return x; return (QAction*)nullptr; };
        QVERIFY(find(menu,"CompareAdd/Open"));
        menu->close(); QTRY_VERIFY(!QApplication::activePopupWidget());
        // A second video appears in the "+" menu and fills B.
        QVERIFY(w.createCanvas("B",{640,360},30,24,Qt::black)); const QString b=w.m_project.sources.back().id;
        QVERIFY(w.createCanvas("C",{640,360},30,24,Qt::red)); const QString c=w.m_project.sources.back().id;
        QVERIFY(w.createCanvas("D",{640,360},30,24,Qt::blue)); const QString d=w.m_project.sources.back().id;
        w.setSolo(a); QTRY_VERIFY(w.m_view->m_a.frame);
        if (w.m_compareMode!=CompareMode::SideBySide) w.setCompareMode(CompareMode::SideBySide);
        if (!w.m_compareId.isEmpty()) w.setCompareSource(QString());
        w.showCompareAddMenu(1,w.mapToGlobal(QPoint(200,200)));
        QTRY_VERIFY(QApplication::activePopupWidget()); menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
        QVERIFY(find(menu,"CompareAdd/"+b)); QVERIFY(!find(menu,"CompareAdd/"+a));
        find(menu,"CompareAdd/"+b)->trigger(); menu->close(); QTRY_VERIFY(!QApplication::activePopupWidget());
        QCOMPARE(w.m_compareId,b); QTRY_VERIFY(!v->compareSlotEmpty(1));
        // (10) The corner of the viewer is a "+" zone that adds one more compare window: the 2 x 2 grid.
        QCOMPARE(v->compareHotAt(QPointF(v->width()-6,v->height()-6)),int(Viewport::kCompareSplit));
        { QMouseEvent hover(QEvent::MouseMove,QPointF(v->width()-6,v->height()-6),v->mapToGlobal(QPoint(v->width()-6,v->height()-6)),Qt::NoButton,Qt::NoButton,{});
          QApplication::sendEvent(v,&hover); QCOMPARE(v->cursor().shape(),Qt::BitmapCursor); }
        press(v,QPointF(v->width()-6,v->height()-6)); release(v,QPointF(v->width()-6,v->height()-6));
        QTRY_COMPARE(w.m_compareMode,CompareMode::Grid); QCOMPARE(v->compareMode(),CompareMode::Grid);
        QVERIFY(v->compareSlotEmpty(2)); QVERIFY(v->compareSlotEmpty(3));
        w.setCompareSlotSource(2,c); w.setCompareSlotSource(3,d);
        QTRY_VERIFY(!v->compareSlotEmpty(2)); QTRY_VERIFY(!v->compareSlotEmpty(3));
        QTest::qWait(80);
        const QImage shot=v->grabFramebuffer(); QVERIFY(shot.save(QApplication::applicationDirPath()+"/qa-item41-compare-grid.png"));
        auto px=[&](int slot){ const QPointF p=v->compareSlotWidgetRect(slot).center()*v->devicePixelRatioF(); return shot.pixelColor(int(p.x()),int(p.y())); };
        QVERIFY(near(px(0),Qt::white,40)); QVERIFY(near(px(1),Qt::black,40));
        QVERIFY(near(px(2),Qt::red,60)); QVERIFY(near(px(3),Qt::blue,60));
        // Four distinct panes.
        QSet<QPair<int,int>> cells; for (int s=0;s<4;++s) { const QPointF p=v->compareSlotWidgetRect(s).center(); cells.insert({int(p.x()/10),int(p.y()/10)}); }
        QCOMPARE(cells.size(),4);
        // Removing C's source empties its pane again; Shift+5 is the menu shortcut.
        w.removeSource(c); QTRY_VERIFY(v->compareSlotEmpty(2));
        w.setCompareMode(CompareMode::Off); QVERIFY(v->compareSlotEmpty(2) || v->compareMode()==CompareMode::Off);
        QAction* grid=nullptr; for (QAction* x:w.findChildren<QAction*>()) if (x->shortcut()==QKeySequence(Qt::SHIFT|Qt::Key_5)) grid=x;
        QVERIFY(grid); grid->trigger(); QCOMPARE(w.m_compareMode,CompareMode::Grid);
        w.setCompareMode(CompareMode::Off);
        w.m_dirty=false;
    }
    // (13) Measures what an idle CHARONOS holds and what releasing it would cost. Informational:
    // prints the numbers; checks only that the cache stays within its budget and is given back.
    void item41MemoryIdleFootprintProbe() {
        const QString video=QApplication::applicationDirPath()+"/qa-item41-memory.mp4";
        if (!QFileInfo::exists(video)) {
            QString exe=QStandardPaths::findExecutable("ffmpeg"); if (exe.isEmpty() && QFileInfo::exists("C:/dev/ffmpeg/bin/ffmpeg.exe")) exe="C:/dev/ffmpeg/bin/ffmpeg.exe";
            if (exe.isEmpty()) QSKIP("ffmpeg not available");
            QProcess ff; ff.start(exe,{"-y","-v","error","-f","lavfi","-i","testsrc2=size=1920x1080:rate=24","-t","20",
                                           "-pix_fmt","yuv420p","-c:v","libx264","-preset","ultrafast",video});
            if (!ff.waitForFinished(120000) || ff.exitCode()!=0) QSKIP("ffmpeg not available");
        }
        auto mb=[](qint64 b){ return QString::number(b/1048576.0,'f',0)+" MB"; };
        auto priv=[]{ PROCESS_MEMORY_COUNTERS_EX pmc{}; GetProcessMemoryInfo(GetCurrentProcess(),(PROCESS_MEMORY_COUNTERS*)&pmc,sizeof(pmc)); return qint64(pmc.PrivateUsage); };
        QSettings().setValue("cacheBudgetBytes",qint64(1)<<30);
        MainWindow w; w.resize(1300,850); w.show(); QVERIFY(QTest::qWaitForWindowExposed(&w));
        QTest::qWait(500); const qint64 p0=priv();
        const QStringList ids=w.importPaths({video}); QVERIFY(!ids.isEmpty());
        w.setSolo(ids.front()); QTRY_VERIFY_WITH_TIMEOUT(w.m_view->m_a.frame,10000);
        FrameServer* fs=w.m_media.server(ids.front()); QVERIFY(fs);
        QTest::qWait(8000);   // idle, nothing playing
        const qint64 used=w.m_media.cacheUsed(), budget=w.m_media.cacheLimit(), p1=priv();
        QElapsedTimer t; t.start(); w.goToFrame(200); QTRY_VERIFY(fs->frame(200)); const qint64 cachedMs=t.elapsed();
        w.m_media.clearCache();
        t.restart(); w.goToFrame(300); QTRY_VERIFY_WITH_TIMEOUT(fs->frame(300),10000); const qint64 uncachedMs=t.elapsed();
        qInfo().noquote()<<"[memory] idle start"<<mb(p0)<<"| idle with 1080p video"<<mb(p1)<<"| cache"<<mb(used)<<"/"<<mb(budget)
                         <<"| scrub cached"<<cachedMs<<"ms, uncached"<<uncachedMs<<"ms";
        QVERIFY(used<=budget);
        w.removeSource(ids.front()); QTest::qWait(1500);
        const qint64 p2=priv();
        qInfo().noquote()<<"[memory] after removing the video"<<mb(p2)<<"| cache"<<mb(w.m_media.cacheUsed());
        QCOMPARE(w.m_media.cacheUsed(),qint64(0));
        QSettings().remove("cacheBudgetBytes");
        w.m_dirty=false;
    }
    void cleanupTestCase() { window->m_dirty=false; window.reset(); }
};

int main(int argc,char** argv) {
    QSurfaceFormat format; format.setStencilBufferSize(8); format.setSamples(8); QSurfaceFormat::setDefaultFormat(format);
    QApplication app(argc,argv); applyDarkTheme(app);
    FeatureRegression test; return QTest::qExec(&test,argc,argv);
}
#include "feature_regression.moc"

