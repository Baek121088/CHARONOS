// MainWindow: timeline editing, Window menu and layout, animator panels (frame notes, motion
// graph, onion skin settings) and Help. Split from MainWindow.cpp to keep both readable.
#include "MainWindow.h"
#include "Lang.h"
#include "model/AnnotationPainter.h"
#include "ui/LayerWidgets.h"
#include "ui/AdjustEditor.h"

#if defined(Q_OS_WIN)
#include <windows.h>
#include <qpa/qwindowsysteminterface.h>
#endif

#include "Icons.h"
#include "Metrics.h"
#include "Palette.h"
#include "app/Edition.h"
#include "platform/Platform.h"
#include "ui/ConsoleDock.h"
#include "ui/HotkeyManager.h"
#include "ui/MotionGraph.h"
#include "ui/Timeline.h"
#include "ui/TimelineEditor.h"
#include "ui/Viewport.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDropEvent>
#include <QEventLoop>
#include <QImage>
#include <QListView>
#include <QScreen>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QUuid>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QTextStream>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <QPainter>
#include <QGuiApplication>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace {

QString tc(int64_t frame, double fps)
{
    const int f = std::max(1, int(std::round(fps)));
    const int64_t secs = frame / f;
    return QStringLiteral("%1:%2:%3:%4")
        .arg(secs / 3600, 2, 10, QChar('0'))
        .arg((secs / 60) % 60, 2, 10, QChar('0'))
        .arg(secs % 60, 2, 10, QChar('0'))
        .arg(int(frame % f), 2, 10, QChar('0'));
}

QAction* addTitle(QMenu& menu, const QString& text)
{
    QAction* a = menu.addAction(text);
    a->setEnabled(false);
    return a;
}

QIcon colorIcon(const QColor& c)
{
    QPixmap pm(28, 28);
    pm.setDevicePixelRatio(2);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(255, 255, 255, 60), 1));
    p.setBrush(c);
    p.drawRoundedRect(QRectF(1.5, 1.5, 11, 11), 3, 3);
    return QIcon(pm);
}

} // namespace

// ============================================================================ timeline editor

int64_t MainWindow::sourceLength(const QString& id) const
{
    if (FrameServer* srv = m_media.server(id)) return srv->frameCount();
    if (const Source* s = m_project.find(id)) return s->frameCount;
    return 0;
}

tl::LengthFn MainWindow::lengthFn() const
{
    QHash<QString, SourceTiming> timings;
    for (const Source& s : m_project.sources) {
        SourceTiming t(sourceLength(s.id));
        if (FrameServer* srv = m_media.server(s.id); srv && t.frames > 0) {
            auto& info = m_timingInfo[s.id];
            if (!info || info->frameCount != srv->frameCount() || info->fps != srv->info().fps)
                info = std::make_shared<MediaInfo>(srv->info());
            t.info = info;
            t.fps = std::max(1.0, m_project.timeline.fps);
        }
        timings.insert(s.id, std::move(t));
    }
    return [timings = std::move(timings)](const QString& id) { return timings.value(id); };
}

tl::OnlineFn MainWindow::onlineFn() const
{
    return [this](const QString& id) {
        FrameServer* srv = m_media.server(id);
        return srv && srv->frameCount() > 0;
    };
}

QVector<TimelineClip> MainWindow::clipsFor(const QStringList& ids) const
{
    QVector<TimelineClip> out;
    for (const QString& id : ids) {
        const Source* s = m_project.find(id);
        if (!s) continue;
        TimelineClip v = TimelineClip::of(id);
        FrameServer* srv = m_media.server(id);
        if (srv && srv->info().hasAudio && s->media.kind == MediaRef::Kind::Video) {
            TimelineClip a = TimelineClip::of(id, TimelineClip::Kind::Audio);
            a.link = v.uid;
            v.link = a.uid;
            out << v << a;
        } else {
            out << v;
        }
    }
    return out;
}

void MainWindow::appendToTimeline(const QStringList& ids)
{
    // Import: after everything that is already there (no undo step, like 1.0's import).
    if (m_project.timeline.videoClipCount() == 0)
        if (const Source* s = m_project.find(ids.value(0))) m_project.timeline.fps = s->fps;
    tl::insertClips(m_project.timeline, clipsFor(ids), tl::duration(m_project.timeline, lengthFn()), 0, 0, false, lengthFn());
    tl::normalize(m_project.timeline, lengthFn());
    invalidateMix();
}

void MainWindow::linkLegacyAudio()
{
    // A 1.0 clip carried its sound; in 1.1 that is a linked clip on the audio track of the same number.
    TimelineDoc& doc = m_project.timeline;
    doc.linkAudioOnOpen = false;
    QVector<TimelineClip> sound;
    for (TimelineClip& c : doc.clips) {
        if (!c.isVideo() || !c.link.isEmpty()) continue;
        FrameServer* srv = m_media.server(c.sourceId);
        const Source* s = m_project.find(c.sourceId);
        if (!srv || !s || !srv->info().hasAudio || s->media.kind != MediaRef::Kind::Video) continue;
        TimelineClip a = c;
        a.uid = TimelineClip::newUid();
        a.kind = TimelineClip::Kind::Audio;
        a.link = c.uid;
        a.opacity = 1.0;
        a.scale = 1.0;
        a.posX = a.posY = 0.0;
        a.blend = BlendMode::Normal;
        c.link = a.uid;
        sound << a;
    }
    doc.clips += sound;
    tl::normalize(doc, lengthFn());
}

QStringList MainWindow::videoClipOrder() const
{
    QVector<const TimelineClip*> video;
    for (const TimelineClip& c : m_project.timeline.clips)
        if (c.isVideo()) video << &c;
    const tl::LengthFn len = lengthFn();
    std::stable_sort(video.begin(), video.end(), [&](const TimelineClip* a, const TimelineClip* b) {
        const int64_t sa = tl::span(*a, len).start, sb = tl::span(*b, len).start;
        return sa != sb ? sa < sb : a->track < b->track;
    });
    QStringList out;
    for (const TimelineClip* c : video) out << c->uid;
    return out;
}

void MainWindow::buildTimelineEditor()
{
    m_editor = new TimelineEditor;
    m_editorDock = new QDockWidget(L("Timeline", "타임라인"), this);
    m_editorDock->setObjectName("TimelineEditorDock");
    m_editorDock->setWidget(m_editor);
    m_editorDock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);
    addDockWidget(Qt::BottomDockWidgetArea, m_editorDock);
    m_editorDock->hide();  // Window > Timeline shows it
    {
        QSettings s;
        m_editor->setRipple(s.value("timeline/ripple", false).toBool());
        m_editor->setSnap(s.value("timeline/snap", true).toBool());
        m_editor->setLinkedSelection(s.value("timeline/linked", true).toBool());
    }
    m_editor->setThumbnailProvider([this](const QString& id, qint64 frame) { return thumbnailFor(id, frame); });
    connect(m_editorDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) refreshTimelineEditor(true);
    });
    connect(m_editor, &TimelineEditor::lockedEditSkipped, this, [this] {
        showToast(L("Skipped clips on locked tracks", "잠긴 트랙의 클립은 건너뛰었습니다"), 3000);
    });
    connect(m_editor, &TimelineEditor::scrubbed, this, [this](qint64 frame) {
        if (!m_soloId.isEmpty()) setSolo(QString());
        if (m_playing) stopPlayback();        goToFrame(frame);
        scrubSound();
    });
    connect(m_editor, &TimelineEditor::edited, this,
            [this](const TimelineDoc& doc, const QString& what, const QStringList& select) { commitTimeline(doc, what, select); });
    connect(m_editor, &TimelineEditor::selectionChanged, this, [this](const QStringList& uids) {
        const QSignalBlocker block(m_clipList);
        for (int i = 0; i < m_clipList->count(); ++i)
            if (uids.contains(m_clipList->item(i)->data(RoleClip).toString())) {
                m_clipList->setCurrentRow(i);
                break;
            }
    });
    connect(m_editor, &TimelineEditor::clipActivated, this, [this](const QString& uid) {
        if (!m_soloId.isEmpty()) setSolo(QString());
        if (const TimelineClip* c = m_project.timeline.clip(uid)) goToFrame(tl::span(*c, lengthFn()).start);
    });
    connect(m_editor, &TimelineEditor::contextMenuRequested, this,
            [this](const QString& uid, qint64 frame, QPoint global) { showClipMenu(uid, frame, global); });
    connect(m_editor, &TimelineEditor::trackMenuRequested, this, [this](int kind, int track, QPoint global) { showTrackMenu(kind, track, global); });
    connect(m_editor, &TimelineEditor::selectionChanged, this, [this] {
        if (m_fxDock && m_fxDock->isVisible()) refreshFxPanel();
    });
    connect(m_editor, &TimelineEditor::trackChanged, this, [this](int kind, int track, const TrackState& st) { setTrackState(kind, track, st); });
    connect(m_editor, &TimelineEditor::sourcesDropped, this, [this](const QStringList& ids, int track, qint64 frame) { dropSources(ids, track, frame); });
    connect(m_editor, &TimelineEditor::filesDropped, this, [this](const QStringList& paths, int track, qint64 frame) {
        const QString suffix = QFileInfo(paths.value(0)).suffix().toLower();
        if (suffix == Project::kExtension || suffix == QLatin1String("json")) return openPaths(paths);
        const QStringList added = importPaths(paths, false);
        if (!added.isEmpty()) dropSources(added, track, frame);
    });
    connect(m_editor, &TimelineEditor::shuttle, this, [this](int direction) { shuttle(direction); });
    connect(m_editor, &TimelineEditor::modesChanged, this, [this] {
        QSettings s;
        s.setValue("timeline/ripple", m_editor->ripple());
        s.setValue("timeline/snap", m_editor->snap());
        s.setValue("timeline/linked", m_editor->linkedSelection());
    });
    // annotation clips
    connect(m_editor, &TimelineEditor::noteSelected, this, [this](const QString& src, const QString& key) { selectNoteClip(src, key); });
    connect(m_editor, &TimelineEditor::noteMenuRequested, this,
            [this](const QString& src, const QString& key, qint64 frame, QPoint global) { showNoteMenu(src, key, frame, global); });
    connect(m_editor, &TimelineEditor::noteMoved, this, [this](const QString& src, const QString& key, int first, int lane) {
        editNoteClips(src, [&](Source& s, int length) { return notes::move(s, length, key, first, lane); }, L("Move Annotation", "주석 이동"));
    });
    connect(m_editor, &TimelineEditor::noteTrimmed, this, [this](const QString& src, const QString& key, int first, int last) {
        editNoteClips(src, [&](Source& s, int length) { return notes::trim(s, length, key, first, last); }, L("Trim Annotation", "주석 길이"));
    });
    connect(m_editor, &TimelineEditor::noteSplit, this, [this](const QString& src, const QString& key, int frame) {
        editNoteClips(src, [&](Source& s, int length) { return notes::split(s, length, key, frame); }, L("Cut Annotation", "주석 자르기"));
    });
    connect(m_editor, &TimelineEditor::noteErased, this, [this](const QString& src, const QString& key) {
        editNoteClips(src, [&](Source& s, int length) { return notes::erase(s, length, { key }); }, L("Delete Annotation", "주석 삭제"));
    });
    connect(m_editor, &TimelineEditor::noteDuplicated, this, [this](const QString& src, const QString& key, int first) {
        editNoteClips(src, [&](Source& s, int length) { return notes::duplicate(s, length, key, first); }, L("Duplicate Annotation", "주석 복제"));
    });
}

QImage MainWindow::thumbnailFor(const QString& sourceId, qint64 frame)
{
    FrameServer* srv = m_media.server(sourceId);
    if (!srv) return {};
    const FrameCache::Ptr f = srv->frame(frame);
    if (!f) {
        srv->requestPoster(frame);  // ready on a later repaint
        return {};
    }
    return f->toImage(QSize(200, 56));  // converts and shrinks in one pass
}

void MainWindow::refreshTimelineEditor(bool force)
{
    if (!m_editor) return;
    if (!force && (!m_editorDock || !m_editorDock->isVisible())) {
        m_editorStale = true;
        return;
    }
    m_editorStale = false;
    const bool onTimeline = m_soloId.isEmpty();
    const tl::LengthFn len = lengthFn();
    QHash<QString, TimelineEditor::SourceInfo> infos;
    int offline = 0;
    for (const TimelineClip& c : m_project.timeline.clips) {
        if (infos.contains(c.sourceId)) continue;
        const Source* s = m_project.find(c.sourceId);
        if (!s) continue;
        TimelineEditor::SourceInfo info;
        info.name = s->displayName();
        info.frames = sourceLength(c.sourceId);
        info.timing = len(c.sourceId);
        FrameServer* srv = m_media.server(c.sourceId);
        info.online = srv && srv->frameCount() > 0;
        offline += !info.online;
        info.hasAudio = srv && srv->info().hasAudio;
        for (const auto& [f, list] : s->annotations) info.keys << f;
        for (const Track& t : s->tracks)
            for (int f : t.keys) info.keys << f;
        info.bookmarks = s->bookmarkFrames();
        for (const auto& [f, text] : s->notes) info.notes << f;
        info.noteClips = notes::clips(*s, int(info.frames));
        info.peaks = m_peaks.count(c.sourceId) ? m_peaks.at(c.sourceId) : QVector<float>();
        infos.insert(c.sourceId, info);
    }
    m_editor->setModel(m_project.timeline, std::move(infos),
                       QStringLiteral("%1  ·  %2  ·  %3")
                           .arg(m_project.timeline.name)
                           .arg(L("%1 clips", "클립 %1개").arg(m_project.timeline.videoClipCount()))
                           .arg(tc(tl::duration(m_project.timeline, len), viewFps())));
    m_editor->setLoop(onTimeline && m_project.timeline.loopEnabled, m_project.timeline.loopIn, m_project.timeline.loopOut);
    m_editor->setCurrent(onTimeline ? m_current : -1);
    QString banner;
    if (!onTimeline) banner = L("Viewing one source — click the ruler to return to the timeline", "소스 하나를 보는 중 — 눈금을 클릭하면 타임라인으로 돌아갑니다");
    if (offline) banner += (banner.isEmpty() ? QString() : QStringLiteral("  ·  ")) + L("%1 offline clip(s)", "오프라인 클립 %1개").arg(offline);
    if (m_filter.enabled()) banner += (banner.isEmpty() ? QString() : QStringLiteral("  ·  ")) + AnalysisFilter::name(m_filter.mode);
    m_editor->setBanner(banner);
}

void MainWindow::applyWaveform(QVector<float> peaks)
{
    m_wave = peaks;
    m_timeline->setWaveform(std::move(peaks));
}

bool MainWindow::editTimeline(const std::function<bool(TimelineDoc&)>& fn, const QString& what)
{
    TimelineDoc next = m_project.timeline;
    if (!fn(next)) {
        refreshClipList();
        return false;
    }
    return commitTimeline(std::move(next), what);
}

bool MainWindow::commitTimeline(TimelineDoc next, const QString& what, const QStringList& select)
{
    m_view->commitEdits();
    if (m_pending) commitEdit();
    tl::normalize(next, lengthFn());
    if (next.sameLayout(m_project.timeline)) {
        refreshClipList();
        return false;
    }
    Edit e;
    e.isTimeline = true;
    e.docBefore = std::make_shared<TimelineDoc>(m_project.timeline);
    e.docAfter = std::make_shared<TimelineDoc>(next);
    m_undo.push_back(e);
    if (m_undo.size() > 1000) m_undo.removeFirst();
    m_redo.clear();
    applyTimeline(next);
    if (m_editor && !select.isEmpty()) m_editor->setSelectedClips(select);
    setDirty(true);
    if (!what.isEmpty() && m_console) m_console->append(QStringLiteral("Timeline: %1").arg(what));
    return true;
}

void MainWindow::applyTimeline(const TimelineDoc& doc)
{
    // The playhead keeps its time, like an editing program.
    m_project.timeline.takeLayout(doc);
    if (m_project.timeline.loopIn < 0) m_project.timeline.loopIn = 0;
    m_layersKey.clear();
    invalidateMix();
    refreshClipList();
    if (!m_soloId.isEmpty()) {
        refreshTimelineEditor();
        return;
    }
    rebuildSequence();
    if (m_fxDock && m_fxDock->isVisible()) refreshFxPanel();  // undo / redo / other edits show in the dock
}

void MainWindow::setTrackState(int kind, int track, const TrackState& state)
{
    // Track switches are view settings: saved with the project, not undo steps.
    QVector<TrackState>& list = kind == 2 ? m_project.timeline.noteTracks
                                          : m_project.timeline.tracks(kind == 0 ? TimelineClip::Kind::Video : TimelineClip::Kind::Audio);
    while (list.size() <= track) list << TrackState{};
    if (list[track] == state) return;
    list[track] = state;
    setDirty(true);
    m_layersKey.clear();
    if (kind == 1) {
        invalidateMix();
        refreshWaveform();
        refreshTimelineEditor();
    } else if (kind == 0 && m_soloId.isEmpty()) {
        rebuildSequence();
    } else {
        refreshAnnotations();
        refreshTimelineEditor();
    }
}

void MainWindow::insertSources(const QStringList& ids, int index)
{
    // 1.0 entry point (project tree, Sources list): -1 = at the end, otherwise before the
    // index-th clip in timeline order.
    const QStringList order = videoClipOrder();
    int64_t frame = tl::duration(m_project.timeline, lengthFn());
    if (index >= 0 && index < order.size())
        if (const TimelineClip* c = m_project.timeline.clip(order[index])) frame = tl::span(*c, lengthFn()).start;
    QStringList valid;
    for (const QString& id : ids)
        if (m_project.find(id)) valid << id;
    if (valid.isEmpty()) return;
    if (m_project.timeline.videoClipCount() == 0)
        if (const Source* s = m_project.find(valid.first())) m_project.timeline.fps = s->fps;
    const bool ripple = index >= 0 && index < order.size();
    editTimeline([&](TimelineDoc& doc) { return tl::insertClips(doc, clipsFor(valid), frame, 0, 0, ripple, lengthFn()); },
                 L("Add Clips", "클립 추가"));
    showToast(L("Added %1 clip(s) to the timeline", "타임라인에 클립 %1개 추가").arg(valid.size()));
}

void MainWindow::dropSources(const QStringList& ids, int videoTrack, int64_t frame)
{
    QStringList valid;
    for (const QString& id : ids)
        if (m_project.find(id) && m_media.server(id)) valid << id;
    if (valid.isEmpty()) return;
    if (m_project.timeline.videoClipCount() == 0)
        if (const Source* s = m_project.find(valid.first())) m_project.timeline.fps = s->fps;
    const bool ripple = m_editor && m_editor->ripple();
    QStringList select;
    const bool done = editTimeline(
        [&](TimelineDoc& doc) {
            const QVector<TimelineClip> clips = clipsFor(valid);
            for (const TimelineClip& c : clips) select << c.uid;
            return tl::insertClips(doc, clips, frame, videoTrack, videoTrack, ripple, lengthFn());
        },
        ripple ? L("Insert", "삽입") : L("Overwrite", "덮어쓰기"));
    if (done && m_editor) m_editor->setSelectedClips(select);
    if (done) showToast(L("Placed %1 clip(s) on V%2 at %3", "V%2의 %3에 클립 %1개 배치").arg(valid.size()).arg(videoTrack + 1).arg(tc(frame, viewFps())));
}

void MainWindow::removeClip(const QString& uid)
{
    if (!m_project.timeline.clip(uid)) return;
    const bool linked = !m_editor || m_editor->linkedSelection();
    const bool ripple = m_editor && m_editor->ripple();
    editTimeline([&](TimelineDoc& doc) { return tl::remove(doc, linked ? tl::withLinks(doc, { uid }) : QSet<QString>{ uid }, ripple, lengthFn()); },
                 L("Remove Clip", "클립 빼기"));
}

void MainWindow::moveClip(const QString& uid, int index)
{
    // Order commands (Sources list, menus): reorder the clips of the track, packed back to back.
    const TimelineClip* c = m_project.timeline.clip(uid);
    if (!c || !c->isVideo()) return;
    const int track = c->track;
    QStringList order;
    for (const QString& id : videoClipOrder())
        if (const TimelineClip* x = m_project.timeline.clip(id); x && x->track == track) order << id;
    const qsizetype from = order.indexOf(uid);
    if (from < 0) return;
    order.removeAt(from);
    order.insert(std::clamp<qsizetype>(index, 0, order.size()), uid);
    editTimeline([&](TimelineDoc& doc) { return tl::reorderTrack(doc, order, lengthFn()); }, L("Reorder Clips", "클립 순서"));
}

void MainWindow::trimClip(const QString& uid, int in, int out)
{
    const TimelineClip* c = m_project.timeline.clip(uid);
    if (!c) return;
    const int64_t n = sourceLength(c->sourceId);
    if (n <= 0) return;
    in = std::clamp(in, 0, int(n - 1));
    out = out < 0 ? int(n - 1) : std::clamp(out, in, int(n - 1));
    const tl::Span s = tl::span(*c, lengthFn());
    const int64_t headDelta = s.timing.timed() ? std::llround((s.timing.info->timeOf(in) - s.timeStart) * s.timing.fps) : in - s.in;
    const int64_t tailDelta = s.timing.timed() ? std::llround((s.timing.info->timeOf(out + 1) - s.timeEnd) * s.timing.fps) : out - s.last();
    const bool ripple = m_editor && m_editor->ripple();
    const bool linked = !m_editor || m_editor->linkedSelection();
    editTimeline(
        [&](TimelineDoc& doc) {
            const QSet<QString> ids = linked ? tl::withLinks(doc, { uid }) : QSet<QString>{ uid };
            bool changed = false;
            // Lengthen first so the clip never goes through zero frames.
            if (tailDelta > 0) changed |= tl::trim(doc, ids, 1, tailDelta, ripple, lengthFn());
            if (headDelta != 0) changed |= tl::trim(doc, ids, -1, headDelta, ripple, lengthFn());
            if (tailDelta < 0) changed |= tl::trim(doc, ids, 1, tailDelta, ripple, lengthFn());
            return changed;
        },
        L("Trim", "트림"));
}

void MainWindow::splitClip(const QString& uid, int64_t global)
{
    const TimelineClip* c = m_project.timeline.clip(uid);
    if (!c) return;
    const tl::Span s = tl::span(*c, lengthFn());
    if (global <= s.start || global >= s.end()) {
        showToast(L("Put the playhead inside the clip (after its first frame) to split it.", "클립 안(첫 프레임 이후)에 재생 위치를 두고 자르세요."));
        return;
    }
    const bool linked = !m_editor || m_editor->linkedSelection();
    QStringList created;
    editTimeline([&](TimelineDoc& doc) { return tl::split(doc, linked ? tl::withLinks(doc, { uid }) : QSet<QString>{ uid }, global, lengthFn(), &created); },
                 L("Cut", "자르기"));
    if (m_editor) m_editor->setSelectedClips(created);
    showToast(L("Split at source frame %1", "소스 프레임 %1에서 잘랐습니다").arg(s.sourceAt(global - s.start)));
}

void MainWindow::splitAtPlayhead()
{
    if (!m_soloId.isEmpty()) {
        showToast(L("Splitting works on the timeline. Return to the timeline view first.", "자르기는 타임라인에서 동작합니다. 먼저 타임라인 보기로 돌아가세요."));
        return;
    }
    if (!m_editor) {
        showToast(L("Splitting clips needs the timeline editor (full edition).", "클립 자르기는 타임라인 편집기(정식 버전)에서 할 수 있습니다."));
        return;
    }
    if (m_editorStale) refreshTimelineEditor(true);
    m_editor->setCurrent(m_current);
    if (!m_editor->splitAtPlayhead())
        showToast(L("Put the playhead inside a clip (after its first frame) to split it.", "클립 안(첫 프레임 이후)에 재생 위치를 두고 자르세요."));
}

void MainWindow::showClipMenu(const QString& uid, int64_t frame, QPoint global)
{
    QMenu menu(this);
    const TimelineClip* found = m_project.timeline.clip(uid);
    if (!found) {
        menu.addAction(Icons::icon("import"), L("Import Media...", "미디어 가져오기..."), this, &MainWindow::importDialog);
        QAction* paste = menu.addAction(L("Paste at Playhead\tCtrl+V", "재생 위치에 붙여넣기\tCtrl+V"), this, [this] { m_editor->pasteAtPlayhead(); });
        Q_UNUSED(paste);
        if (m_splitAction) menu.addAction(m_splitAction);  // Edit > Split Clips at Playhead (Ctrl+B)
        menu.addAction(Icons::icon("gap"), L("Close Gap at Playhead", "재생 위치의 빈 공간 닫기"), this, [this] { m_editor->closeGapAtPlayhead(); });
        menu.addSeparator();
        menu.addAction(Icons::icon("track-add"), L("Add Video Track", "비디오 트랙 추가"), this, [this] { m_editor->addTrack(TimelineClip::Kind::Video); });
        menu.addAction(Icons::icon("track-add"), L("Add Audio Track", "오디오 트랙 추가"), this, [this] { m_editor->addTrack(TimelineClip::Kind::Audio); });
        menu.addAction(Icons::icon("fit"), L("Fit Timeline", "타임라인 전체 보기"), this, [this] { m_editor->zoomToFit(); });
        menu.exec(global);
        return;
    }
    const TimelineClip clip = *found;
    const Source* s = m_project.find(clip.sourceId);
    if (!s) return;
    const tl::LengthFn len = lengthFn();
    const tl::Span sp = tl::span(clip, len);
    const QStringList selection = m_editor->selectedClips().isEmpty() ? QStringList{ uid } : m_editor->selectedClips();
    const QSet<QString> sel(selection.begin(), selection.end());
    QAction* title = menu.addAction(QFontMetrics(menu.font()).elidedText(clip.name.isEmpty() ? s->displayName() : clip.name, Qt::ElideMiddle, 260) +
                                    QStringLiteral("   %1 · %2–%3").arg(tl::trackName(m_project.timeline, clip.kind, clip.track)).arg(sp.in).arg(sp.last()));
    title->setEnabled(false);
    menu.addSeparator();
    const bool timelineView = m_soloId.isEmpty();
    menu.addAction(L("Go to Clip Start", "클립 처음으로"), this, [this, sp] {
        if (!m_soloId.isEmpty()) setSolo(QString());
        goToFrame(sp.start);
    });
    menu.addAction(L("Go to Clip End", "클립 끝으로"), this, [this, sp] {
        if (!m_soloId.isEmpty()) setSolo(QString());
        goToFrame(sp.end() - 1);
    });
    menu.addAction(L("Mark Clip (In / Out)\tX", "클립 구간 표시 (In / Out)\tX"), this, [this, sp] {
        commitLoopOf({ true, sp.start, sp.end() - 1 }, QString());  // the timeline's In / Out
    });
    menu.addSeparator();
    const bool inside = timelineView && m_current > sp.start && m_current < sp.end();
    QAction* split = menu.addAction(Icons::icon("split"), L("Cut at Playhead\tCtrl+B", "재생 위치에서 자르기\tCtrl+B"), this, [this, uid] { splitClip(uid, m_current); });
    split->setEnabled(inside);
    const int64_t playheadSource = timelineView && sp.contains(m_current) ? sp.sourceAt(m_current - sp.start) : -1;
    QAction* setIn = menu.addAction(L("Trim Start to Playhead", "시작을 재생 위치로 트림"), this,
                                    [this, uid, playheadSource, sp] { trimClip(uid, int(playheadSource), int(sp.last())); });
    setIn->setEnabled(playheadSource > sp.in);
    QAction* setOut = menu.addAction(L("Trim End to Playhead", "끝을 재생 위치로 트림"), this,
                                     [this, uid, playheadSource, sp] { trimClip(uid, int(sp.in), int(playheadSource)); });
    setOut->setEnabled(playheadSource >= sp.in && playheadSource < sp.last());
    QAction* reset = menu.addAction(L("Reset Trim", "트림 초기화"), this, [this, uid] { trimClip(uid, 0, -1); });
    reset->setEnabled(clip.trimmed());
    menu.addAction(L("Clip Properties...", "클립 속성..."), this, [this, uid] { showClipProperties(uid); });
    menu.addSeparator();

    auto applyToSelection = [this, sel](const QString& what, std::function<void(TimelineClip&)> fn, bool sound) {
        editTimeline(
            [&](TimelineDoc& doc) {
                bool any = false;
                for (TimelineClip& c : doc.clips)
                    if (sel.contains(c.uid) && (sound ? c.isAudio() : c.isVideo()) && !tl::trackLocked(doc, c.kind, c.track)) {
                        fn(c);
                        any = true;
                    }
                return any;
            },
            what);
    };
    auto applyAll = [this, sel](const QString& what, std::function<void(TimelineClip&)> fn) {
        editTimeline(
            [&](TimelineDoc& doc) {
                for (TimelineClip& c : doc.clips)
                    if (sel.contains(c.uid)) fn(c);
                return true;
            },
            what);
    };
    QAction* enable = menu.addAction(clip.enabled ? L("Disable Clip\tD", "클립 끄기\tD") : L("Enable Clip\tD", "클립 켜기\tD"), this,
                                     [applyAll, on = !clip.enabled] { applyAll(on ? L("Enable Clip", "클립 켜기") : L("Disable Clip", "클립 끄기"), [on](TimelineClip& c) { c.enabled = on; }); });
    Q_UNUSED(enable);
    if (!clip.link.isEmpty()) {
        menu.addAction(Icons::icon("link"), L("Unlink Picture / Sound", "영상 / 소리 연결 해제"), this, [this, uid, partner = clip.link] {
            editTimeline(
                [&](TimelineDoc& doc) {
                    for (TimelineClip& c : doc.clips)
                        if (c.uid == uid || c.uid == partner) c.link.clear();
                    return true;
                },
                L("Unlink", "연결 해제"));
        });
    } else {
        // Link a video and a sound clip of the selection.
        QString v, a;
        for (const QString& id : selection)
            if (const TimelineClip* c = m_project.timeline.clip(id); c && c->link.isEmpty()) (c->isVideo() ? v : a) = id;
        if (!v.isEmpty() && !a.isEmpty())
            menu.addAction(Icons::icon("link"), L("Link Picture / Sound", "영상 / 소리 연결"), this, [this, v, a] {
                editTimeline(
                    [&](TimelineDoc& doc) {
                        doc.clip(v)->link = a;
                        doc.clip(a)->link = v;
                        return true;
                    },
                    L("Link", "연결"));
            });
    }
    QMenu* colours = menu.addMenu(L("Clip Color", "클립 색상"));
    const QList<std::pair<QString, QColor>> palette = {
        { L("Automatic", "자동"), QColor() },
        { L("Orange", "주황"), QColor(0xe0, 0x82, 0x3d) }, { L("Red", "빨강"), QColor(0xd9, 0x4f, 0x4f) },
        { L("Yellow", "노랑"), QColor(0xd6, 0xb6, 0x3a) }, { L("Green", "초록"), QColor(0x5c, 0xae, 0x63) },
        { L("Teal", "청록"), QColor(0x3e, 0xa8, 0xa0) }, { L("Blue", "파랑"), QColor(0x4f, 0x7f, 0xd9) },
        { L("Purple", "보라"), QColor(0x95, 0x6b, 0xd6) }, { L("Pink", "분홍"), QColor(0xd9, 0x6b, 0xae) },
    };
    for (const auto& [name, c] : palette)
        colours->addAction(c.isValid() ? colorIcon(c) : QIcon(), name, this,
                           [applyAll, c] { applyAll(L("Clip Color", "클립 색상"), [c](TimelineClip& x) { x.color = c; }); });

    if (clip.isVideo()) {
        QMenu* opacity = menu.addMenu(L("Opacity", "불투명도"));
        for (int pct : { 100, 75, 50, 25 }) {
            QAction* a = opacity->addAction(QStringLiteral("%1%").arg(pct), this, [applyToSelection, pct] {
                applyToSelection(L("Opacity", "불투명도"), [pct](TimelineClip& c) { c.opacity = pct / 100.0; }, false);
            });
            a->setCheckable(true);
            a->setChecked(qRound(clip.opacity * 100) == pct);
        }
        QMenu* blend = menu.addMenu(L("Composite Mode", "합성 모드"));
        const QList<std::pair<QString, BlendMode>> modes = {
            { L("Normal", "보통"), BlendMode::Normal }, { L("Add", "더하기"), BlendMode::Add },
            { L("Screen", "스크린"), BlendMode::Screen }, { L("Multiply", "곱하기"), BlendMode::Multiply },
            { L("Difference (compare takes)", "차이 (테이크 비교)"), BlendMode::Difference },
        };
        for (const auto& [name, mode] : modes) {
            QAction* a = blend->addAction(name, this, [applyToSelection, mode] {
                applyToSelection(L("Composite Mode", "합성 모드"), [mode](TimelineClip& c) { c.blend = mode; }, false);
            });
            a->setCheckable(true);
            a->setChecked(clip.blend == mode);
        }
        // 1.2.9: adjustments (fx) of the clip, or of every selected video clip.
        QMenu* fxMenu = menu.addMenu(L("Adjustments (fx)", "보정 (fx)"));
        fxMenu->setObjectName("ClipFxMenu");
        fxMenu->addAction(L("Edit Adjustments...", "보정 편집..."), this, [this, uid] { showClipProperties(uid); });
        QStringList fxClips;
        for (const QString& id : selection)
            if (const TimelineClip* c = m_project.timeline.clip(id); c && c->isVideo()) fxClips << id;
        if (!fxClips.contains(uid)) fxClips = { uid };
        fillFxMenu(fxMenu, fxClips, QString(), QStringLiteral("ClipFx"));
        fxMenu->addSeparator();
        fxMenu->addAction(L("Adjustments Panel", "보정 패널 열기"), this, [this] { setPanelVisible(m_fxDock, true); });
        QMenu* pip = menu.addMenu(L("Picture in Picture", "화면 속 화면"));
        const QList<std::tuple<QString, double, double, double>> spots = {
            { L("Full Frame", "전체 화면"), 1.0, 0.0, 0.0 },
            { L("Top Left · 35%", "왼쪽 위 · 35%"), 0.35, -0.3, -0.3 }, { L("Top Right · 35%", "오른쪽 위 · 35%"), 0.35, 0.3, -0.3 },
            { L("Bottom Left · 35%", "왼쪽 아래 · 35%"), 0.35, -0.3, 0.3 }, { L("Bottom Right · 35%", "오른쪽 아래 · 35%"), 0.35, 0.3, 0.3 },
            { L("Left Half", "왼쪽 절반"), 0.5, -0.25, 0.0 }, { L("Right Half", "오른쪽 절반"), 0.5, 0.25, 0.0 },
        };
        for (const auto& [name, scale, x, y] : spots)
            pip->addAction(name, this, [applyToSelection, scale, x, y] {
                applyToSelection(L("Picture in Picture", "화면 속 화면"), [=](TimelineClip& c) {
                    c.scale = scale;
                    c.posX = x;
                    c.posY = y;
                }, false);
            });
    } else {
        QMenu* gain = menu.addMenu(Icons::icon("volume"), L("Clip Gain", "클립 게인"));
        for (double db : { 6.0, 3.0, 0.0, -3.0, -6.0, -12.0, -24.0 }) {
            QAction* a = gain->addAction(QStringLiteral("%1%2 dB").arg(db > 0 ? "+" : "").arg(db, 0, 'f', 0), this, [applyToSelection, db] {
                applyToSelection(L("Clip Gain", "클립 게인"), [db](TimelineClip& c) { c.gainDb = db; }, true);
            });
            a->setCheckable(true);
            a->setChecked(std::abs(clip.gainDb - db) < 0.05);
        }
        menu.addAction(Icons::icon(clip.muted ? "volume" : "mute"), clip.muted ? L("Unmute Clip", "클립 소리 켜기") : L("Mute Clip", "클립 음소거"), this,
                       [applyToSelection, on = !clip.muted] { applyToSelection(L("Mute Clip", "클립 음소거"), [on](TimelineClip& c) { c.muted = on; }, true); });
        QMenu* fades = menu.addMenu(L("Fades", "페이드"));
        const int fps = std::max(1, int(std::round(viewFps())));
        for (int frames : { 0, fps / 4, fps / 2, fps }) {
            fades->addAction(frames == 0 ? L("No Fades", "페이드 없음") : L("%1 frames in / out", "%1프레임 인 / 아웃").arg(frames), this, [applyToSelection, frames] {
                applyToSelection(L("Fades", "페이드"), [frames](TimelineClip& c) {
                    c.fadeIn = frames;
                    c.fadeOut = frames;
                }, true);
            });
        }
    }
    menu.addSeparator();
    menu.addAction(L("Copy\tCtrl+C", "복사\tCtrl+C"), this, [this] { m_editor->copySelection(); });
    menu.addAction(L("Duplicate After", "뒤에 복제"), this, [this, sel] {
        editTimeline(
            [&](TimelineDoc& doc) {
                int64_t first = std::numeric_limits<int64_t>::max(), last = 0;
                for (const TimelineClip& c : doc.clips)
                    if (sel.contains(c.uid)) {
                        const tl::Span s = tl::span(c, lengthFn());
                        first = std::min(first, s.start);
                        last = std::max(last, s.end());
                    }
                return first < last && tl::moveOverwrite(doc, sel, last - first, 0, 0, true, lengthFn());
            },
            L("Duplicate", "복제"));
    });
    menu.addAction(Icons::icon("trash"), L("Delete (leave gap)\tDelete", "삭제 (빈 공간 유지)\tDelete"), this, [this] { m_editor->deleteSelection(false); });
    menu.addAction(Icons::icon("ripple"), L("Ripple Delete\tShift+Delete", "리플 삭제\tShift+Delete"), this, [this] { m_editor->deleteSelection(true); });
    menu.addSeparator();
    const QString sourceId = clip.sourceId;
    menu.addAction(L("View Source as A", "소스를 A로 보기"), this, [this, sourceId] { chooseA(sourceId); });
    menu.addAction(Icons::icon("compare"), L("Compare as B", "B로 비교"), this, [this, sourceId] { chooseB(sourceId); });
    menu.addAction(L("Show in Explorer", "탐색기에서 보기"), this, [file = s->media.firstFile()] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(file).absolutePath()));
    });
    Q_UNUSED(frame);
    menu.exec(global);
}

void MainWindow::showClipProperties(const QString& uid)
{
    const TimelineClip* found = m_project.timeline.clip(uid);
    if (!found) return;
    const TimelineClip c = *found;
    const tl::Span sp = tl::span(c, lengthFn());
    const int64_t n = sourceLength(c.sourceId);
    QDialog d(this);
    d.setObjectName("ClipPropertiesDialog");
    d.setWindowTitle(L("Clip Properties", "클립 속성"));
    auto* form = new QFormLayout(&d);
    auto* name = new QLineEdit(c.name);
    if (const Source* s = m_project.find(c.sourceId)) name->setPlaceholderText(s->displayName());
    form->addRow(L("Name", "이름"), name);
    auto* start = new QSpinBox;
    start->setRange(0, 100000000);
    start->setValue(int(sp.start));
    form->addRow(L("Timeline start (frame)", "타임라인 시작 (프레임)"), start);
    auto* in = new QSpinBox;
    auto* out = new QSpinBox;
    in->setRange(0, int(std::max<int64_t>(0, n - 1)));
    out->setRange(0, int(std::max<int64_t>(0, n - 1)));
    in->setValue(int(sp.in));
    out->setValue(int(sp.last()));
    form->addRow(L("In (source frame)", "In (소스 프레임)"), in);
    form->addRow(L("Out (source frame)", "Out (소스 프레임)"), out);
    auto* track = new QSpinBox;
    track->setRange(1, 64);
    track->setValue(c.track + 1);
    track->setPrefix(c.isVideo() ? QStringLiteral("V") : QStringLiteral("A"));
    form->addRow(L("Track", "트랙"), track);
    QDoubleSpinBox *opacity = nullptr, *scale = nullptr, *x = nullptr, *y = nullptr, *gain = nullptr;
    QSpinBox *fadeIn = nullptr, *fadeOut = nullptr;
    QComboBox* blend = nullptr;
    AdjustEditor* fx = nullptr;
    if (c.isVideo()) {
        opacity = new QDoubleSpinBox;
        opacity->setRange(0, 100);
        opacity->setSuffix(QStringLiteral(" %"));
        opacity->setValue(c.opacity * 100);
        form->addRow(L("Opacity", "불투명도"), opacity);
        blend = new QComboBox;
        blend->addItems({ L("Normal", "보통"), L("Add", "더하기"), L("Screen", "스크린"), L("Multiply", "곱하기"), L("Difference", "차이") });
        blend->setCurrentIndex(int(c.blend));
        form->addRow(L("Composite", "합성"), blend);
        scale = new QDoubleSpinBox;
        scale->setRange(1, 2000);
        scale->setSuffix(QStringLiteral(" %"));
        scale->setValue(c.scale * 100);
        form->addRow(L("Zoom", "크기"), scale);
        x = new QDoubleSpinBox;
        y = new QDoubleSpinBox;
        for (QDoubleSpinBox* b : { x, y }) {
            b->setRange(-1000, 1000);
            b->setSuffix(QStringLiteral(" %"));
            b->setDecimals(1);
        }
        x->setValue(c.posX * 100);
        y->setValue(c.posY * 100);
        form->addRow(L("Position X (canvas %)", "위치 X (캔버스 %)"), x);
        form->addRow(L("Position Y (canvas %)", "위치 Y (캔버스 %)"), y);
        // 1.2.9: adjustments (fx). The viewer previews them while the dialog is open; the clip
        // gets its old stack back before the edit is committed, so OK is one undo step.
        fx = new AdjustEditor(c.adjust);
        if (m_soloId.isEmpty() && sp.contains(m_current)) fx->setFrame(sp.sourceAt(m_current - sp.start));
        form->addRow(L("Adjustments (fx)", "보정 (fx)"), fx);
        connect(fx, &AdjustEditor::changed, &d, [this, uid, fx] {
            if (TimelineClip* live = m_project.timeline.clip(uid)) {
                live->adjust = fx->stack();
                m_layersKey.clear();
                goToFrame(m_current);
            }
        });
    } else {
        gain = new QDoubleSpinBox;
        gain->setRange(-60, 24);
        gain->setDecimals(1);
        gain->setSuffix(QStringLiteral(" dB"));
        gain->setValue(c.gainDb);
        form->addRow(L("Gain", "게인"), gain);
        fadeIn = new QSpinBox;
        fadeOut = new QSpinBox;
        fadeIn->setRange(0, int(sp.count));
        fadeOut->setRange(0, int(sp.count));
        fadeIn->setValue(c.fadeIn);
        fadeOut->setValue(c.fadeOut);
        form->addRow(L("Fade in (frames)", "페이드 인 (프레임)"), fadeIn);
        form->addRow(L("Fade out (frames)", "페이드 아웃 (프레임)"), fadeOut);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    const bool accepted = d.exec() == QDialog::Accepted;
    if (fx)
        if (TimelineClip* live = m_project.timeline.clip(uid); live && live->adjust != c.adjust) {
            live->adjust = c.adjust;  // preview over: back to the committed stack
            m_layersKey.clear();
            if (!accepted) goToFrame(m_current);
        }
    if (!accepted) return;
    editTimeline(
        [&](TimelineDoc& doc) {
            TimelineClip* t = doc.clip(uid);
            if (!t) return false;
            t->name = name->text().trimmed();
            const int lo = std::min(in->value(), out->value()), hi = std::max(in->value(), out->value());
            if (lo != sp.in) t->sourceStart = -1;
            if (hi != sp.last()) t->sourceEnd = -1;
            t->in = lo;
            t->out = n > 0 && hi >= n - 1 ? -1 : hi;
            t->start = start->value();
            t->track = track->value() - 1;
            if (c.isVideo()) {
                t->opacity = opacity->value() / 100.0;
                t->blend = BlendMode(blend->currentIndex());
                t->scale = scale->value() / 100.0;
                t->posX = x->value() / 100.0;
                t->posY = y->value() / 100.0;
                t->adjust = fx->stack();
            } else {
                t->gainDb = gain->value();
                t->fadeIn = fadeIn->value();
                t->fadeOut = fadeOut->value();
            }
            // The clip goes where the numbers say; whatever was there gives way (overwrite).
            const tl::Span ns = tl::span(*t, lengthFn());
            while (doc.tracks(t->kind).size() <= t->track) doc.tracks(t->kind) << TrackState{};
            tl::clearRange(doc, t->kind, t->track, ns.start, ns.end(), { uid }, lengthFn());
            return true;
        },
        L("Clip Properties", "클립 속성"));
}

void MainWindow::showTrackMenu(int kind, int track, QPoint global)
{
    QMenu menu(this);
    const bool notesLane = kind == 2;
    const TimelineClip::Kind k = kind == 0 ? TimelineClip::Kind::Video : TimelineClip::Kind::Audio;
    QVector<TrackState>& list = notesLane ? m_project.timeline.noteTracks : m_project.timeline.tracks(k);
    const TrackState st = list.value(track);
    const QString name = notesLane ? (st.name.isEmpty() ? QStringLiteral("N%1").arg(track + 1) : st.name) : tl::trackName(m_project.timeline, k, track);
    addTitle(menu, notesLane ? L("Annotation lane %1", "주석 레인 %1").arg(name) : name);
    menu.addSeparator();
    menu.addAction(L("Rename...", "이름 바꾸기..."), this, [this, kind, track, st, name] {
        bool ok = false;
        const QString text = QInputDialog::getText(this, L("Track Name", "트랙 이름"), L("Name", "이름"), QLineEdit::Normal, name, &ok);
        if (!ok) return;
        TrackState next = st;
        next.name = text.trimmed();
        setTrackState(kind, track, next);
    });
    if (kind == 1) {
        menu.addAction(st.visible ? L("Mute Track", "트랙 음소거") : L("Unmute Track", "트랙 소리 켜기"), this, [this, kind, track, st] {
            TrackState next = st;
            next.visible = !st.visible;
            setTrackState(kind, track, next);
        });
        menu.addAction(st.solo ? L("Unsolo", "솔로 해제") : L("Solo", "솔로"), this, [this, kind, track, st] {
            TrackState next = st;
            next.solo = !st.solo;
            setTrackState(kind, track, next);
        });
        QMenu* gain = menu.addMenu(L("Track Gain", "트랙 게인"));
        for (double db : { 6.0, 3.0, 0.0, -3.0, -6.0, -12.0 }) {
            QAction* a = gain->addAction(QStringLiteral("%1%2 dB").arg(db > 0 ? "+" : "").arg(db, 0, 'f', 0), this, [this, kind, track, st, db] {
                TrackState next = st;
                next.gainDb = db;
                setTrackState(kind, track, next);
            });
            a->setCheckable(true);
            a->setChecked(std::abs(st.gainDb - db) < 0.05);
        }
    } else {
        menu.addAction(st.visible ? L("Hide Track", "트랙 숨기기") : L("Show Track", "트랙 보이기"), this, [this, kind, track, st] {
            TrackState next = st;
            next.visible = !st.visible;
            setTrackState(kind, track, next);
        });
    }
    menu.addAction(st.locked ? L("Unlock Track", "트랙 잠금 해제") : L("Lock Track", "트랙 잠금"), this, [this, kind, track, st] {
        TrackState next = st;
        next.locked = !st.locked;
        setTrackState(kind, track, next);
    });
    menu.addSeparator();
    if (notesLane) {
        menu.addAction(Icons::icon("track-add"), L("Add Annotation Lane", "주석 레인 추가"), this, [this] {
            m_project.timeline.noteTracks << TrackState{};
            setDirty(true);
            refreshTimelineEditor();
        });
    } else {
        menu.addAction(Icons::icon("track-add"), kind == 0 ? L("Add Video Track", "비디오 트랙 추가") : L("Add Audio Track", "오디오 트랙 추가"), this,
                       [this, k] { m_editor->addTrack(k); });
        bool empty = true;
        for (const TimelineClip& c : m_project.timeline.clips) empty = empty && !(c.kind == k && c.track == track);
        QAction* del = menu.addAction(Icons::icon("trash"), L("Delete Track", "트랙 삭제"), this, [this, k, track, empty] {
            if (!empty && QMessageBox::question(this, L("Delete Track", "트랙 삭제"), L("Delete the track and its clips?", "트랙과 그 안의 클립을 삭제할까요?")) != QMessageBox::Yes)
                return;
            editTimeline(
                [&](TimelineDoc& doc) {
                    QSet<QString> gone;
                    for (const TimelineClip& c : doc.clips)
                        if (c.kind == k && c.track == track) gone.insert(c.uid);
                    tl::remove(doc, gone, false, lengthFn());
                    for (TimelineClip& c : doc.clips)
                        if (c.kind == k && c.track > track) --c.track;
                    QVector<TrackState>& tracks = doc.tracks(k);
                    if (tracks.size() > 1 && track < tracks.size()) tracks.removeAt(track);
                    return true;
                },
                L("Delete Track", "트랙 삭제"));
        });
        del->setEnabled(m_project.timeline.tracks(k).size() > 1);
    }
    menu.exec(global);
}

// ---------------------------------------------------------------------------- annotation clips

bool MainWindow::editNoteClips(const QString& sourceId, const std::function<bool(Source&, int)>& fn, const QString& what)
{
    m_view->commitEdits();
    if (m_pending) commitEdit();
    Source* s = m_project.find(sourceId);
    if (!s) return false;
    auto before = std::make_shared<std::map<int, AnnotationList>>(s->annotations);
    if (!fn(*s, int(std::max<int64_t>(sourceLength(sourceId), s->frameCount)))) return false;
    Edit e;
    e.isNoteClips = true;
    e.sourceId = sourceId;
    e.keysBefore = before;
    e.keysAfter = std::make_shared<std::map<int, AnnotationList>>(s->annotations);
    m_undo.push_back(e);
    if (m_undo.size() > 1000) m_undo.removeFirst();
    m_redo.clear();
    ++m_annotationRev;
    setDirty(true);
    refreshAnnotations();
    refreshMarks();
    if (m_console) m_console->append(QStringLiteral("Annotations: %1").arg(what));
    return true;
}

QHash<QString, int> MainWindow::noteLanes(const Source& s)
{
    if (m_laneRev.value(s.id, ~quint64(0)) != m_annotationRev) {
        m_laneCache.insert(s.id, notes::lanes(s, int(std::max<int64_t>(sourceLength(s.id), s.frameCount))));
        m_laneRev.insert(s.id, m_annotationRev);
    }
    return m_laneCache.value(s.id);
}

void MainWindow::selectNoteClip(const QString& sourceId, const QString& key)
{
    const Source* s = m_project.find(sourceId);
    if (!s) return;
    const QVector<NoteClip> list = notes::clips(*s, int(std::max<int64_t>(sourceLength(sourceId), s->frameCount)));
    const auto it = std::find_if(list.begin(), list.end(), [&](const NoteClip& n) { return n.key == key; });
    if (it == list.end()) return;
    // Show it: stay if the playhead is already on it, otherwise go to its first frame.
    const Loc loc = locate(m_current);
    const bool visible = loc && loc.source->id == sourceId && loc.rawLocal >= it->first && loc.rawLocal <= it->last;
    if (!visible) {
        const int64_t g = m_seq.globalFor(sourceId, it->first, m_seq.indexAt(m_current));
        if (g >= 0) {
            if (m_playing) stopPlayback();
            goToFrame(g);
        }
    }
    if (m_view->tool() != Tool::Select) setTool(Tool::Select);
    m_view->setSelection(it->ids);
}

void MainWindow::showNoteMenu(const QString& sourceId, const QString& key, int64_t frame, QPoint global)
{
    const Source* s = m_project.find(sourceId);
    if (!s) return;
    const int length = int(std::max<int64_t>(sourceLength(sourceId), s->frameCount));
    const QVector<NoteClip> list = notes::clips(*s, length);
    const auto it = std::find_if(list.begin(), list.end(), [&](const NoteClip& n) { return n.key == key; });
    if (it == list.end()) return;
    const NoteClip clip = *it;
    QMenu menu(this);
    addTitle(menu, QStringLiteral("%1   %2–%3").arg(QFontMetrics(menu.font()).elidedText(clip.label, Qt::ElideRight, 220)).arg(clip.first).arg(clip.last));
    menu.addSeparator();
    const Loc loc = locate(m_current);
    const int local = loc && loc.source->id == sourceId ? int(loc.rawLocal) : -1;
    menu.addAction(L("Select Objects", "객체 선택"), this, [this, sourceId, key] { selectNoteClip(sourceId, key); });
    QAction* cut = menu.addAction(Icons::icon("split"), L("Cut at Playhead", "재생 위치에서 자르기"), this, [this, sourceId, key, local] {
        editNoteClips(sourceId, [&](Source& src, int len) { return notes::split(src, len, key, local); }, L("Cut Annotation", "주석 자르기"));
    });
    cut->setEnabled(local > clip.first && local <= clip.last);
    QAction* toHere = menu.addAction(L("Extend to Playhead", "재생 위치까지 늘이기"), this, [this, sourceId, key, local, clip] {
        editNoteClips(sourceId, [&](Source& src, int len) { return notes::trim(src, len, key, std::min(clip.first, local), std::max(clip.last, local)); },
                      L("Trim Annotation", "주석 길이"));
    });
    toHere->setEnabled(local >= 0 && (local < clip.first || local > clip.last));
    QAction* endHere = menu.addAction(L("End at Playhead", "재생 위치에서 끝내기"), this, [this, sourceId, key, local, clip] {
        editNoteClips(sourceId, [&](Source& src, int len) { return notes::trim(src, len, key, clip.first, local); }, L("Trim Annotation", "주석 길이"));
    });
    endHere->setEnabled(local >= clip.first && local < clip.last);
    menu.addAction(L("Hold to End of Clip", "클립 끝까지 유지"), this, [this, sourceId, key, clip, length] {
        editNoteClips(sourceId, [&](Source& src, int len) { return notes::trim(src, len, key, clip.first, length - 1); }, L("Trim Annotation", "주석 길이"));
    });
    menu.addAction(L("Set Duration...", "길이 지정..."), this, [this, sourceId, key, clip] {
        bool ok = false;
        const int frames = QInputDialog::getInt(this, L("Annotation Duration", "주석 길이"), L("Frames", "프레임"), clip.last - clip.first + 1, 1, 1000000, 1, &ok);
        if (ok) editNoteClips(sourceId, [&](Source& src, int len) { return notes::trim(src, len, key, clip.first, clip.first + frames - 1); }, L("Trim Annotation", "주석 길이"));
    });
    menu.addSeparator();
    QMenu* lane = menu.addMenu(L("Move to Lane", "레인으로 이동"));
    for (int l = 0; l < std::max<int>(int(m_project.timeline.noteTracks.size()), clip.lane + 2); ++l) {
        QAction* a = lane->addAction(QStringLiteral("N%1").arg(l + 1), this, [this, sourceId, key, clip, l] {
            editNoteClips(sourceId, [&](Source& src, int len) { return notes::move(src, len, key, clip.first, l); }, L("Move Annotation", "주석 이동"));
        });
        a->setCheckable(true);
        a->setChecked(l == clip.lane);
    }
    QMenu* colours = menu.addMenu(L("Clip Color", "클립 색상"));
    const QList<std::pair<QString, QColor>> palette = {
        { L("Automatic (drawing colour)", "자동 (그림 색)"), QColor() },
        { L("Red", "빨강"), QColor(0xe5, 0x48, 0x3e) }, { L("Orange", "주황"), QColor(0xe8, 0x8a, 0x3a) },
        { L("Yellow", "노랑"), QColor(0xe8, 0xc5, 0x3a) }, { L("Green", "초록"), QColor(0x4c, 0xb0, 0x5c) },
        { L("Blue", "파랑"), QColor(0x4a, 0x86, 0xe0) }, { L("Purple", "보라"), QColor(0x9a, 0x6a, 0xe0) },
        { L("White", "흰색"), QColor(0xf0, 0xf0, 0xf0) },
    };
    for (const auto& [name, c] : palette) {
        colours->addAction(c.isValid() ? colorIcon(c) : QIcon(), name, this, [this, sourceId, key, c] {
            editNoteClips(sourceId, [&](Source& src, int len) { return notes::setColor(src, len, key, c, false); }, L("Clip Color", "클립 색상"));
        });
    }
    colours->addSeparator();
    for (const auto& [name, c] : palette)
        if (c.isValid())
            colours->addAction(colorIcon(c), L("Recolour drawing: %1", "그림 색 바꾸기: %1").arg(name), this, [this, sourceId, key, c] {
                editNoteClips(sourceId, [&](Source& src, int len) { return notes::setColor(src, len, key, c, true); }, L("Recolour", "색 바꾸기"));
            });
    menu.addAction(Icons::icon(clip.locked ? "unlock" : "lock"), clip.locked ? L("Unlock", "잠금 해제") : L("Lock", "잠금"), this,
                   [this, sourceId, key, on = !clip.locked] {
                       editNoteClips(sourceId, [&](Source& src, int len) { return notes::setLocked(src, len, key, on); }, L("Lock Annotation", "주석 잠금"));
                   });
    menu.addAction(L("Duplicate After", "뒤에 복제"), this, [this, sourceId, key, clip] {
        editNoteClips(sourceId, [&](Source& src, int len) { return notes::duplicate(src, len, key, clip.last + 1); }, L("Duplicate Annotation", "주석 복제"));
    });
    menu.addSeparator();
    menu.addAction(Icons::icon("trash"), L("Delete", "삭제"), this, [this, sourceId, key] {
        editNoteClips(sourceId, [&](Source& src, int len) { return notes::erase(src, len, { key }); }, L("Delete Annotation", "주석 삭제"));
    });
    Q_UNUSED(frame);
    menu.exec(global);
}

// ============================================================================ Easy 2D Animation

void MainWindow::buildAnimPanel()
{
    m_animDock = new QDockWidget(L("Easy 2D Animation", "이지 2D 애니메이션"), this);
    m_animDock->setObjectName("AnimPanel");
    m_animDock->toggleViewAction()->setObjectName("ToggleAnimPanel");
    m_animDock->setAllowedAreas(Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);

    auto* container = new QWidget;
    auto* cl = new QVBoxLayout(container);
    cl->setContentsMargins(0, 0, 0, 0);
    cl->setSpacing(0);
    m_animList = new AnimFrameList;
    m_animList->setObjectName("AnimFrameList");
    m_animList->setViewMode(QListWidget::ListMode);
    m_animList->setFlow(QListWidget::TopToBottom);
    m_animList->setWrapping(true);
    m_animList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_animList->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_animList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_animList->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_animList->setUniformItemSizes(true);
    m_animList->setSpacing(3);
    m_animList->setIconSize(QSize(48, 32));
    m_animList->setItemDelegate(new AnimFrameDelegate(m_animList));
    m_animList->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    // Frames are reordered by dragging; the drop is applied to the animation data model.
    auto* frameList = static_cast<AnimFrameList*>(m_animList);
    frameList->onFrameDrop = [this](int from, int to) { onFramesReordered(from, to); };
    frameList->onDeletePressed = [this] { deleteAnimFrame(); };
    cl->addWidget(m_animList, 1);
    // Easy 2D Animation is a frame strip: it belongs at the bottom of the workspace.
    m_animDock->setWidget(container);
    addDockWidget(Qt::BottomDockWidgetArea, m_animDock);
    m_animDock->hide();  // shown automatically in 2D animation mode

    // Frame selection -> go to that frame (last item = + Add Frame)
    connect(m_animList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0 || !m_animList) return;
        const QListWidgetItem* item = m_animList->item(row);
        if (!item) return;
        if (item->data(Qt::UserRole).toString() == "+") {
            // Add Frame tile clicked. Defer the rebuild so we never clear the list while Qt is
            // still delivering this signal with a pointer into it.
            QTimer::singleShot(0, this, [this] { addAnimFrame(); });
            return;
        }
        goToFrame(item->data(Qt::UserRole).toLongLong());
    });

    // Geometry is owned by AnimFrameDelegate (explicit sizeHint + fixed grid), so the panel can
    // change orientation without Qt ever collapsing the thumbnails into thin strips.
    auto applyLayout = [this](bool bottom) {
        if (!m_animList) return;
        configureAnimList(m_animList, bottom);
        // Keep a sane minimum so the strip can never be crushed, whatever the dock does.
        m_animDock->setMinimumHeight(bottom ? layerui::kItemH + 52 : 0);
        // First time the strip is laid out with no saved user size: fit it to the workspace.
        // One shot only — a height/width the user adjusted is never forced again, and a saved
        // layout always wins because `layout/state` is non-empty.
        const bool hasSavedLayout = !QSettings().value("layout/state").toByteArray().isEmpty();
        if (!m_animInitialSized && !hasSavedLayout && !m_animDock->isHidden()) {
            m_animInitialSized = true;
            QTimer::singleShot(0, this, [this, bottom] {
                if (!m_animDock) return;
                if (bottom && dockWidgetArea(m_animDock) == Qt::BottomDockWidgetArea) {
                    const QList<QDockWidget*> docks{ m_animDock };
                    const QList<int> heights{ initialAnimHeight() };
                    resizeDocks(docks, heights, Qt::Vertical);
                } else if (!bottom && dockWidgetArea(m_animDock) == Qt::RightDockWidgetArea) {
                    // Compact default: a single 160 px row plus margins, no wasted width.
                    const QList<QDockWidget*> docks{ m_animDock };
                    const QList<int> widths{ layerui::kListRowW + 24 };
                    resizeDocks(docks, widths, Qt::Horizontal);
                }
            });
        }
        refreshAnimPanel();
    };

    connect(m_animDock, &QDockWidget::dockLocationChanged, this, [this, applyLayout](Qt::DockWidgetArea area) {
        if (area == Qt::NoDockWidgetArea) return;  // floating: keep the current layout
        applyLayout(area == Qt::BottomDockWidgetArea);
    });
    // Showing the panel is also a layout change (dockLocationChanged does not fire for a dock
    // created at its final position, nor when a saved layout is restored); defer so the dock
    // geometry has settled.
    connect(m_animDock, &QDockWidget::visibilityChanged, this, [this, applyLayout](bool visible) {
        if (!visible) return;
        QTimer::singleShot(0, this, [this, applyLayout] { applyLayout(dockWidgetArea(m_animDock) == Qt::BottomDockWidgetArea); });
    });
    applyLayout(true);  // the frame strip starts at the bottom
}

void MainWindow::refreshAnimPanel()
{
    if (!m_animList || !m_animDock || m_animDock->isHidden()) return;
    // A refresh must never move the user's selection. Rebuilding the list resets currentRow to -1,
    // and the old code then fell back to row 0, which is why drawing on frame 6 lit up frame 1.
    const QSignalBlocker block(m_animList);
    const int64_t keepFrame = m_current;
    const int keepScroll = m_animList->horizontalScrollBar()->value();
    m_animList->clear();
    if (m_soloId.isEmpty()) return;
    const Source* src = m_project.find(m_soloId);
    if (!src || src->media.kind != MediaRef::Kind::Canvas) return;
    const int64_t count = src->frameCount;
    const bool bottom = m_animList->viewMode() == QListWidget::IconMode;
    const QSize thumb = bottom ? QSize(layerui::kFrameThumbW, layerui::kFrameThumbH)
                               : QSize(layerui::kListThumbW, layerui::kListThumbH);
    const QSize hint = bottom ? QSize(layerui::kItemW, layerui::kItemH)
                              : QSize(layerui::kListRowW, layerui::kListRowH);
    int keepRow = -1;
    for (int64_t f = 0; f < count; ++f) {
        auto* item = new QListWidgetItem(m_animList);
        item->setText(QString::number(f + 1));
        item->setData(Qt::UserRole, QVariant::fromValue<qint64>(f));
        item->setData(RoleFrameImage, QVariant::fromValue(renderFrameThumb(*src, int(f), thumb, false)));
        item->setSizeHint(hint);
        item->setFlags((item->flags() | Qt::ItemIsSelectable) & ~Qt::ItemIsDragEnabled);
        if (f == keepFrame) keepRow = m_animList->row(item);
    }
    // + Add Frame tile at the end (same item dimensions as a real frame)
    auto* addItem = new QListWidgetItem(m_animList);
    addItem->setText(L("+", "+"));
    addItem->setData(Qt::UserRole, QStringLiteral("+"));
    addItem->setData(RoleFrameImage, QVariant::fromValue(renderFrameThumb(*src, -1, thumb, true)));
    addItem->setSizeHint(hint);
    addItem->setFlags((addItem->flags() | Qt::ItemIsSelectable) & ~Qt::ItemIsDragEnabled);
    // Restore exactly what the user was looking at; never silently select frame 1.
    if (keepRow >= 0)
        m_animList->setCurrentRow(keepRow);
    else
        m_animList->clearSelection();
    m_animList->horizontalScrollBar()->setValue(keepScroll);
}

void MainWindow::addAnimFrame()
{
    if (m_soloId.isEmpty()) return;
    Source* src = m_project.find(m_soloId);
    if (!src || src->media.kind != MediaRef::Kind::Canvas) return;
    // Sparse architecture: adding a frame only extends the exposure. No explicit key is created,
    // so Hold mode keeps showing the previous state and Explicit Only stays empty.
    src->frameCount = src->frameCount + 1;
    // The frame source itself must grow too, otherwise the playhead cannot reach the new frame.
    if (FrameServer* srv = m_media.server(m_soloId)) srv->setFrameCount(src->frameCount);
    setDirty(true);
    rebuildSequence();  // re-derive the sequence length from the (now larger) source
    refreshAnimPanel();
    goToFrame(src->frameCount - 1);
    // Bring the new frame into view. Bottom strip: go to the rightmost practical position so the
    // new frame and the "+ Add Frame" tile are both visible. Right sidebar: scroll down to the row.
    // Deferred until the rebuilt items have been laid out.
    QTimer::singleShot(0, this, [this] {
        if (!m_animList) return;
        const int row = m_animList->count() - 2;  // the last frame, just before the "+" tile
        if (row >= 0) {
            if (QListWidgetItem* item = m_animList->item(row))
                m_animList->scrollToItem(item, QAbstractItemView::PositionAtCenter);
        }
        if (m_animList->viewMode() == QListWidget::IconMode) {
            if (QScrollBar* bar = m_animList->horizontalScrollBar()) bar->setValue(bar->maximum());
        }
    });
}

int MainWindow::initialAnimHeight() const
{
    // A full frame item plus the dock title bar and a little breathing room, scaled to the space the
    // application actually has. Clamped so a very tall or very short display cannot produce an
    // absurd strip.
    const int item = layerui::kItemH + 52;  // 118 preview + frame number + dock chrome
    int screenH = 1080;
    if (const QScreen* s = QGuiApplication::primaryScreen()) screenH = s->availableGeometry().height();
    return std::clamp(qRound(screenH * 0.24), item + 20, item + 110);
}

void MainWindow::updateAnimThumbs(int frame)
{
    if (!m_animList || !m_animDock || m_animDock->isHidden()) return;
    if (m_soloId.isEmpty() || frame < 0) return;
    const Source* src = m_project.find(m_soloId);
    if (!src || src->media.kind != MediaRef::Kind::Canvas) return;
    const int64_t count = src->frameCount;
    if (frame >= count) return;
    // An edit rewrites this frame's key, and every frame that inherits from it up to the next key.
    const auto next = src->annotations.upper_bound(frame);
    const int64_t last = (next == src->annotations.end()) ? count - 1 : std::min<int64_t>(count - 1, next->first - 1);
    const bool bottom = m_animList->viewMode() == QListWidget::IconMode;
    const QSize thumb = bottom ? QSize(layerui::kFrameThumbW, layerui::kFrameThumbH)
                               : QSize(layerui::kListThumbW, layerui::kListThumbH);
    for (int64_t f = frame; f <= last; ++f) {
        QListWidgetItem* item = m_animList->item(int(f));
        if (!item) continue;
        if (item->data(Qt::UserRole).typeId() == QMetaType::QString) continue;
        item->setData(RoleFrameImage, QVariant::fromValue(renderFrameThumb(*src, int(f), thumb, false)));
    }
    m_animList->viewport()->update();
}

void MainWindow::onFramesReordered(int from, int to)
{
    if (m_soloId.isEmpty()) return;
    Source* src = m_project.find(m_soloId);
    if (!src || src->media.kind != MediaRef::Kind::Canvas) return;
    const int n = int(src->frameCount);
    if (from < 0 || from >= n) return;
    const int insertAt = std::clamp(from < to ? to - 1 : to, 0, n - 1);
    if (insertAt == from) return;

    QVector<int> order;
    order.reserve(n);
    for (int i = 0; i < n; ++i) order.append(i);
    const int moved = order.takeAt(from);
    order.insert(insertAt, moved);

    // One atomic edit: the undo entry keeps the whole key map before/after.
    if (!editNoteClips(src->id,
                       [&order](Source& s, int) { return s.reorderFrames(order); },
                       L("Reorder Frames", "프레임 순서 변경")))
        return;
    refreshAnimPanel();
    goToFrame(insertAt);  // follow the frame the user just moved
}

QImage MainWindow::renderFrameThumb(const Source& src, int frame, const QSize& box, bool addTile)
{
    // The preview has the canvas's own shape (a 4:3 or portrait canvas is not shown as 16:9);
    // `box` only bounds it. The "+" tile takes the same shape so the strip reads as one row.
    const QSize size = layerui::fitFrameThumb(box, QSize(src.media.width, src.media.height));
    QImage img(size, QImage::Format_ARGB32);
    if (addTile) {
        img.fill(QColor(60, 60, 60));
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QColor(185, 185, 185));
        p.setFont(QFont(QStringLiteral("Segoe UI"), box.height() >= 80 ? 20 : 10));
        p.drawText(img.rect(), Qt::AlignCenter, QStringLiteral("+"));
        return img;
    }

    const Session& sess = layerSession();
    img.fill(src.media.canvasColor);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const QSizeF media(src.media.width, src.media.height);
    if (!media.isEmpty()) {
        // Fit the whole canvas inside the thumbnail (letterbox, never crop) so the preview
        // represents the complete frame composition.
        const double k = std::min(double(size.width()) / media.width(), double(size.height()) / media.height());
        const double w = media.width() * k, h = media.height() * k;
        p.translate((size.width() - w) / 2.0, (size.height() - h) / 2.0);
        p.scale(k, k);
        // Same evaluation rule as the main canvas: Hold inherits the previous key, Explicit Only
        // shows nothing without its own key. The thumbnail must never invent a third interpretation.
        const QVector<Source::Entry> shown = src.renderable(frame, m_drawingMode);
        // Layers paint bottom-to-top; the stack is stored top-first, so walk it in reverse.
        const QVector<Layer>& stack = sess.layers;
        for (int i = stack.size() - 1; i >= 0; --i) {
            const Layer& l = stack.at(i);
            if (!l.visible || l.opacity <= 0.0) continue;
            for (const Source::Entry& e : shown) {
                const QString lid = e.annotation->layerId;
                if (lid.isEmpty()) {
                    // Annotations saved before layers existed belong to the bottom layer.
                    if (l.id != stack.constLast().id) continue;
                } else if (lid != l.id) {
                    continue;
                }
                Annotation a = src.evaluated(*e.annotation, frame);
                a.opacity *= l.opacity;
                AnnotationPainter::paint(p, a, media, 1.0, false);
            }
        }
    }
    return img;
}

// ============================================================================ Layers

void MainWindow::buildLayerPanel()
{
    m_layerDock = new QDockWidget(L("Layers", "레이어"), this);
    m_layerDock->setObjectName("LayerPanel");
    m_layerDock->toggleViewAction()->setObjectName("ToggleLayerPanel");
    m_layerDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    m_layerDock->setMinimumWidth(220);

    auto* container = new QWidget;
    auto* cl = new QVBoxLayout(container);
    cl->setContentsMargins(Ui::space2, Ui::space2, Ui::space2, Ui::space2);
    cl->setSpacing(Ui::space2);

    m_layerList = new LayerListWidget;
    m_layerList->setObjectName("LayerList");
    m_layerList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_layerList->setDragDropMode(QAbstractItemView::InternalMove);
    m_layerList->setDefaultDropAction(Qt::MoveAction);
    m_layerList->setDropIndicatorShown(true);
    m_layerList->setUniformItemSizes(true);
    m_layerList->setItemDelegate(new LayerRowDelegate(m_layerList));
    m_layerList->setStyleSheet(QStringLiteral("QListView::item { min-height: 0px; }"));

    auto* btnRow = new QHBoxLayout;
    btnRow->setSpacing(Ui::space1);
    auto addBtn = [this](const QString& icon, const QString& tip, auto slot) {
        auto* b = new QToolButton;
        b->setIcon(Icons::icon(icon));
        b->setIconSize(QSize(Ui::iconMd, Ui::iconMd));
        b->setFixedSize(26, 26);
        b->setToolTip(tip);
        b->setAccessibleName(tip);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::StrongFocus);
        connect(b, &QToolButton::clicked, this, slot);
        return b;
    };
    btnRow->addWidget(addBtn("plus", L("New Layer", "새 레이어"), [this]() {
        Session& s = layerSession();
        const QVector<Layer> before = s.layers;
        const QString activeBefore = s.activeLayerId;
        Layer l;
        l.id = QStringLiteral("layer_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
        l.name = L("Layer %1", "레이어 %1").arg(s.layers.size() + 1);
        l.visible = true;
        l.locked = false;
        l.opacity = 1.0;
        // New layers land on top of the stack and become active (Photoshop behaviour).
        s.layers.prepend(l);
        s.activeLayerId = l.id;
        m_layerFocusId = l.id;
        commitLayerEdit(before, s.layers, activeBefore, s.activeLayerId);
    }));
    btnRow->addWidget(addBtn("duplicate", L("Duplicate Layer", "레이어 복제"), [this]() {
        Session& s = layerSession();
        const int row = m_layerList ? m_layerList->currentRow() : -1;
        if (row < 0 || row >= s.layers.size()) return;
        const QVector<Layer> before = s.layers;
        const QString activeBefore = s.activeLayerId;
        Layer copy = s.layers.at(row);
        copy.id = QStringLiteral("layer_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
        copy.name = L("%1 copy", "%1 복제본").arg(s.layers.at(row).name);
        s.layers.insert(row, copy);
        s.activeLayerId = copy.id;
        m_layerFocusId = copy.id;
        commitLayerEdit(before, s.layers, activeBefore, s.activeLayerId);
    }));
    btnRow->addWidget(addBtn("trash", L("Delete Layer", "레이어 삭제"), [this]() {
        Session& s = layerSession();
        const int row = m_layerList ? m_layerList->currentRow() : -1;
        if (row < 0 || row >= s.layers.size()) return;
        if (s.layers.size() <= 1) {
            showToast(L("A session must keep at least one layer", "세션에는 레이어가 하나 이상 있어야 합니다"));
            return;
        }
        const QString removedId = s.layers.at(row).id;
        const QVector<Layer> before = s.layers;
        const QString activeBefore = s.activeLayerId;
        s.layers.remove(row);
        // Its drawings are not destroyed: they fall through to a visible layer that takes its
        // slot, preferring a visible one so the surviving drawings cannot silently disappear.
        QString fallback = layers::firstVisibleId(s, removedId);
        if (fallback.isEmpty()) fallback = s.layers.value(qMin(row, s.layers.size() - 1)).id;
        // The live project, session snapshot and compare canvases must agree on ownership.
        remapLayerId(removedId, fallback);
        if (s.activeLayerId == removedId) s.activeLayerId = fallback;
        if (m_layerFocusId == removedId) m_layerFocusId = fallback;
        // Deletion rewrites stored ownership irreversibly; older annotation snapshots cannot be
        // replayed safely against the new stack.
        m_undo.clear();
        m_redo.clear();
        invalidateLayerThumbs();
        setDirty(true);
        refreshLayerPanel();
        refreshAnnotations();
    }));
    btnRow->addSpacing(Ui::space2);
    btnRow->addWidget(addBtn("up", L("Move Layer Up", "레이어 위로"), [this]() {
        Session& s = layerSession();
        const int row = m_layerList ? m_layerList->currentRow() : -1;
        if (row <= 0 || row >= s.layers.size()) return;
        const QVector<Layer> before = s.layers;
        const QString activeBefore = s.activeLayerId;
        s.layers.move(row, row - 1);
        commitLayerEdit(before, s.layers, activeBefore, s.activeLayerId);
    }));
    btnRow->addWidget(addBtn("down", L("Move Layer Down", "레이어 아래로"), [this]() {
        Session& s = layerSession();
        const int row = m_layerList ? m_layerList->currentRow() : -1;
        if (row < 0 || row >= s.layers.size() - 1) return;
        const QVector<Layer> before = s.layers;
        const QString activeBefore = s.activeLayerId;
        s.layers.move(row, row + 1);
        commitLayerEdit(before, s.layers, activeBefore, s.activeLayerId);
    }));
    btnRow->addStretch();

    // Opacity of the selected layer (Photoshop puts this in the panel header; a compact slider
    // keeps the rows themselves clean).
    auto* opRow = new QHBoxLayout;
    opRow->setSpacing(Ui::space2);
    auto* opLabel = new QLabel(L("Opacity", "불투명도"));
    opLabel->setObjectName("FormKey");
    opLabel->setFixedWidth(54);
    opRow->addWidget(opLabel);
    m_layerOpacity = new QSlider(Qt::Horizontal);
    m_layerOpacity->setObjectName("LayerOpacity");
    m_layerOpacity->setRange(0, 100);
    m_layerOpacity->setValue(100);
    m_layerOpacity->setMinimumWidth(84);
    m_layerOpacityLabel = new QLabel(QStringLiteral("100%"));
    m_layerOpacityLabel->setMinimumWidth(38);
    m_layerOpacityLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    opRow->addWidget(m_layerOpacity, 1);
    opRow->addWidget(m_layerOpacityLabel);
    opRow->addStretch();

    // Toolbar first: the essential layer controls stay at the very top, above every row, so they
    // remain reachable no matter how long the layer list gets.
    cl->addLayout(btnRow);
    cl->addLayout(opRow);
    cl->addWidget(m_layerList, 1);

    connect(m_layerOpacity, &QSlider::valueChanged, this, [this](int v) {
        Session& s = layerSession();
        const int row = m_layerList ? m_layerList->currentRow() : -1;
        if (row < 0 || row >= s.layers.size()) return;
        s.layers[row].opacity = v / 100.0;
        if (m_layerOpacityLabel) m_layerOpacityLabel->setText(QStringLiteral("%1%").arg(v));
        invalidateLayerThumbs();
        setDirty(true);
        refreshLayerPanel();
        refreshAnnotations();
    });

    m_layerDock->setWidget(container);
    addDockWidget(Qt::RightDockWidgetArea, m_layerDock);
    m_layerDock->hide();

    // Populate on first show (the panel starts hidden; refreshLayerPanel is a no-op while hidden).
    connect(m_layerDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) QTimer::singleShot(0, this, [this] { refreshLayerPanel(); });
    });

    // Selecting a row makes it the active layer (where new drawings go).
    connect(m_layerList, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty()) setActiveLayer(id);
    });
    // Double-click on the name area renames (the eye / lock zones are handled in eventFilter).
    connect(m_layerList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        Session& s = layerSession();
        const int row = m_layerList->row(item);
        if (row < 0 || row >= s.layers.size()) return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, L("Layer Name", "레이어 이름"), QString(),
                                                  QLineEdit::Normal, s.layers[row].name, &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        const QVector<Layer> before = s.layers;
        const QString activeBefore = s.activeLayerId;
        s.layers[row].name = name.trimmed();
        commitLayerEdit(before, s.layers, activeBefore, s.activeLayerId);
    });
    // Drag-and-drop reordering: QListWidget moves the items, we mirror the new order into the stack.
    static_cast<LayerListWidget*>(m_layerList)->onReordered = [this] { syncLayerOrderFromList(); };

    // Eye / lock zones are painted by LayerRowDelegate; hit-test them here.
    auto* filter = new LayerViewportFilter(
        [this](const QPoint& pos, bool dbl) -> bool {
            if (!m_layerList) return false;
            const QListWidgetItem* item = m_layerList->itemAt(pos);
            if (!item) return false;
            const LayerRowLayout l = layerRowLayout(m_layerList->visualItemRect(item));
            const QString id = item->data(Qt::UserRole).toString();
            if (dbl) return !l.text.contains(pos);  // rename only when the name itself is clicked
            if (l.eye.contains(pos)) { toggleLayerVisible(id); return true; }
            if (l.lock.contains(pos)) { toggleLayerLocked(id); return true; }
            return false;
        },
        m_layerList);
    m_layerList->viewport()->installEventFilter(filter);
}

void MainWindow::toggleLayerVisible(const QString& id)
{
    Session& s = layerSession();
    const int idx = s.layerIndex(id);
    if (idx < 0) return;
    const QVector<Layer> before = s.layers;
    const QString activeBefore = s.activeLayerId;
    // Mutate through the container so QList's copy-on-write detaches `before` from the new state.
    s.layers[idx].visible = !s.layers[idx].visible;
    // Hiding the layer the user is drawing on would make every new stroke invisible. Move the
    // active target to a visible layer instead; this never changes another layer's visibility.
    if (!s.layers[idx].visible && s.activeLayerId == id) {
        const QString next = layers::firstVisibleId(s, id);
        s.activeLayerId = next.isEmpty() ? id : next;
        m_layerFocusId = s.activeLayerId;
    }
    commitLayerEdit(before, s.layers, activeBefore, s.activeLayerId);
}

void MainWindow::toggleLayerLocked(const QString& id)
{
    Session& s = layerSession();
    const int idx = s.layerIndex(id);
    if (idx < 0) return;
    const QVector<Layer> before = s.layers;
    const QString activeBefore = s.activeLayerId;
    s.layers[idx].locked = !s.layers[idx].locked;
    commitLayerEdit(before, s.layers, activeBefore, s.activeLayerId);
}

void MainWindow::syncLayerOrderFromList()
{
    if (!m_layerList || !m_project.hasSessions()) return;
    Session& s = layerSession();
    QStringList ids;
    for (int i = 0; i < m_layerList->count(); ++i) {
        const QString id = m_layerList->item(i)->data(Qt::UserRole).toString();
        if (!id.isEmpty()) ids << id;
    }
    if (ids.size() != s.layers.size()) return;
    QVector<Layer> reordered;
    reordered.reserve(ids.size());
    for (const QString& id : ids)
        if (const Layer* l = s.layer(id)) reordered.append(*l);
    if (reordered.size() != s.layers.size()) return;
    const QVector<Layer> before = s.layers;
    const QString activeBefore = s.activeLayerId;
    s.layers = reordered;
    commitLayerEdit(before, s.layers, activeBefore, s.activeLayerId, false);
}

void MainWindow::refreshLayerPanel()
{
    if (!m_layerList || !m_layerDock || m_layerDock->isHidden()) return;
    const QSignalBlocker block(m_layerList);
    const QString keepFocus = m_layerFocusId;
    m_layerList->clear();

    // Which source/frame do the layer thumbnails represent?
    const Loc loc = locate(m_current);
    const Source* thumbSrc = nullptr;
    int thumbFrame = 0;
    if (m_compareMode != CompareMode::Off) {
        thumbSrc = &m_compareSource;
        thumbFrame = loc ? int(loc.rawLocal) : 0;
    } else if (loc) {
        thumbSrc = loc.source;
        thumbFrame = int(loc.rawLocal);
    }
    const bool cacheValid = (m_layerThumbFrame == m_current &&
                             m_layerThumbSource == (thumbSrc ? thumbSrc->id : QString()));
    if (!cacheValid) {
        m_layerThumbCache.clear();
        m_layerThumbFrame = m_current;
        m_layerThumbSource = thumbSrc ? thumbSrc->id : QString();
    }

    auto thumbFor = [&](const QString& id) -> QImage {
        if (!thumbSrc) return QImage();
        if (m_layerThumbCache.contains(id)) return m_layerThumbCache.value(id);
        // The canvas's shape, fitted in the row's thumbnail box (not the box's own shape).
        const QSize size = layerui::fitFrameThumb(QSize(layerui::kThumbW, layerui::kThumbH),
                                                  QSize(thumbSrc->media.width, thumbSrc->media.height));
        QImage img(size, QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        const QSizeF media(thumbSrc->media.width, thumbSrc->media.height);
        if (!media.isEmpty()) {
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            const double k = std::min(double(size.width()) / media.width(), double(size.height()) / media.height());
            p.translate((size.width() - media.width() * k) / 2.0, (size.height() - media.height() * k) / 2.0);
            p.scale(k, k);
            // Only this layer's content, so the thumbnail shows one layer rather than the composite.
            for (const Source::Entry& e : thumbSrc->renderable(thumbFrame, false)) {
                if (e.annotation->layerId != id) continue;
                Annotation a = thumbSrc->evaluated(*e.annotation, thumbFrame);
                a.opacity *= layers::opacity(layerSession(), id);
                AnnotationPainter::paint(p, a, media, 1.0, false);
            }
        }
        m_layerThumbCache.insert(id, img);
        return img;
    };

    if (!m_project.hasSessions()) {
        // Legacy project with no session yet: show the implicit default layer.
        auto* item = new QListWidgetItem(L("Layer 1", "레이어 1"));
        item->setData(Qt::UserRole, layers::defaultId());
        item->setData(Qt::UserRole + 1, QVariant::fromValue(QImage()));
        item->setData(Qt::UserRole + 2, true);
        item->setData(Qt::UserRole + 3, false);
        item->setData(Qt::UserRole + 4, true);
        item->setSizeHint(QSize(0, layerui::kRowH));
        m_layerList->addItem(item);
        return;
    }

    Session& s = layerSession();
    const QString activeId = s.effectiveActiveId();
    for (int i = 0; i < s.layers.size(); ++i) {
        const Layer& l = s.layers.at(i);
        auto* item = new QListWidgetItem(l.name);
        item->setData(Qt::UserRole, l.id);
        item->setData(Qt::UserRole + 1, QVariant::fromValue(thumbFor(l.id)));
        item->setData(Qt::UserRole + 2, l.visible);
        item->setData(Qt::UserRole + 3, l.locked);
        item->setData(Qt::UserRole + 4, l.id == activeId);
        item->setSizeHint(QSize(0, layerui::kRowH));
        item->setFlags(item->flags() | Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsDragEnabled);
        m_layerList->addItem(item);
    }
    int focusRow = -1;
    for (int i = 0; i < m_layerList->count(); ++i)
        if (m_layerList->item(i)->data(Qt::UserRole).toString() == keepFocus) { focusRow = i; break; }
    m_layerList->setCurrentRow(focusRow >= 0 ? focusRow : 0);
    // Reflect the selected layer's opacity in the slider without re-triggering valueChanged.
    if (m_layerOpacity) {
        const Layer* active = s.layer(activeId);
        const QSignalBlocker block(m_layerOpacity);
        m_layerOpacity->setValue(active ? qRound(active->opacity * 100.0) : 100);
        if (m_layerOpacityLabel) m_layerOpacityLabel->setText(QStringLiteral("%1%").arg(m_layerOpacity->value()));
    }
}

void MainWindow::invalidateLayerThumbs()
{
    m_layerThumbCache.clear();
    m_layerThumbFrame = -1;
    m_layerThumbSource.clear();
}

Session& MainWindow::layerSession()
{
    if (!m_project.hasSessions()) m_project.ensureSession();
    Session& s = m_project.sessions[m_project.currentSession];
    layers::ensure(s);
    return s;
}

QString MainWindow::activeLayerId() const
{
    if (!m_project.hasSessions()) return layers::defaultId();
    return m_project.sessions[m_project.currentSession].effectiveActiveId();
}

void MainWindow::setActiveLayer(const QString& id)
{
    Session& s = layerSession();
    if (!s.layer(id)) return;
    if (s.activeLayerId == id && m_layerFocusId == id) return;
    s.activeLayerId = id;
    m_layerFocusId = id;
    setDirty(true);
    // Highlight in place instead of rebuilding: this runs from the list's own itemClicked
    // handler, and clearing the list would delete the item that is still delivering the click.
    if (m_layerList) {
        for (int i = 0; i < m_layerList->count(); ++i) {
            QListWidgetItem* it = m_layerList->item(i);
            if (it) it->setData(Qt::UserRole + 4, it->data(Qt::UserRole).toString() == id);
        }
        m_layerList->viewport()->update();
    }
    if (m_layerOpacity && s.layer(id)) {
        const QSignalBlocker block(m_layerOpacity);
        m_layerOpacity->setValue(qRound(s.layer(id)->opacity * 100.0));
        if (m_layerOpacityLabel) m_layerOpacityLabel->setText(QStringLiteral("%1%").arg(m_layerOpacity->value()));
    }
}

QStringList MainWindow::layerStackIds() const
{
    QStringList ids;
    if (!m_project.hasSessions()) { ids << layers::defaultId(); return ids; }
    for (const Layer& l : m_project.sessions[m_project.currentSession].layers) ids << l.id;
    return ids;
}

bool MainWindow::activeLayerLocked() const
{
    if (!m_project.hasSessions()) return false;
    const Layer* l = m_project.sessions[m_project.currentSession].layer(activeLayerId());
    return l && l->locked;
}

void MainWindow::collectLayerAnnotations(const Source& src, int frame, const QString& layerId,
                                         QVector<Annotation>& out, bool respectLock, bool explicitOnly)
{
    const Session& s = layerSession();
    for (const Source::Entry& e : src.renderable(frame, explicitOnly)) {
        const QString lid = e.annotation->layerId;
        if (!layerId.isEmpty() && lid != layerId) continue;
        if (!layers::visible(s, lid)) continue;
        Annotation a = src.evaluated(*e.annotation, frame);
        a.opacity *= layers::opacity(s, lid);
        if (respectLock && layers::locked(s, lid)) a.locked = true;
        out.append(a);
    }
}

// ============================================================================ window menu / layout

void MainWindow::buildWindowMenu()
{
    QMenu* win = menuBar()->addMenu(L("Window", "창"));
    win->setObjectName("WindowMenu");
    struct Entry {
        QWidget* widget;
        QAction* action;
    };
    auto entries = std::make_shared<QVector<Entry>>();
    auto panel = [&](const QString& text, QWidget* widget, const QKeySequence& key, const QString& icon, const char* name) -> QAction* {
        if (!widget) return nullptr;  // not in this edition (Lite has no timeline editor / motion graph)
        QAction* a = addCommand(win, text, key, [this, widget] {
            const bool hidden = widget->isHidden() || (widget->parentWidget() == m_leftSplit && m_leftSplit->isHidden());
            setPanelVisible(widget, hidden);
        });
        a->setCheckable(true);
        a->setObjectName(QStringLiteral("Window/") + QLatin1String(name));
        if (!icon.isEmpty()) a->setIcon(Icons::icon(icon));
        entries->append({ widget, a });
        return a;
    };
    panel(L("Project View", "프로젝트 뷰"), m_projectPanel, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_1), "sidebar", "Project");
    panel(L("Properties", "속성"), m_timelinePanel, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_2), "film", "Sources");
    m_timelineWindowAction = panel(L("Timeline", "타임라인"), m_editorDock, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_3), "layout", "Timeline");
    panel(L("Frame Notes", "프레임 메모"), m_notesDock, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_4), "notes", "Notes");
    panel(L("Adjustments (fx)", "보정 (fx)"), m_fxDock, QKeySequence(), QString(), "Adjustments");
    panel(L("Motion Graph", "모션 그래프"), m_graphDock, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_5), "graph", "MotionGraph");
    m_trackingWindowAction = panel(L("Tracking Manager", "트래킹 매니저"), m_trackingManager, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_6), "target", "Tracking");
    m_viewport3dWindowAction = addCommand(win, L("3D Viewport", "3D 뷰포트"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_7), [this] {
        if (!m_viewport3dPluginEnabled) return;
        setViewport3dActive(!isViewport3dActive());
    });
    if (m_viewport3dWindowAction) {
        m_viewport3dWindowAction->setCheckable(true);
        m_viewport3dWindowAction->setObjectName(QStringLiteral("Window/Viewport3D"));
        m_viewport3dWindowAction->setIcon(Icons::icon(QStringLiteral("box")));
    }
    panel(L("Console", "콘솔"), m_console, QKeySequence(), QString(), "Console");
    win->addSeparator();
    panel(L("Annotation Toolbar", "주석 도구 막대"), m_toolStrip, QKeySequence(), "toolbar", "Tools");
    panel(L("Clip Bar (Source Range)", "클립 바 (소스 범위)"), m_clipBar, QKeySequence(), QString(), "ClipBar");
    panel(L("Scrub Bar", "재생 바"), m_timeline, QKeySequence(), QString(), "ScrubBar");
    panel(L("Transport Bar", "재생 컨트롤 바"), m_bottomBar, QKeySequence(), QString(), "Transport");
    win->addSeparator();
    panel(L("Layers", "레이어"), m_layerDock, QKeySequence(), "layers", "Layers");
    // Easy 2D Animation: only visible in 2D animation mode (Canvas source solo)
    QAction* animAction = panel(L("Easy 2D Animation", "이지 2D 애니메이션"), m_animDock, QKeySequence(), "film", "AnimPanel");
    if (animAction) animAction->setObjectName("Window/AnimPanel");
    win->addSeparator();
    QAction* focus = addCommand(win, L("View Mode", "보기 모드"), QKeySequence(), [this] { setViewerOnly(!m_viewerOnly); });
    focus->setCheckable(true);
    focus->setIcon(Icons::icon("fit"));
    QAction* full = addCommand(win, L("Full Screen", "전체 화면"), QKeySequence(Qt::Key_F11), [this] {
        toggleFullscreenMode();
    });
    full->setCheckable(true);
    win->addSeparator();
    win->addAction(L("Show All Panels", "모든 패널 표시"), this, [this] {
        if (m_viewerOnly) setViewerOnly(false);
        for (QWidget* w : { m_projectPanel, m_timelinePanel, m_toolStrip, static_cast<QWidget*>(m_clipBar), static_cast<QWidget*>(m_timeline), m_bottomBar })
            setPanelVisible(w, true);
    });
    win->addAction(Icons::icon("layout"), L("Reset Layout (start layout)", "레이아웃 초기화 (시작 화면)"), this, &MainWindow::resetLayout);
    connect(win, &QMenu::aboutToShow, this, [this, entries, focus, full, win] {
        for (const Entry& e : *entries) {
            bool shown = !e.widget->isHidden();
            if (e.widget->parentWidget() == m_leftSplit) shown = shown && !m_leftSplit->isHidden();
            e.action->setChecked(shown);
        }
        // Easy 2D Animation: only show in 2D animation mode (Canvas source solo)
        if (QAction* anim = win->findChild<QAction*>("Window/AnimPanel")) {
            const Source* src = m_soloId.isEmpty() ? nullptr : m_project.find(m_soloId);
            anim->setVisible(src && src->media.kind == MediaRef::Kind::Canvas);
        }
        focus->setChecked(m_viewerOnly);
        full->setChecked(m_borderlessFullscreen || isFullScreen());
        if (m_viewport3dWindowAction) m_viewport3dWindowAction->setChecked(isViewport3dActive());
    });
}

void MainWindow::setPanelVisible(QWidget* panel, bool visible)
{
    if (!panel) return;
    if (visible && panel == m_editorDock && !m_timelinePluginEnabled) return;
    if (visible && panel == m_trackingManager && !m_trackingPluginEnabled) return;
    if (auto* dock = qobject_cast<QDockWidget*>(panel)) {
        if (visible && dock->isFloating() && !QApplication::screenAt(dock->geometry().center())) dock->setFloating(false);  // lost off-screen
        dock->setVisible(visible);
        if (visible) dock->raise();
        return;
    }
    panel->setVisible(visible);
    if (panel == m_projectPanel || panel == m_timelinePanel) {
        const bool any = !m_projectPanel->isHidden() || !m_timelinePanel->isHidden();
        m_leftSplit->setVisible(any);
        if (any && m_mainSplit->sizes().value(0) < 120) m_mainSplit->setSizes({ 260, std::max(400, width() - 260) });
    }
}

void MainWindow::saveLayout()
{
    QSettings s;
    s.setValue("layout/state", saveState(kLayoutVersion));
    s.setValue("layout/mainSplit", m_mainSplit->saveState());
    s.setValue("layout/leftSplit", m_leftSplit->saveState());
    s.setValue("layout/projectPanel", !m_projectPanel->isHidden() && !m_leftSplit->isHidden());
    s.setValue("layout/sourcesPanel", !m_timelinePanel->isHidden() && !m_leftSplit->isHidden());
    s.setValue("layout/toolStrip", !m_toolStrip->isHidden());
    s.setValue("layout/clipBar", !m_clipBar->isHidden());
    s.setValue("layout/scrubBar", !m_timeline->isHidden());
    s.setValue("layout/transport", !m_bottomBar->isHidden());
    // isVisible() would also reflect the main window being hidden during shutdown.
    if (m_editorDock) s.setValue("layout/timelineVisible", !m_editorDock->isHidden());
}

void MainWindow::restoreLayout()
{
    QSettings s;
    const QByteArray state = s.value("layout/state").toByteArray();
    const bool restored = !state.isEmpty() && restoreState(state, kLayoutVersion);
    // New installs start closed; older saved layouts retain their last dock visibility.
    if (m_editorDock) m_editorDock->setVisible(m_timelinePluginEnabled && s.value("layout/timelineVisible", restored && !m_editorDock->isHidden()).toBool());
    if (const QByteArray v = s.value("layout/mainSplit").toByteArray(); !v.isEmpty()) m_mainSplit->restoreState(v);
    if (const QByteArray v = s.value("layout/leftSplit").toByteArray(); !v.isEmpty()) m_leftSplit->restoreState(v);
    m_projectPanel->setVisible(s.value("layout/projectPanel", true).toBool());
    m_timelinePanel->setVisible(s.value("layout/sourcesPanel", true).toBool());
    m_leftSplit->setVisible(!m_projectPanel->isHidden() || !m_timelinePanel->isHidden());
    // A new install shows Project View and the Default Timeline panel; other tools start hidden.
    m_toolStrip->setVisible(s.value("layout/toolStrip", false).toBool());
    m_clipBar->setVisible(s.value("layout/clipBar", false).toBool());
    m_timeline->setVisible(s.value("layout/scrubBar", true).toBool());
    m_bottomBar->setVisible(s.value("layout/transport", true).toBool());
    // A dock restored floating on a monitor that is gone comes back docked.
    for (QDockWidget* dock : findChildren<QDockWidget*>())
        if (dock->isFloating() && !QApplication::screenAt(dock->geometry().center())) dock->setFloating(false);
    // The frame strip belongs to 2D animation mode only: a saved layout must not reopen it in
    // another mode. It is restored by setSolo() when a Canvas is actually soloed.
    if (m_animDock && !isCanvasSolo()) m_animDock->hide();
}

void MainWindow::resetLayout()
{
    if (m_viewerOnly) setViewerOnly(false);
    if (m_borderlessFullscreen) toggleFullscreenMode();
    else if (isFullScreen()) showNormal();
    restoreState(m_defaultState, kLayoutVersion);
    for (QDockWidget* dock : { m_editorDock, m_notesDock, m_graphDock, m_trackingManager, static_cast<QDockWidget*>(m_console) }) {
        if (!dock) continue;
        dock->setFloating(false);
        dock->hide();
    }
    // Back to the start layout chosen in setup: Project View + Default Timeline, plus the tools
    // that were switched on there.
    QSettings s;
    m_projectPanel->show();
    m_timelinePanel->show();
    m_toolStrip->setVisible(s.value("startLayout/toolStrip", false).toBool());
    m_clipBar->setVisible(s.value("startLayout/clipBar", false).toBool());
    m_timeline->setVisible(s.value("startLayout/scrubBar", true).toBool());
    m_bottomBar->setVisible(s.value("startLayout/transport", true).toBool());
    if (m_editorDock) m_editorDock->setVisible(m_timelinePluginEnabled && s.value("startLayout/timeline", false).toBool());
    m_leftSplit->show();
    m_leftSplit->setSizes({ 1, 1 });
    m_mainSplit->setSizes({ 260, std::max(400, width() - 260) });
    m_view->fitToView();
    showToast(L("Layout reset", "레이아웃을 초기화했습니다"));
}

void MainWindow::setViewerOnly(bool on, bool announce)
{
    if (on == m_viewerOnly) return;
    if (on) commitNoteEditor();  // the notes dock is about to hide: keep what was typed
    QWidget* const widgets[] = { m_projectPanel, m_timelinePanel, m_toolStrip, m_leftSplit, menuBar(), m_clipBar };
    if (on) {
        m_beforeViewerOnly = saveState(kLayoutVersion);
        m_panelsBeforeViewerOnly.clear();
        for (QWidget* w : widgets) m_panelsBeforeViewerOnly[w->objectName() + QString::number(quintptr(w))] = !w->isHidden();
        for (QWidget* w : widgets) w->hide();
        for (QDockWidget* dock : findChildren<QDockWidget*>()) dock->hide();
        m_viewerOnly = true;
        if (announce) showToast(L("View mode · use the eye button to restore panels", "보기 모드 · 눈 버튼을 눌러 패널 복원"));
    } else {
        for (QWidget* w : widgets) w->setVisible(m_panelsBeforeViewerOnly.value(w->objectName() + QString::number(quintptr(w)), true));
        restoreState(m_beforeViewerOnly, kLayoutVersion);
        m_viewerOnly = false;
    }
    if (m_viewModeBtn) m_viewModeBtn->setChecked(m_viewerOnly);
    m_view->fitToView();
}

void MainWindow::toggleFullscreenMode()
{
    if (!m_view) return;
    if (m_viewChangingState) return;
    m_viewChangingState = true;

    const bool entering = !m_borderlessFullscreen && !isFullScreen();
    if (entering) {
        m_fullscreenWasViewerOnly = m_viewerOnly;
        m_fullscreenWasMaximized = isMaximized();
    }

#if defined(Q_OS_WIN)
    // Item #30: the full-screen blink. Measured on the real window (live_sync_gui_harness fstrace):
    //  1. Windows resizes the native window at once, but Qt delivers the resize later from the
    //     event loop. Meanwhile the panel change was painted at the OLD size (viewer 1600x661,
    //     then 1600x692) into a window that already covered the screen: for ~65 ms entering and
    //     ~290 ms leaving the screen showed a wrong-sized frame -- the blink.
    //  2. Leaving restored Qt's logical client rect as the native frame rect, so the window came
    //     back too small and Qt resized it a second time (and at 125/150 % scale the full-screen
    //     rect, taken from QScreen in logical pixels, did not even cover the monitor).
    //  3. A borderless OpenGL window that exactly covers a monitor is promoted by Windows / the
    //     GPU driver to a full-screen presentation mode; switching into and out of it blanks the
    //     display and hides popups (Qt: "Fullscreen OpenGL-based windows", setHasBorderInFullScreen).
    // Fix: freeze painting for the whole change, apply style + native geometry in physical pixels,
    // hand the resize to Qt synchronously and paint exactly once at the final size. The window
    // keeps a 1 px WS_BORDER so it stays a normal composed window.
    if (HWND hwnd = reinterpret_cast<HWND>(winId())) {
        setUpdatesEnabled(false);
        if (entering) {
            if (!m_viewerOnly) setViewerOnly(true, false);
        } else if (!m_fullscreenWasViewerOnly) {
            setViewerOnly(false);
        }
        if (entering) {
            RECT frame{};
            GetWindowRect(hwnd, &frame);
            m_savedFrame = QRect(QPoint(frame.left, frame.top), QPoint(frame.right - 1, frame.bottom - 1));
            m_savedStyle = GetWindowLongPtr(hwnd, GWL_STYLE);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            const RECT& m = mi.rcMonitor;  // physical pixels, whatever the display scale
            const LONG_PTR keep = m_savedStyle & (WS_CLIPCHILDREN | WS_CLIPSIBLINGS);
            SetWindowLongPtr(hwnd, GWL_STYLE, WS_POPUP | WS_BORDER | WS_VISIBLE | keep);
            SetWindowPos(hwnd, m_alwaysOnTop ? HWND_TOPMOST : HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top,
                         SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOCOPYBITS);
        } else {
            SetWindowLongPtr(hwnd, GWL_STYLE, m_savedStyle);
            SetWindowPos(hwnd, m_alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,
                         m_savedFrame.x(), m_savedFrame.y(), m_savedFrame.width(), m_savedFrame.height(),
                         SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOCOPYBITS);
        }
        m_borderlessFullscreen = entering;
        // Deliver the native resize now instead of from the event loop, then draw one frame at the
        // final geometry before anything else can be presented.
        QWindowSystemInterface::flushWindowSystemEvents(QEventLoop::ExcludeUserInputEvents);
        QCoreApplication::sendPostedEvents();  // settle the hidden / restored panels (layout, splitter) first
        setUpdatesEnabled(true);
        repaint();
        if (!entering && m_fullscreenWasMaximized && !isMaximized()) showMaximized();
    }
#else
    if (entering) {
        if (!m_viewerOnly) setViewerOnly(true, false);
        showFullScreen();
    } else {
        if (!m_fullscreenWasViewerOnly) setViewerOnly(false);
        showNormal();
        if (m_fullscreenWasMaximized) showMaximized();
    }
#endif

    if (m_fullscreenBtn) m_fullscreenBtn->setChecked(entering);

    settleViewerAfterStateChange();
    m_viewChangingState = false;
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result)
{
#if defined(Q_OS_WIN)
    // The full-screen window keeps a 1 px WS_BORDER (see toggleFullscreenMode). Windows would draw
    // it as a grey frame line; draw it in the viewer background so the edge stays invisible.
    const MSG* msg = static_cast<const MSG*>(message);
    if (m_borderlessFullscreen && (msg->message == WM_NCPAINT || msg->message == WM_NCACTIVATE)) {
        if (HDC dc = GetWindowDC(msg->hwnd)) {
            RECT r{};
            GetWindowRect(msg->hwnd, &r);
            OffsetRect(&r, -r.left, -r.top);
            HBRUSH brush = CreateSolidBrush(RGB(Pal::viewer.red(), Pal::viewer.green(), Pal::viewer.blue()));
            FrameRect(dc, &r, brush);
            DeleteObject(brush);
            ReleaseDC(msg->hwnd, dc);
        }
        if (result) *result = msg->message == WM_NCACTIVATE ? TRUE : 0;  // NCACTIVATE: allow the (de)activation
        return true;
    }
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}

// Debounced repaint after a fullscreen transition: resizeEvents keep pushing this back until the
// window settles at its final geometry, then the viewer is refit and repainted once.
void MainWindow::settleViewerAfterStateChange()
{
    if (!m_view) return;
    m_viewSettleTimer.start();
}

void MainWindow::finishViewerStateChange()
{
    if (!m_view) return;
    m_view->fitToView();
    m_view->update();
    m_viewChangingState = false;
}

void MainWindow::setAlwaysOnTop(bool on)
{
    if (on == m_alwaysOnTop) return;
    m_alwaysOnTop = on;
    QSettings().setValue("window/alwaysOnTop", on);
    if (m_topmostBtn) m_topmostBtn->setChecked(on);
#if defined(Q_OS_WIN)
    // Toggle topmost via Win32 so the native window is not destroyed/recreated (which causes the
    // blink). SWP_NOMOVE|SWP_NOSIZE keep geometry; SWP_NOACTIVATE avoids a focus flicker.
    if (WId wid = winId()) {
        ::SetWindowPos((HWND)wid, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        return;
    }
#endif
    setWindowFlag(Qt::WindowStaysOnTopHint, on);
    if (isFullScreen()) showFullScreen();
    else if (isMaximized()) showMaximized();
    else show();
}

// ============================================================================ adjustments (fx)

void MainWindow::buildFxPanel()
{
    m_fxDock = new QDockWidget(L("Adjustments (fx)", "보정 (fx)"), this);
    m_fxDock->setObjectName("AdjustmentsDock");
    m_fxDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    auto* host = new QWidget;
    auto* v = new QVBoxLayout(host);
    v->setContentsMargins(8, 6, 8, 6);
    // Stage 4: the clip's own fx, or its source's (every clip of that source, and the source viewed alone).
    m_fxTargetBox = new QComboBox;
    m_fxTargetBox->setObjectName("AdjustmentsTarget");
    m_fxTargetBox->addItem(L("Clip adjustments", "클립 보정"));
    m_fxTargetBox->addItem(L("Source adjustments (every clip of it)", "소스 보정 (그 소스의 모든 클립)"));
    m_fxTargetBox->setToolTip(L("Clip: only this clip. Source: the media itself, wherever it is used (applied before the clip's).",
                                "클립: 이 클립만. 소스: 미디어 자체 — 쓰이는 모든 곳에 (클립 보정보다 먼저 적용)."));
    m_fxTargetBox->setMinimumWidth(60);
    m_fxTargetBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    v->addWidget(m_fxTargetBox);
    connect(m_fxTargetBox, &QComboBox::currentIndexChanged, this, [this] { refreshFxPanel(); });
    m_fxLabel = new QLabel;
    m_fxLabel->setObjectName("AdjustmentsClip");
    m_fxLabel->setWordWrap(true);
    v->addWidget(m_fxLabel);
    m_fxEditor = new AdjustEditor({});
    m_fxEditor->setCompact(true);  // docks are often narrow (it shares the right column with Layers)
    v->addWidget(m_fxEditor);
    v->addStretch(1);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(host);
    m_fxDock->setWidget(scroll);
    addDockWidget(Qt::RightDockWidgetArea, m_fxDock);
    m_fxDock->hide();
    m_fxCommitTimer = new QTimer(this);
    m_fxCommitTimer->setSingleShot(true);
    m_fxCommitTimer->setInterval(700);
    connect(m_fxCommitTimer, &QTimer::timeout, this, &MainWindow::flushFxEdit);
    connect(m_fxEditor, &AdjustEditor::changed, this, [this] {
        if (!m_fxSourceId.isEmpty()) {
            Source* s = m_project.find(m_fxSourceId);
            if (!s) return;
            if (!m_fxSourceBefore) m_fxSourceBefore = s->adjust;
            applySourceFx(m_fxSourceId, m_fxEditor->stack());
            m_fxCommitTimer->start();
            return;
        }
        if (!m_project.timeline.clip(m_fxClipUid)) return;
        // The state the undo step goes back to. Taken before the clip pointer below: the copy shares
        // its data with the timeline until one of them detaches, so a pointer taken earlier would
        // write into the snapshot too.
        if (!m_fxBefore) {
            m_fxBefore = m_project.timeline;
            m_fxBefore->clips.detach();
        }
        TimelineClip* clip = m_project.timeline.clip(m_fxClipUid);
        clip->adjust = m_fxEditor->stack();
        m_layersKey.clear();
        setDirty(true);
        goToFrame(m_current);
        m_fxCommitTimer->start();
    });
    connect(m_fxDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (!visible) {
            flushFxEdit();
            return;
        }
        refreshFxPanel();
        // Wide and tall enough for a few rows the first time it opens (it then keeps its size).
        if (!m_fxDock->property("sized").toBool()) {
            m_fxDock->setProperty("sized", true);
            QTimer::singleShot(0, this, [this] {
                if (!m_fxDock->isVisible()) return;
                if (m_fxDock->isFloating()) {
                    m_fxDock->resize(std::max(m_fxDock->width(), 420), std::max(m_fxDock->height(), 480));
                } else {
                    if (m_fxDock->width() < 420) resizeDocks({ m_fxDock }, { 420 }, Qt::Horizontal);
                    if (m_fxDock->height() < 480) resizeDocks({ m_fxDock }, { 480 }, Qt::Vertical);
                }
            });
        }
    });
}

QString MainWindow::fxTargetClip() const
{
    // One selected video clip wins; otherwise the clip of the picture being edited.
    if (m_editor) {
        QString pick;
        int videos = 0;
        for (const QString& uid : m_editor->selectedClips())
            if (const TimelineClip* c = m_project.timeline.clip(uid); c && c->isVideo()) {
                pick = uid;
                ++videos;
            }
        if (videos == 1) return pick;
    }
    if (!m_soloId.isEmpty()) return {};
    if (const Sequence::Segment* seg = m_seq.at(m_current); seg && !seg->isGap())
        if (const TimelineClip* c = m_project.timeline.clip(seg->clipId); c && c->isVideo()) return c->uid;
    return {};
}

void MainWindow::fillFxMenu(QMenu* menu, const QStringList& clipUids, const QString& sourceId, const QString& prefix)
{
    const bool forSource = !sourceId.isEmpty();
    const Source* src = forSource ? m_project.find(sourceId) : nullptr;
    const TimelineClip* first = clipUids.isEmpty() ? nullptr : m_project.timeline.clip(clipUids.first());
    if (forSource ? !src : !first) {
        menu->setEnabled(false);
        return;
    }
    const AdjustStack current = forSource ? src->adjust : first->adjust;
    // Every action is one undo step on the source's stack, or on each target clip's.
    auto apply = [this, clipUids, sourceId, forSource](const QString& what, const std::function<void(AdjustStack&)>& fn) {
        flushFxEdit();
        auto bound = [](AdjustStack& s) {
            if (s.items.size() > adjust::kMaxItems) s.items.resize(adjust::kMaxItems);
        };
        if (forSource) {
            const Source* s = m_project.find(sourceId);
            if (!s) return;
            const AdjustStack before = s->adjust;
            AdjustStack next = before;
            fn(next);
            bound(next);
            commitSourceFx(sourceId, before, next, what);
            return;
        }
        editTimeline([&](TimelineDoc& doc) {
            bool any = false;
            for (TimelineClip& c : doc.clips)
                if (clipUids.contains(c.uid) && c.isVideo() && !tl::trackLocked(doc, c.kind, c.track)) {
                    fn(c.adjust);
                    bound(c.adjust);
                    any = true;
                }
            return any;
        }, what);
    };
    QMenu* addFx = menu->addMenu(L("Add", "추가"));
    addFx->setObjectName(prefix + "Add");
    for (Adjustment::Kind k : adjust::kinds()) {
        if (k == Adjustment::Kind::DropShadow) addFx->addSection(L("Layer styles", "레이어 스타일"));
        QAction* a = addFx->addAction(AdjustEditor::kindName(k), this, [apply, k] {
            apply(L("Add Adjustment", "보정 추가"), [k](AdjustStack& s) {
                if (s.items.size() < adjust::kMaxItems) s.items << adjust::make(k);
            });
        });
        a->setEnabled(current.items.size() < adjust::kMaxItems);
    }
    QAction* bypass = menu->addAction(L("Bypass Adjustments (show original)", "보정 모두 끄기 (원본 보기)"), this,
                                      [apply, on = !current.bypass] {
        apply(on ? L("Bypass Adjustments", "보정 끄기") : L("Use Adjustments", "보정 켜기"),
              [on](AdjustStack& s) { if (!s.isEmpty()) s.bypass = on; });
    });
    bypass->setObjectName(prefix + "Bypass");
    bypass->setCheckable(true);
    bypass->setChecked(current.bypass);
    bypass->setEnabled(!current.isEmpty());
    QMenu* presetMenu = menu->addMenu(L("Apply Preset", "프리셋 적용"));
    presetMenu->setObjectName(prefix + "Presets");
    const QStringList presetNames = adjust::presets::names();
    for (const QString& name : presetNames)
        presetMenu->addAction(name, this, [apply, name] {
            const auto stack = adjust::presets::load(name);
            if (!stack) return;
            apply(L("Apply Preset", "프리셋 적용"), [stack](AdjustStack& s) { s = *stack; });
        });
    presetMenu->setEnabled(!presetNames.isEmpty());
    menu->addSeparator();
    QAction* copyFx = menu->addAction(L("Copy Adjustments", "보정 복사"), this, [this, current] {
        m_fxClipboard = current;
        showToast(L("Adjustments copied", "보정을 복사했습니다"), 1400);
    });
    copyFx->setObjectName(prefix + "Copy");
    copyFx->setEnabled(!current.isEmpty());
    QAction* pasteFx = menu->addAction(L("Paste Adjustments", "보정 붙여넣기"), this, [this, apply] {
        if (!m_fxClipboard) return;
        const AdjustStack stack = *m_fxClipboard;
        apply(L("Paste Adjustments", "보정 붙여넣기"), [stack](AdjustStack& s) { s = stack; });
    });
    pasteFx->setObjectName(prefix + "Paste");
    pasteFx->setEnabled(m_fxClipboard.has_value());
    QAction* clearFx = menu->addAction(L("Remove Adjustments", "보정 지우기"), this, [apply] {
        apply(L("Remove Adjustments", "보정 지우기"), [](AdjustStack& s) { s = {}; });
    });
    clearFx->setObjectName(prefix + "Clear");
    clearFx->setEnabled(!current.isEmpty());
}

void MainWindow::buildFxTopMenu(QMenu* menu)
{
    // fx (menu bar, right of Video): the panel, then the clip's and the source's fx. Rebuilt each
    // time it opens; clear() leaves submenus alive (they are child objects), so they go too.
    menu->clear();
    qDeleteAll(menu->findChildren<QMenu*>(QString(), Qt::FindDirectChildrenOnly));
    QAction* panel = menu->addAction(L("Adjustments Panel", "보정 패널"), this, [this](bool on) { setPanelVisible(m_fxDock, on); });
    panel->setObjectName("FxPanel");
    panel->setCheckable(true);
    panel->setChecked(m_fxDock && m_fxDock->isVisible());
    menu->addSeparator();
    QStringList clips;
    if (m_editor)
        for (const QString& id : m_editor->selectedClips())
            if (const TimelineClip* c = m_project.timeline.clip(id); c && c->isVideo()) clips << id;
    if (clips.isEmpty() && !fxTargetClip().isEmpty()) clips << fxTargetClip();
    const TimelineClip* clip = clips.isEmpty() ? nullptr : m_project.timeline.clip(clips.first());
    const Source* clipSource = clip ? m_project.find(clip->sourceId) : nullptr;
    const QString clipName = !clip ? QString() : !clip->name.isEmpty() ? clip->name : clipSource ? clipSource->displayName() : QString();
    QMenu* clipMenu = menu->addMenu(!clip ? L("Clip Adjustments (no clip)", "클립 보정 (클립 없음)")
                                    : clips.size() > 1 ? L("Clip Adjustments: %1 clips", "클립 보정: 클립 %1개").arg(clips.size())
                                                       : L("Clip Adjustments: %1", "클립 보정: %1").arg(QFontMetrics(menu->font()).elidedText(clipName, Qt::ElideMiddle, 220)));
    clipMenu->setObjectName("FxMenuClip");
    fillFxMenu(clipMenu, clips, QString(), QStringLiteral("ClipFx"));
    const QString sid = fxTargetSource();
    const Source* s = m_project.find(sid);
    QMenu* sourceMenu = menu->addMenu(!s ? L("Source Adjustments (no source)", "소스 보정 (소스 없음)")
                                         : L("Source Adjustments: %1", "소스 보정: %1").arg(QFontMetrics(menu->font()).elidedText(s->displayName(), Qt::ElideMiddle, 220)));
    sourceMenu->setObjectName("FxMenuSource");
    sourceMenu->setToolTipsVisible(true);
    fillFxMenu(sourceMenu, {}, s ? sid : QString(), QStringLiteral("SourceFx"));
    if (!s) sourceMenu->setEnabled(false);
}

QString MainWindow::fxTargetSource() const
{
    // The source viewed on its own, else the source of the target clip.
    if (!m_soloId.isEmpty()) return m_project.find(m_soloId) ? m_soloId : QString();
    if (const TimelineClip* c = m_project.timeline.clip(fxTargetClip())) return c->sourceId;
    return {};
}

void MainWindow::refreshFxPanel()
{
    if (!m_fxDock || !m_fxEditor) return;
    // Clip mode falls back to the source while one is viewed on its own (there is no clip then).
    QString sourceId;
    QString uid = fxTargetClip();
    if (m_fxTargetBox && (m_fxTargetBox->currentIndex() == 1 || (uid.isEmpty() && !m_soloId.isEmpty()))) {
        sourceId = fxTargetSource();
        uid.clear();
    }
    if (uid != m_fxClipUid || sourceId != m_fxSourceId) {
        flushFxEdit();
        m_fxClipUid = uid;
        m_fxSourceId = sourceId;
    }
    if (!m_fxSourceId.isEmpty()) {
        const Source* s = m_project.find(m_fxSourceId);
        m_fxEditor->setEnabled(s);
        if (!s) return;
        const Loc loc = locate(m_current);
        const int64_t frame = loc && loc.source && loc.source->id == m_fxSourceId ? loc.local : -1;
        m_fxLabel->setText(frame >= 0 ? L("Source %1 · frame %2 (every clip of it)", "소스 %1 · 프레임 %2 (그 소스의 모든 클립)").arg(s->displayName()).arg(frame)
                                      : L("Source %1 (every clip of it)", "소스 %1 (그 소스의 모든 클립)").arg(s->displayName()));
        if (!m_fxSourceBefore) m_fxEditor->setStack(s->adjust);
        m_fxEditor->setFrame(frame);
        return;
    }
    const TimelineClip* clip = m_project.timeline.clip(m_fxClipUid);
    m_fxEditor->setEnabled(clip);
    if (!clip) {
        m_fxLabel->setText(L("Select a video clip on the timeline (or put the playhead on one).",
                             "타임라인에서 비디오 클립을 선택하거나 재생 위치를 클립 위에 두세요."));
        m_fxEditor->setStack({});
        m_fxEditor->setFrame(-1);
        return;
    }
    const Source* s = m_project.find(clip->sourceId);
    const QString name = clip->name.isEmpty() && s ? s->displayName() : clip->name;
    const tl::Span sp = tl::span(*clip, lengthFn());
    const bool inside = m_soloId.isEmpty() && sp.contains(m_current);
    m_fxLabel->setText(inside ? L("%1 · source frame %2", "%1 · 소스 프레임 %2").arg(name).arg(sp.sourceAt(m_current - sp.start))
                              : L("%1 · move the playhead into the clip to set amount keys", "%1 · 강도 키는 재생 위치를 클립 안에 두고 넣습니다").arg(name));
    if (!m_fxBefore) m_fxEditor->setStack(clip->adjust);  // never under a pending edit
    m_fxEditor->setFrame(inside ? sp.sourceAt(m_current - sp.start) : -1);
}

void MainWindow::commitSourceFx(const QString& sourceId, const AdjustStack& before, const AdjustStack& after, const QString& what)
{
    if (!m_project.find(sourceId)) return;
    if (before == after) {
        applySourceFx(sourceId, after);
        return;
    }
    m_view->commitEdits();
    if (m_pending) commitEdit();
    Edit e;
    e.isSourceFx = true;
    e.sourceId = sourceId;
    e.fxBefore = std::make_shared<AdjustStack>(before);
    e.fxAfter = std::make_shared<AdjustStack>(after);
    m_undo.push_back(e);
    if (m_undo.size() > 1000) m_undo.removeFirst();
    m_redo.clear();
    applySourceFx(sourceId, after);
    if (!what.isEmpty() && m_console) m_console->append(QStringLiteral("Source fx: %1").arg(what));
}

void MainWindow::applySourceFx(const QString& sourceId, const AdjustStack& stack)
{
    Source* s = m_project.find(sourceId);
    if (!s) return;
    s->adjust = stack;
    m_layersKey.clear();
    setDirty(true);
    goToFrame(m_current);
    updateCompareFrame(false);
    if (m_editor) m_editor->update();  // the fx chips
    if (m_fxDock && m_fxDock->isVisible() && !m_fxSourceBefore) refreshFxPanel();
}

void MainWindow::flushFxEdit()
{
    if (m_fxCommitTimer) m_fxCommitTimer->stop();
    if (m_fxSourceBefore) {
        const AdjustStack before = *m_fxSourceBefore;
        m_fxSourceBefore.reset();
        if (const Source* s = m_project.find(m_fxSourceId)) commitSourceFx(m_fxSourceId, before, s->adjust, L("Adjustments", "보정"));
    }
    if (!m_fxBefore) return;
    TimelineDoc after = m_project.timeline;
    m_project.timeline.takeLayout(*m_fxBefore);
    m_fxBefore.reset();
    commitTimeline(after, L("Adjustments", "보정"));
}

// ============================================================================ frame notes

void MainWindow::buildNotesPanel()
{
    m_notesDock = new QDockWidget(L("Frame Notes", "프레임 메모"), this);
    m_notesDock->setObjectName("FrameNotesDock");
    m_notesDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    // Item #31: notes are Markdown, written with a format toolbar, shown rendered and listed as
    // cards (click a card to read the whole note).
    m_notesPanel = new FrameNotesPanel;
    m_noteEdit = m_notesPanel->editor();
    m_noteLabel = m_notesPanel->headerLabel();
    m_notesList = m_notesPanel->list();
    m_noteEdit->installEventFilter(this);
    m_noteTitle = m_notesPanel->titleEdit();
    m_noteTitle->installEventFilter(this);
    m_noteLabel->setText(L("No clip", "클립 없음"));
    m_notesPanel->setEditable(false);
    m_notesDock->setWidget(m_notesPanel);
    addDockWidget(Qt::RightDockWidgetArea, m_notesDock);
    m_notesDock->hide();
    {
        QSettings settings;
        m_notesPanel->setPreviewing(settings.value("notes/preview", false).toBool());
    }

    connect(m_noteEdit, &QPlainTextEdit::textChanged, this, [this] {
        if (!m_syncingNote) m_noteDirty = true;
    });
    connect(m_noteTitle, &QLineEdit::textChanged, this, [this] {
        if (!m_syncingNote) m_noteDirty = true;
    });
    connect(m_notesPanel, &FrameNotesPanel::detailsRequested, this, [this] { viewCurrentFrameNote(); });
    connect(m_notesList, &FrameNotesList::detailsRequested, this, &MainWindow::openNoteWindow);
    connect(m_notesPanel, &FrameNotesPanel::saveRequested, this, [this] { commitNoteEditor(); });
    connect(m_notesPanel, &FrameNotesPanel::deleteRequested, this, [this] {
        if (m_noteSource.isEmpty() || m_noteFrame < 0) return;
        m_noteDirty = false;
        setNote(m_noteSource, m_noteFrame, QString(), QString());
        syncNoteEditor();
    });
    connect(m_notesPanel, &FrameNotesPanel::exportRequested, this, &MainWindow::exportNotes);
    connect(m_notesPanel, &FrameNotesPanel::previewTaskToggled, this, [this](int index) {
        if (m_noteSource.isEmpty() || m_noteFrame < 0) return;
        const QString text = NoteMarkdown::toggleTask(m_noteEdit->toPlainText(), index);
        m_noteDirty = false;
        setNote(m_noteSource, m_noteFrame, m_noteTitle->text(), text);
        if (m_notesPanel->isPreviewing()) m_notesPanel->preview()->setNote(m_noteEdit->toPlainText());
    });
    connect(m_notesList, &FrameNotesList::goToRequested, this, &MainWindow::goToNote);
    auto noteTarget = [this](const QString& id, int frame) {
        m_deleteContext = DeleteContext::Notes;
        m_deleteNoteSource = id;
        m_deleteNoteFrame = frame;
    };
    connect(m_notesList, &FrameNotesList::goToRequested, this, noteTarget);
    connect(m_notesList, &FrameNotesList::cardClicked, this, noteTarget);
    // Item #41 (6): notes are edited in the note window; the dock only lists them.
    connect(m_notesList, &FrameNotesList::editRequested, this, [this](const QString& id, int frame) {
        goToNote(id, frame);
        editNoteInWindow(id, frame);
    });
    connect(m_notesPanel, &FrameNotesPanel::addRequested, this, [this] { writeCurrentFrameNote(true); });
    connect(m_notesPanel, &FrameNotesPanel::editNoteRequested, this, [this] { writeCurrentFrameNote(false); });
    connect(m_notesList, &FrameNotesList::deleteRequested, this, [this](const QString& id, int frame) {
        if (id == m_noteSource && frame == m_noteFrame) m_noteDirty = false;
        setNote(id, frame, QString(), QString());
    });
    connect(m_notesList, &FrameNotesList::taskToggled, this, &MainWindow::toggleNoteTask);
    connect(m_notesList, &FrameNotesList::editInWindowRequested, this, [this](const QString& id, int frame) {
        goToNote(id, frame);
        editNoteInWindow(id, frame);
    });
    connect(m_notesDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) {
            refreshNotes();
            syncNoteEditor();
            // First time it opens in a session: give the notes a readable size (the right column
            // is shared with Layers and starts narrow). Later sizes are the user's.
            if (!m_notesDock->property("sized").toBool()) {
                m_notesDock->setProperty("sized", true);
                QTimer::singleShot(0, this, [this] {
                    if (!m_notesDock->isVisible() || m_notesDock->isFloating()) return;
                    if (m_notesDock->width() < 380) resizeDocks({ m_notesDock }, { 380 }, Qt::Horizontal);
                    const int want = std::min(640, int(height() * 0.62));
                    if (m_notesDock->height() < want) resizeDocks({ m_notesDock }, { want }, Qt::Vertical);
                });
            }
        }
    });
}

void MainWindow::toggleNoteTask(const QString& id, int frame, int index)
{
    const Source* s = m_project.find(id);
    if (!s) return;
    if (id == m_noteSource && frame == m_noteFrame) commitNoteEditor();
    const auto it = s->notes.find(frame);
    if (it == s->notes.end()) return;
    setNote(id, frame, NoteMarkdown::toggleTask(it->second, index));
}

void MainWindow::viewCurrentFrameNote()
{
    commitNoteEditor();
    const EditTarget t = editTarget();
    if (!t) {
        showToast(L("No clip", "클립 없음"));
        return;
    }
    if (!t.source->notes.count(t.frame)) {
        showToast(L("This frame has no note · Ctrl+Shift+N writes one", "이 프레임에는 메모가 없습니다 · Ctrl+Shift+N으로 작성"));
        return;
    }
    openNoteWindow(t.source->id, t.frame);
}

void MainWindow::ensureNoteWindow()
{
    if (m_noteWindow) return;
    m_noteWindow = new FrameNoteWindow(this);
    connect(m_noteWindow, &FrameNoteWindow::goToRequested, this, &MainWindow::goToNote);
    connect(m_noteWindow, &FrameNoteWindow::taskToggled, this, &MainWindow::toggleNoteTask);
    // Item #34: the window edits in place (also over a full-screen main window).
    connect(m_noteWindow, &FrameNoteWindow::saveRequested, this, [this](const QString& sid, int f, const QString& title, const QString& text) {
        if (sid == m_noteSource && f == m_noteFrame) m_noteDirty = false;  // the window's text wins over the dock's
        setNote(sid, f, title, text);
    });
}

void MainWindow::openNoteWindow(const QString& id, int frame)
{
    commitNoteEditor();
    ensureNoteWindow();
    m_noteWindow->setEntries(noteEntries());
    m_noteWindow->showNote(id, frame);
}

void MainWindow::editNoteInWindow(const QString& id, int frame)
{
    commitNoteEditor();
    const Source* s = m_project.find(id);
    if (!s || frame < 0) return;
    ensureNoteWindow();
    FrameNoteEntry draft;
    draft.sourceId = id;
    draft.frame = frame;
    draft.timelineFrame = m_seq.globalFor(id, frame);
    draft.clip = s->displayName();
    draft.time = tc(frame, s->fps);
    if (auto it = s->notes.find(frame); it != s->notes.end()) draft.text = it->second;
    if (auto it = s->noteTitles.find(frame); it != s->noteTitles.end()) draft.title = it->second;
    m_noteWindow->setEntries(noteEntries());
    m_noteWindow->editNote(draft);
}

bool MainWindow::notesDockUsable() const
{
    return !m_viewerOnly && !m_borderlessFullscreen && !isFullScreen();
}

void MainWindow::writeCurrentFrameNote(bool focusTitle)
{
    // Item #41 (6): a note is written in the note window (also over a full-screen viewer); the
    // notes dock shows the saved notes.
    const EditTarget t = editTarget();
    if (!t) {
        showToast(L("No clip", "클립 없음"));
        return;
    }
    editNoteInWindow(t.source->id, t.frame);
    if (!m_noteWindow) return;
    if (focusTitle) m_noteWindow->titleEdit()->setFocus();
    else m_noteWindow->editor()->setFocus();
}

void MainWindow::goToNote(const QString& id, int frame)
{
    if (!m_soloId.isEmpty() && m_soloId != id) setSolo(QString());
    int64_t g = m_seq.globalFor(id, frame, m_seq.indexAt(m_current));
    if (g < 0 && m_soloId.isEmpty()) {
        setSolo(id);  // trimmed out of the timeline: view the source itself
        g = m_seq.globalFor(id, frame);
    }
    if (g >= 0) goToFrame(g);
}

void MainWindow::commitNoteEditor()
{
    if (!m_noteDirty || m_noteSource.isEmpty() || m_noteFrame < 0) return;
    m_noteDirty = false;
    setNote(m_noteSource, m_noteFrame, m_noteTitle ? m_noteTitle->text() : QString(), m_noteEdit->toPlainText());
}

void MainWindow::syncNoteEditor()
{
    if (!m_notesDock || !m_noteEdit || !m_notesPanel) return;
    const EditTarget t = editTarget();
    const QString id = t ? t.source->id : QString();
    const int frame = t ? t.frame : -1;
    if (id == m_noteSource && frame == m_noteFrame && !m_noteDirty) return;
    if (id != m_noteSource || frame != m_noteFrame) commitNoteEditor();  // keep what was typed on the previous frame
    m_noteSource = id;
    m_noteFrame = frame;
    m_syncingNote = true;
    QString text, title;
    if (t) {
        if (auto it = t.source->notes.find(frame); it != t.source->notes.end()) text = it->second;
        if (auto it = t.source->noteTitles.find(frame); it != t.source->noteTitles.end()) title = it->second;
    }
    if (m_noteEdit->toPlainText() != text) m_noteEdit->setPlainText(text);
    if (m_noteTitle->text() != title) m_noteTitle->setText(title);
    m_syncingNote = false;
    m_noteDirty = false;
    m_notesPanel->setEditable(bool(t));
    m_notesPanel->setCurrentHasNote(!text.isEmpty() || !title.isEmpty());
    if (m_notesPanel->isPreviewing()) m_notesPanel->preview()->setNote(text);
    m_noteLabel->setText(t ? L("Frame %1 · %2", "프레임 %1 · %2").arg(m_current).arg(t.source->displayName()) : L("No clip", "클립 없음"));
    m_noteLabel->setToolTip(t ? L("%1 · source frame %2", "%1 · 소스 프레임 %2").arg(t.source->displayName()).arg(frame) : QString());
    m_notesList->setCurrent(id, frame);
}

void MainWindow::setNote(const QString& sourceId, int frame, const QString& rawText)
{
    const Source* s = m_project.find(sourceId);
    QString title;
    if (s)
        if (auto it = s->noteTitles.find(frame); it != s->noteTitles.end()) title = it->second;
    if (rawText.trimmed().isEmpty()) title.clear();  // clearing the text deletes the whole note
    setNote(sourceId, frame, title, rawText);
}

void MainWindow::setNote(const QString& sourceId, int frame, const QString& rawTitle, const QString& rawText)
{
    Source* s = m_project.find(sourceId);
    if (!s || frame < 0) return;
    const QString text = rawText.trimmed();
    const QString title = rawTitle.simplified();
    Edit e;
    e.isNote = true;
    e.sourceId = sourceId;
    e.frame = frame;
    if (auto it = s->notes.find(frame); it != s->notes.end()) e.noteBefore = it->second;
    if (auto it = s->noteTitles.find(frame); it != s->noteTitles.end()) e.noteTitleBefore = it->second;
    if (!text.isEmpty() || !title.isEmpty()) {  // a title alone is a note too
        e.noteAfter = text;
        e.noteTitleAfter = title;
    }
    if (e.noteBefore == e.noteAfter && e.noteTitleBefore == e.noteTitleAfter) return;
    if (m_pending) commitEdit();
    m_undo.push_back(e);
    if (m_undo.size() > 1000) m_undo.removeFirst();
    m_redo.clear();
    if (e.noteAfter) s->notes[frame] = *e.noteAfter;
    else s->notes.erase(frame);
    if (e.noteAfter && !title.isEmpty()) s->noteTitles[frame] = title;
    else s->noteTitles.erase(frame);
    setDirty(true);
    if (sourceId == m_noteSource && frame == m_noteFrame) {
        m_syncingNote = true;
        if (m_noteEdit->toPlainText().trimmed() != text) m_noteEdit->setPlainText(text);
        if (m_noteTitle && m_noteTitle->text().simplified() != title) m_noteTitle->setText(e.noteAfter ? title : QString());
        m_syncingNote = false;
        m_noteDirty = false;
        m_notesPanel->setCurrentHasNote(bool(e.noteAfter));
    }
    refreshNotes();
    refreshTimelineEditor();
    showToast(!e.noteAfter ? L("Note deleted", "메모를 삭제했습니다") : L("Note saved · frame %1", "메모 저장 · 프레임 %1").arg(frame), 1500);
}

QVector<FrameNoteEntry> MainWindow::noteEntries() const
{
    QVector<FrameNoteEntry> entries;
    for (const Source& s : m_project.sources)
        for (const auto& [frame, text] : s.notes) {
            FrameNoteEntry e;
            e.sourceId = s.id;
            e.frame = frame;
            e.timelineFrame = m_seq.globalFor(s.id, frame);
            e.clip = s.displayName();
            e.time = tc(frame, s.fps);
            e.text = text;
            if (auto t = s.noteTitles.find(frame); t != s.noteTitles.end()) e.title = t->second;
            entries << e;
        }
    return entries;
}

void MainWindow::refreshNotes()
{
    const bool window = m_noteWindow && m_noteWindow->isVisible();
    const bool dock = m_notesList && m_notesDock && m_notesDock->isVisible();
    if (!window && !dock) return;
    const QVector<FrameNoteEntry> entries = noteEntries();
    if (window) m_noteWindow->setEntries(entries);
    if (!dock) return;
    m_notesList->setEntries(entries);
    m_notesList->setCurrent(m_noteSource, m_noteFrame);
    m_notesPanel->setNoteCount(int(entries.size()));
}

void MainWindow::exportNotes()
{
    commitNoteEditor();
    QSettings settings;
    const QString base = m_projectPath.isEmpty() ? QStringLiteral("notes") : QFileInfo(m_projectPath).completeBaseName() + QStringLiteral("_notes");
    QString path = QFileDialog::getSaveFileName(this, L("Export Frame Notes", "프레임 메모 내보내기"),
                                                QDir(settings.value("lastExportDir", QDir::homePath()).toString()).filePath(base + ".csv"),
                                                L("CSV (*.csv);;Markdown (*.md);;Text (*.txt)", "CSV (*.csv);;마크다운 (*.md);;텍스트 (*.txt)"));
    if (path.isEmpty()) return;
    const QString ext = QFileInfo(path).suffix().toLower();
    QString out;
    auto csvField = [](QString v) { return QStringLiteral("\"%1\"").arg(v.replace('"', QStringLiteral("\"\""))); };
    if (ext == QLatin1String("md")) out = QStringLiteral("# %1 — frame notes\n\n").arg(m_project.timeline.name);
    else if (ext != QLatin1String("txt")) out = QStringLiteral("frame,clip,source_frame,timecode,title,note\n");
    int count = 0;
    for (const Source& s : m_project.sources)
        for (const auto& [frame, text] : s.notes) {
            const int64_t g = m_seq.globalFor(s.id, frame);
            const QString time = tc(frame, s.fps);
            const auto titleIt = s.noteTitles.find(frame);
            const QString title = titleIt != s.noteTitles.end() ? titleIt->second : QString();
            if (ext == QLatin1String("md"))
                out += QStringLiteral("## Frame %1 · %2%6\n\n*Source frame %3 · %4*\n\n%5\n\n---\n\n").arg(g).arg(s.displayName()).arg(frame)
                           .arg(time, text, title.isEmpty() ? QString() : QStringLiteral(" — ") + title);
            else if (ext == QLatin1String("txt"))
                out += QStringLiteral("[%1] %2 @ %3 (%4)%6\n%5\n\n").arg(g).arg(s.displayName()).arg(frame)
                           .arg(time, text, title.isEmpty() ? QString() : QStringLiteral(" ") + title);
            else
                out += QStringLiteral("%1,%2,%3,%4,%5,%6\n").arg(g).arg(csvField(s.displayName())).arg(frame).arg(time, csvField(title), csvField(text));
            ++count;
        }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, L("Export Failed", "내보내기 실패"), f.errorString());
        return;
    }
    if (ext == QLatin1String("csv")) f.write("\xEF\xBB\xBF");  // Excel opens UTF-8 CSV correctly with a BOM
    f.write(out.toUtf8());
    if (!f.commit()) {
        QMessageBox::warning(this, L("Export Failed", "내보내기 실패"), f.errorString());
        return;
    }
    settings.setValue("lastExportDir", QFileInfo(path).absolutePath());
    showToast(L("Exported %1 notes", "메모 %1개를 내보냈습니다").arg(count));
}

// ============================================================================ motion graph

void MainWindow::buildMotionGraph()
{
    m_graphDock = new QDockWidget(L("Motion Graph", "모션 그래프"), this);
    m_graphDock->setObjectName("MotionGraphDock");
    m_graphDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    m_graph = new MotionGraph;
    m_graphDock->setWidget(m_graph);
    addDockWidget(Qt::BottomDockWidgetArea, m_graphDock);
    m_graphDock->hide();
    connect(m_graphDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) {
            m_graphSignature.clear();
            refreshMotionGraph();
        }
    });
    connect(m_graph, &MotionGraph::trackChosen, this, [this](const QString& id) {
        m_selectedTrackId = id;
        refreshAnnotations();
        refreshMotionGraph();
    });
    connect(m_graph, &MotionGraph::frameClicked, this, [this](int sourceFrame) {
        const EditTarget t = editTarget();
        if (!t) return;
        if (m_playing) stopPlayback();
        if (t.isB) {
            const int64_t a = compareALocalFor(sourceFrame);
            if (a >= 0 && !m_seq.segments.isEmpty()) goToFrame(m_seq.segments.front().start + a);
            return;
        }
        const int64_t g = m_seq.globalFor(t.source->id, sourceFrame, m_seq.indexAt(m_current));
        if (g >= 0) goToFrame(g);
    });
    connect(m_graph, &MotionGraph::bookmarkRequested, this, [this](const QVector<int>& frames) {
        const EditTarget t = editTarget();
        if (!t) return;
        int added = 0;
        for (int f : frames)
            if (!t.source->bookmarks.count(f)) {
                AnnotationList snapshot;
                for (const Source::Entry& e : t.source->renderable(f, m_drawingMode)) snapshot.append(t.source->evaluated(*e.annotation, f));
                t.source->bookmarks[f] = snapshot;
                ++added;
            }
        setDirty(true);
        refreshMarks();
        showToast(L("Bookmarked %1 key pose(s) · Ctrl+Space plays them stepped", "키 포즈 %1개 북마크 · Ctrl+Space로 단계 재생").arg(added), 3500);
    });
}

void MainWindow::refreshMotionGraph()
{
    if (!m_graph || !m_graphDock || !m_graphDock->isVisible()) return;
    const EditTarget t = editTarget();
    if (!t) {
        if (!m_graphSignature.isEmpty()) {
            m_graph->setTracks({}, QString());
            m_graph->setData({}, QSizeF(1, 1), 24, QString());
            m_graphSignature.clear();
        }
        return;
    }
    const Track* track = t.source->track(m_selectedTrackId);
    if (!track && !t.source->tracks.isEmpty()) track = &t.source->tracks.front();
    // Rebuild only when the clip, the track or its data changed (this runs on every frame).
    QString signature = t.source->id + QLatin1Char('|');
    for (const Track& tr : t.source->tracks) signature += tr.id + tr.name + QLatin1Char(',');
    if (track) {
        signature += QStringLiteral("|%1|%2|").arg(track->id).arg(track->points.size());
        if (!track->points.empty())
            signature += QStringLiteral("%1,%2,%3").arg(track->points.begin()->first).arg(track->points.rbegin()->first)
                             .arg(track->points.rbegin()->second.x() + track->points.begin()->second.y(), 0, 'f', 6);
    }
    if (signature != m_graphSignature) {
        m_graphSignature = signature;
        QVector<std::tuple<QString, QString, QColor>> list;
        for (const Track& tr : t.source->tracks) list.append({ tr.id, tr.name, tr.color });
        m_graph->setTracks(list, track ? track->id : QString());
        m_graph->setData(track ? track->points : std::map<int, QPointF>(), t.size, std::max(1.0, t.source->fps),
                         t.source->displayName() + (track ? QStringLiteral(" · ") + track->name : QString()));
    }
    m_graph->setCurrentFrame(t.frame);
}

// ============================================================================ animator viewing aids

void MainWindow::playOnNs(int n)
{
    if (m_seq.total <= 0) return;
    if (m_playing) stopPlayback();
    m_stepEvery = std::clamp(n, 2, 12);
    togglePlay(true);
}

void MainWindow::setFlip(bool on)
{
    m_view->setFlipHorizontal(on);
    if (m_flipAction) m_flipAction->setChecked(on);
    showToast(on ? L("Mirrored view (display only — exports are not flipped)", "좌우 반전 보기 (화면 표시만, 내보내기는 원본)") : L("Mirror off", "좌우 반전 끔"), 1800);
}

void MainWindow::updateHud()
{
    if (!m_view || !m_view->showHud()) return;
    const Loc loc = locate(m_current);
    if (!loc) {
        m_view->setHud(QString());
        return;
    }
    const double fps = viewFps();
    QString line1 = QStringLiteral("F %1   %2").arg(m_current).arg(tc(m_current, fps));
    QString line2 = QStringLiteral("%1  %2 / %3").arg(QFontMetrics(font()).elidedText(loc.source->displayName(), Qt::ElideMiddle, 220))
                        .arg(loc.rawLocal).arg(std::max<int64_t>(0, loc.server->frameCount() - 1));
    QString line3 = QStringLiteral("%1 fps").arg(fps, 0, 'f', fps == std::floor(fps) ? 0 : 3);
    if (m_stepped && m_playing) line3 += m_stepEvery > 1 ? L("  ·  on %1s", "  ·  %1프레임씩").arg(m_stepEvery) : L("  ·  stepped", "  ·  단계 재생");
    if (m_view->flipHorizontal()) line3 += L("  ·  mirrored", "  ·  반전");
    m_view->setHud(line1 + '\n' + line2 + '\n' + line3);
}

void MainWindow::reloadMedia()
{
    stopPlayback();
    m_view->commitEdits();
    if (m_pending) commitEdit();
    for (Source& s : m_project.sources) {
        m_media.remove(s.id);
        if (s.media.exists()) openServerFor(s);
    }
    m_shownKey.clear();
    m_shownCompareKey.clear();
    if (m_editor) m_editor->clearThumbnails();
    rebuildSequence();
    refreshProjectTree();
    refreshClipList();
    refreshProperties();
    showToast(L("Media reopened", "미디어를 다시 열었습니다"));
}

void MainWindow::populateOnionMenu()
{
    if (!m_onionMenu) return;
    m_onionMenu->clear();
    auto* box = new QWidget;
    box->setObjectName("OnionSettings");
    auto* v = new QVBoxLayout(box);
    v->setContentsMargins(14, 10, 14, 10);
    v->setSpacing(8);
    auto* title = new QLabel(L("<b>Onion Skin</b>", "<b>어니언 스킨</b>"));
    v->addWidget(title);
    auto* enabled = new QCheckBox(L("Show onion skin  (Shift+O)", "어니언 스킨 표시  (Shift+O)"));
    enabled->setObjectName("OnionEnabled");
    enabled->setChecked(m_onion);
    v->addWidget(enabled);
    auto* form = new QFormLayout;
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(6);
    auto spin = [&](int value, int lo, int hi, const char* name) {
        auto* s = new QSpinBox;
        s->setRange(lo, hi);
        s->setValue(value);
        s->setFixedWidth(64);
        s->setObjectName(name);
        return s;
    };
    auto* mode = new QComboBox;
    mode->setObjectName("OnionMode");
    mode->addItems({ L("Drawings by key", "그림: 키 기준"), L("Drawings by frame distance", "그림: 프레임 거리 기준") });
    mode->setCurrentIndex(m_onionMode);
    form->addRow(L("Mode", "방식"), mode);
    auto pair = [&](QSpinBox* a, QSpinBox* b) {
        auto* w = new QWidget;
        auto* h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(new QLabel(L("before", "이전")));
        h->addWidget(a);
        h->addSpacing(8);
        h->addWidget(new QLabel(L("after", "이후")));
        h->addWidget(b);
        h->addStretch(1);
        return w;
    };
    auto* before = spin(m_onionBefore, 0, 8, "OnionBefore");
    auto* after = spin(m_onionAfter, 0, 8, "OnionAfter");
    form->addRow(L("Drawings", "그림"), pair(before, after));
    auto* vBefore = spin(m_onionVideoBefore, 0, 8, "OnionVideoBefore");
    auto* vAfter = spin(m_onionVideoAfter, 0, 8, "OnionVideoAfter");
    form->addRow(L("Video frames", "영상 프레임"), pair(vBefore, vAfter));
    auto* step = spin(m_onionStep, 1, 12, "OnionStep");
    step->setToolTip(L("Frames between ghosts: 2 = every other frame (animation on twos)", "고스트 사이 프레임 간격: 2 = 한 프레임 건너 (2s 애니메이션)"));
    form->addRow(L("Every N frames", "N프레임마다"), step);
    auto* opacity = new QSlider(Qt::Horizontal);
    opacity->setObjectName("OnionOpacity");
    opacity->setRange(5, 90);
    opacity->setValue(int(std::round(m_onionOpacity * 100)));
    opacity->setFixedWidth(150);
    form->addRow(L("Opacity (nearest)", "불투명도 (가장 가까운)"), opacity);
    auto* tint = new QCheckBox(L("Tint", "색 입히기"));
    tint->setObjectName("OnionTint");
    tint->setChecked(m_onionTint);
    auto* beforeColor = new QToolButton;
    auto* afterColor = new QToolButton;
    beforeColor->setToolTip(L("Before colour", "이전 색"));
    afterColor->setToolTip(L("After colour", "이후 색"));
    beforeColor->setIcon(colorIcon(m_onionBeforeColor));
    afterColor->setIcon(colorIcon(m_onionAfterColor));
    auto* tintRow = new QWidget;
    auto* th = new QHBoxLayout(tintRow);
    th->setContentsMargins(0, 0, 0, 0);
    th->addWidget(tint);
    th->addSpacing(8);
    th->addWidget(beforeColor);
    th->addWidget(afterColor);
    th->addStretch(1);
    form->addRow(L("Colours", "색상"), tintRow);
    auto* playing = new QCheckBox(L("Show while playing", "재생 중에도 표시"));
    playing->setObjectName("OnionWhilePlaying");
    playing->setChecked(m_onionWhilePlaying);
    form->addRow(QString(), playing);
    v->addLayout(form);
    auto* hint = new QLabel(L("Before = warm, after = cool, fading with distance — like 2D animation packages.",
                              "이전 = 따뜻한 색, 이후 = 차가운 색, 멀수록 흐려짐 — 2D 애니메이션 툴과 같은 방식."));
    hint->setObjectName("Muted");
    hint->setWordWrap(true);
    hint->setMaximumWidth(300);
    v->addWidget(hint);
    auto* act = new QWidgetAction(m_onionMenu);
    act->setDefaultWidget(box);
    m_onionMenu->addAction(act);

    auto save = [this] {
        QSettings s;
        s.setValue("onion/mode", m_onionMode);
        s.setValue("onion/before", m_onionBefore);
        s.setValue("onion/after", m_onionAfter);
        s.setValue("onion/videoBefore", m_onionVideoBefore);
        s.setValue("onion/videoAfter", m_onionVideoAfter);
        s.setValue("onion/step", m_onionStep);
        s.setValue("onion/opacity", m_onionOpacity);
        s.setValue("onion/tint", m_onionTint);
        s.setValue("onion/whilePlaying", m_onionWhilePlaying);
        s.setValue("onion/beforeColor", m_onionBeforeColor.name());
        s.setValue("onion/afterColor", m_onionAfterColor.name());
        s.remove("onion/video");
        refreshAnnotations();
    };
    connect(enabled, &QCheckBox::toggled, this, [this](bool on) { if (on != m_onion) setOnion(on); });
    connect(mode, &QComboBox::currentIndexChanged, this, [this, save](int i) { m_onionMode = i; save(); });
    connect(before, &QSpinBox::valueChanged, this, [this, save](int x) { m_onionBefore = x; save(); });
    connect(after, &QSpinBox::valueChanged, this, [this, save](int x) { m_onionAfter = x; save(); });
    connect(vBefore, &QSpinBox::valueChanged, this, [this, save](int x) { m_onionVideoBefore = x; save(); });
    connect(vAfter, &QSpinBox::valueChanged, this, [this, save](int x) { m_onionVideoAfter = x; save(); });
    connect(step, &QSpinBox::valueChanged, this, [this, save](int x) { m_onionStep = x; save(); });
    connect(opacity, &QSlider::valueChanged, this, [this, save](int x) { m_onionOpacity = x / 100.0; save(); });
    connect(tint, &QCheckBox::toggled, this, [this, save](bool on) { m_onionTint = on; save(); });
    connect(playing, &QCheckBox::toggled, this, [this, save](bool on) { m_onionWhilePlaying = on; save(); });
    auto pick = [this, save](QToolButton* button, QColor* target) {
        const QColor c = QColorDialog::getColor(*target, this, L("Onion Colour", "어니언 색상"));
        if (!c.isValid()) return;
        *target = c;
        button->setIcon(colorIcon(c));
        save();
    };
    connect(beforeColor, &QToolButton::clicked, this, [pick, beforeColor, this] { pick(beforeColor, &m_onionBeforeColor); });
    connect(afterColor, &QToolButton::clicked, this, [pick, afterColor, this] { pick(afterColor, &m_onionAfterColor); });
    // Keep the checkbox in step with Shift+O / the toolbar button.
    connect(m_onionMenu, &QMenu::aboutToShow, enabled, [this, enabled] {
        const QSignalBlocker block(enabled);
        enabled->setChecked(m_onion);
    });
}

// ============================================================================ help

void MainWindow::showShortcuts()
{
    QDialog dialog(this);
    dialog.setObjectName("ShortcutsDialog");
    dialog.setWindowTitle(L("Keyboard Shortcuts", "단축키"));
    dialog.resize(980, 720);
    auto* v = new QVBoxLayout(&dialog);
    v->setContentsMargins(18, 16, 18, 14);
    v->setSpacing(10);
    auto* head = new QHBoxLayout;
    auto* title = new QLabel(L("<span style='font-size:16px; font-weight:600'>Keyboard Shortcuts</span>"
                               "<br><span style='color:#a3a097'>Your current keys — change them in Tools › HotKey Manager.</span>",
                               "<span style='font-size:16px; font-weight:600'>단축키</span>"
                               "<br><span style='color:#a3a097'>현재 설정된 키입니다 — 도구 › 단축키 관리자에서 바꿀 수 있습니다.</span>"));
    head->addWidget(title, 1);
    auto* search = new QLineEdit;
    search->setObjectName("ShortcutSearch");
    search->setPlaceholderText(L("Search commands or keys…", "명령 또는 키 검색…"));
    search->setClearButtonEnabled(true);
    search->setFixedWidth(260);
    head->addWidget(search, 0, Qt::AlignBottom);
    v->addLayout(head);

    // Categories follow the menus; mouse / tablet / timeline gestures are listed separately.
    struct Row {
        QString command, keys;
    };
    QMap<QString, QVector<Row>> groups;
    QStringList order;
    auto group = [&](const QString& name) -> QVector<Row>& {
        if (!order.contains(name)) order << name;
        return groups[name];
    };
    for (QAction* top : menuBar()->actions()) {
        QMenu* menu = top->menu();
        if (!menu) continue;
        std::function<void(QMenu*, const QString&)> walk = [&](QMenu* m, const QString& cat) {
            for (QAction* a : m->actions()) {
                if (a->menu()) {
                    walk(a->menu(), cat);
                    continue;
                }
                if (a->isSeparator() || a->shortcut().isEmpty()) continue;
                QString text = a->text().section('\t', 0, 0);
                text.remove('&');
                group(cat).append({ text, a->shortcut().toString(QKeySequence::NativeText) });
            }
        };
        QString cat = top->text();
        cat.remove('&');
        walk(menu, cat);
    }
    // Alternate keys that live outside the menus (Ctrl+Y, Backspace, Esc...)
    for (QAction* a : m_hotkeys)
        if (!a->property("commandMenu").toString().isEmpty() || a->shortcut().isEmpty()) continue;
        else group(L("Also", "보조 키")).append({ a->property("commandLabel").toString(), a->shortcut().toString(QKeySequence::NativeText) });
    auto& mouse = group(L("Mouse & Pen", "마우스 & 펜"));
    mouse << Row{ L("Scrub anywhere (Shift: slower)", "어디서나 스크럽 (Shift: 천천히)"), QStringLiteral("Alt+Drag") }
          << Row{ L("Pan the view", "화면 이동"), L("Middle Drag", "가운데 버튼 드래그") }
          << Row{ L("Zoom", "확대 / 축소"), L("Wheel", "휠") }
          << Row{ L("Straight pen stroke", "직선 펜 획"), L("Shift+Drag", "Shift+드래그") }
          << Row{ L("Keep proportions / snap rotation 15°", "비율 유지 / 15° 회전 스냅"), L("Shift+Handle", "Shift+핸들") }
          << Row{ L("Context menu (notes, markers, bars)", "컨텍스트 메뉴 (주석, 마커, 바)"), L("Right Click", "우클릭") };
    auto& tl = group(L("Timeline Panel", "타임라인 패널"));
    tl << Row{ L("Move a clip", "클립 이동"), L("Drag Clip", "클립 드래그") }
       << Row{ L("Trim In / Out (snaps to the playhead)", "In / Out 트림 (재생 위치에 스냅)"), L("Drag Clip Edge", "클립 가장자리 드래그") }
       << Row{ L("Remove the selected clip", "선택한 클립 삭제"), QStringLiteral("Delete") }
       << Row{ L("Zoom around the pointer", "포인터 기준 확대"), QStringLiteral("Ctrl+Wheel") }
       << Row{ L("Zoom in / out", "확대 / 축소"), QStringLiteral("+ / −") }
       << Row{ L("Add a source", "소스 추가"), L("Drag from Project View", "프로젝트 뷰에서 드래그") };

    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget;
    // Two balanced columns (each card goes to the shorter one), so short groups don't leave holes.
    auto* columns = new QHBoxLayout(content);
    columns->setContentsMargins(0, 0, 6, 0);
    columns->setSpacing(14);
    QVBoxLayout* column[2] = { new QVBoxLayout, new QVBoxLayout };
    int columnRows[2] = { 0, 0 };
    for (QVBoxLayout* c : column) {
        c->setSpacing(14);
        columns->addLayout(c, 1);
    }
    struct Card {
        QWidget* card;
        QVector<std::pair<QWidget*, QString>> rows;  // row widget, search text
    };
    auto cards = std::make_shared<QVector<Card>>();
    const QString keycap = QStringLiteral("background:%1; border:1px solid %2; border-bottom-width:2px; border-radius:5px; padding:1px 7px; "
                                          "color:%3; font-family:'Cascadia Mono',Consolas,monospace; font-size:11px;")
                               .arg(Pal::raised.name(), Pal::border.name(), Pal::textStrong.name());
    int index = 0;
    for (const QString& name : order) {
        const QVector<Row>& rows = groups[name];
        if (rows.isEmpty()) continue;
        auto* card = new QWidget;
        card->setObjectName("ShortcutCard");
        card->setAttribute(Qt::WA_StyledBackground);
        card->setStyleSheet(QStringLiteral("#ShortcutCard { background:%1; border:1px solid %2; border-radius:10px; }").arg(Pal::panel.name(), Pal::divider.name()));
        auto* cv = new QVBoxLayout(card);
        cv->setContentsMargins(14, 10, 14, 12);
        cv->setSpacing(5);
        auto* heading = new QLabel(name);
        heading->setStyleSheet(QStringLiteral("color:%1; font-size:12px; font-weight:600;").arg(Pal::textDim.name()));
        cv->addWidget(heading);
        Card c{ card, {} };
        for (const Row& r : rows) {
            auto* row = new QWidget;
            auto* h = new QHBoxLayout(row);
            h->setContentsMargins(0, 1, 0, 1);
            h->setSpacing(4);
            auto* label = new QLabel(r.command);
            label->setStyleSheet(QStringLiteral("color:%1;").arg(Pal::text.name()));
            h->addWidget(label, 1);
            for (const QString& chord : r.keys.split(QStringLiteral(", "))) {
                auto* key = new QLabel(chord);
                key->setStyleSheet(keycap);
                h->addWidget(key);
            }
            cv->addWidget(row);
            c.rows.append({ row, (r.command + ' ' + r.keys).toLower() });
        }
        const int side = columnRows[0] <= columnRows[1] ? 0 : 1;
        column[side]->addWidget(card);
        columnRows[side] += int(rows.size()) + 2;  // + heading and padding
        cards->append(c);
        ++index;
    }
    for (QVBoxLayout* c : column) c->addStretch(1);
    scroll->setWidget(content);
    v->addWidget(scroll, 1);
    connect(search, &QLineEdit::textChanged, &dialog, [cards](const QString& text) {
        const QString q = text.trimmed().toLower();
        for (const Card& c : *cards) {
            bool any = false;
            for (const auto& [row, hay] : c.rows) {
                const bool match = q.isEmpty() || hay.contains(q);
                row->setVisible(match);
                any = any || match;
            }
            c.card->setVisible(any);
        }
    });

    auto* buttons = new QHBoxLayout;
    auto* manager = new QPushButton(Icons::icon("keyboard"), L("HotKey Manager...", "단축키 관리자..."));
    auto* guide = new QPushButton(Icons::icon("help"), L("User Guide", "사용 설명서"));
    auto* close = new QPushButton(L("Close", "닫기"));
    close->setDefault(true);
    buttons->addWidget(manager);
    buttons->addWidget(guide);
    buttons->addStretch(1);
    buttons->addWidget(close);
    v->addLayout(buttons);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    connect(manager, &QPushButton::clicked, &dialog, [this, &dialog] {
        dialog.accept();
        HotkeyManager hm(m_hotkeys, this);
        hm.exec();
    });
    connect(guide, &QPushButton::clicked, &dialog, [this] { openUserGuide(); });
    search->setFocus();
    dialog.exec();
}

void MainWindow::openUserGuide()
{
    const QStringList candidates = {
        QApplication::applicationDirPath() + QStringLiteral("/docs/USER-GUIDE.html"),
    };
    for (const QString& path : candidates)
        if (QFileInfo::exists(path)) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
            return;
        }
    if (Platform::isAndroid()) {  // no local copy in the APK: the guide on GitHub
        Platform::openExternal(QStringLiteral("https://github.com/%1/blob/main/docs/USER-GUIDE.html").arg(Edition::repository()));
        return;
    }
    QMessageBox::information(this, L("User Guide", "사용 설명서"),
                             L("The guide wasn't found next to CHARONOS.exe (docs\\USER-GUIDE.html). Reinstall CHARONOS to restore it.",
                               "CHARONOS.exe 옆에서 설명서(docs\\USER-GUIDE.html)를 찾지 못했습니다. 다시 설치하면 복원됩니다."));
}

// ---------------------------------------------------------------- Sessions

void MainWindow::switchToSession(int index, bool saveCurrent)
{
    if (index < 0 || index >= m_project.sessionCount()) return;
    if (saveCurrent && index == m_project.currentSession && !m_seq.segments.isEmpty()) return;
    if (saveCurrent) {
        m_view->commitEdits();
        if (m_pending) commitEdit();
    }
    stopPlayback();
    m_undo.clear();
    m_redo.clear();
    // Compare canvases belong to a session; carry the open one over instead of leaking drawings.
    if (saveCurrent && m_compareMode != CompareMode::Off && m_project.hasSessions()) {
        const int idx = static_cast<int>(m_compareMode) - 1;
        if (idx >= 0 && idx < 4) m_project.session().compareCanvases[idx] = m_compareSource.annotations;
    }
    if (saveCurrent)
        m_project.switchSession(index);
    else
        m_project.loadSession(index);  // discard the deleted session's live data
    if (m_compareMode != CompareMode::Off && m_project.hasSessions()) {
        const int idx = static_cast<int>(m_compareMode) - 1;
        if (idx >= 0 && idx < 4) m_compareSource.annotations = m_project.session().compareCanvases[idx];
    }
    m_soloId.clear();
    // A new session has its own layer stack; re-point the panel and thumbnails at it.
    m_layerFocusId = m_project.session().effectiveActiveId();
    invalidateLayerThumbs();
    rebuildSequence();
    goToFrame(0);
    m_timelineTitle->setText(m_project.timeline.name.isEmpty() ? m_project.session().name : m_project.timeline.name);
    refreshProjectTree();
    refreshClipList();
    refreshProperties();
    refreshTimelineEditor();
    refreshLayerPanel();
    updateResolutionMenu(currentSourceMediaSize());
    showToast(L("Session: %1", "세션: %1").arg(m_project.session().name));
}

void MainWindow::newSession()
{
    m_view->commitEdits();
    if (m_pending) commitEdit();
    stopPlayback();
    m_undo.clear();
    m_redo.clear();
    // Wrap current live data into a session (handles new projects with no sessions yet,
    // preventing imported sources from being lost when cleared below).
    m_project.ensureSession();
    m_project.sessions[m_project.currentSession].sources = m_project.sources;
    m_project.sessions[m_project.currentSession].timeline = m_project.timeline;
    m_project.sessions[m_project.currentSession].folders = m_project.folders;
    // Create new empty session
    Session s;
    s.id = QStringLiteral("session_") + QUuid::createUuid().toString(QUuid::Id128).left(10);
    s.name = L("Session %1", "세션 %1").arg(m_project.sessions.size() + 1);
    s.timeline.name = s.name;
    m_project.sessions.append(s);
    switchToSession(static_cast<int>(m_project.sessions.size()) - 1);
    setDirty(true);
}
