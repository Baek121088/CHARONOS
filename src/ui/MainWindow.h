#pragma once

#include "analysis/AnalysisFilter.h"
#include "media/AudioEngine.h"
#include "media/AudioMix.h"
#include "media/MediaLibrary.h"
#include "model/NoteClips.h"
#include "model/Project.h"
#include "model/Sequence.h"
#include "model/TimelineModel.h"
#include "ui/Viewport.h"
#include "ui/GridOverlay.h"
#include "ui/FrameNotesPanel.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QJsonValue>
#include <QMainWindow>
#include <QMap>
#include <QTimer>
#include <QPointer>

#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

class ConsoleDock;
class QDockWidget;
class ClipBar;
class QLabel;
class QListWidget;
class QSlider;
class QShortcut;
class QMenu;
class QWidget;
class QPlainTextEdit;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class Viewport3DPanel;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;
class QThread;
class ABDelegate;
class StrokePanel;
class PenSettingsPanel;
class LayerRowDelegate;
class AnimFrameDelegate;
class Timeline;
class TimelineEditor;
class MotionGraph;
class McpServer;
class Open3DServer;
class MayaPlayblastBridge;
namespace charonos::plugins { class PluginHost; }
class CompareBar;
class UpdateChecker;
struct TimelineClip;

// Item data roles in the project tree / clip list. RoleId and RoleKind must stay Qt::UserRole
// and Qt::UserRole + 1: the timeline editor reads them from tree drags.
enum TreeRole { RoleId = Qt::UserRole, RoleKind, RoleFolder, RoleClip, RoleSessionIndex };

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    QWidget* pluginManagerPopup() const { return m_pluginPopup; }
    charonos::plugins::PluginHost* pluginHost() const { return m_plugins; }
    bool isTimelinePluginEnabled() const { return m_timelinePluginEnabled; }
    bool isTrackingPluginEnabled() const { return m_trackingPluginEnabled; }
    bool isViewport3dPluginEnabled() const { return m_viewport3dPluginEnabled; }
    bool isMayaPluginEnabled() const { return m_mayaPluginEnabled; }
    Viewport3DPanel* viewport3d() const { return m_viewport3d; }
    bool isViewport3dActive() const;
    void setViewport3dActive(bool active);
    MayaPlayblastBridge* mayaBridge() const { return m_mayaBridge; }
    bool isMayaReceiveEnabled() const;
    void setMayaReceiveEnabled(bool on, bool persist = true);

    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    void openPaths(const QStringList& paths);
    // A 3D file from outside (Maya's Send to CHARONOS / --open-3d): turns the 3D viewport plugin on
    // when it is off, opens the file there and brings the window forward.
    void openModel3DPath(const QString& path);

    // AI tool calls from the built-in MCP server (Tools > AI Assistant (MCP)). Runs on the UI thread.
    QJsonValue runTool(const QString& name, const QJsonObject& args, QString* error);

    // Headless CHARONOS MCP on stdin/stdout (`CHARONOS.exe --mcp-stdio`). Runs on the UI thread.
    bool startMcpStdio();

protected:
    void closeEvent(QCloseEvent* e) override;
    bool eventFilter(QObject* obj, QEvent* event) override;
    void changeEvent(QEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    // Windows: paints the 1 px full-screen border (Item #30) in the viewer colour.
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    friend class FeatureRegression;
    static constexpr int kLayoutVersion = 100;  // QMainWindow::saveState() version for 1.0 layouts
    // Where the playhead is: which clip and which of its frames.
    struct Loc {
        const Sequence::Segment* segment = nullptr;
        Source* source = nullptr;
        FrameServer* server = nullptr;
        int64_t local = 0;     // A's frame (held on its last frame past the end)
        int64_t rawLocal = 0;  // playhead position within the segment
        explicit operator bool() const { return source && server; }
    };

    // ---- UI construction
    void buildMenus();
    // A menu command with a rebindable shortcut (listed in HotKey Manager and Help > Shortcuts).
    QAction* addCommand(QMenu* menu, const QString& text, const QKeySequence& key, std::function<void()> slot);
    QWidget* buildProjectPanel();
    QWidget* buildTimelinePanel();
    QWidget* buildToolStrip();
    QWidget* buildBottomBar();
    QWidget* panelHeader(const QString& title, QWidget* panel, QLabel** titleLabel = nullptr);
    QToolButton* iconButton(const QString& icon, const QString& tip, int box = 28, int iconPx = 18);
    void updateResolutionMenu(const QSize& sourceSize);
    void setPlaybackResolution(int height);
    QSize currentSourceMediaSize();  // original dimensions from media metadata, not the viewport
    void showToast(const QString& text, int ms = 2400);

    // ---- media / project
    void importDialog();
    void importFolderDialog();
    void addFolder();
    bool createCanvas(QString name, QSize size, int count, double fps, QColor bg = Qt::white);
    void newCanvasDialog();
    // 2D animation: import a still image as an image annotation on the current frame/layer.
    void importImage();
    void insertImageFile(const QString& path);
    // True when the file actually decodes as a raster image (content check, not just the suffix).
    static bool isSupportedImage(const QString& path);
    static QStringList imageNameFilters();
    bool isCanvasSolo() const;  // soloed source is a Canvas (2D animation mode)
    void confirmImageInsert();  // Enter / Return: finish an uncommitted image placement
    bool cancelImageInsert();   // Escape: remove the image that was just inserted
    void scrubRelative(int frames);
    void runConsoleCommand(const QString& command);
    QStringList importPaths(const QStringList& paths, bool toTimeline = true);  // the new source ids
    QString registerModel3DSource(const QString& path);
    void openModel3DSource(const QString& sourceId);
    Source* ensureActive3DSource();
    void sync3DTimelineRange();
    bool addSource(MediaRef ref, double fps, bool toTimeline);
    bool openServerFor(Source& s);
    void removeSource(const QString& id);
    void openProjectDialog();
    bool loadProject(const QString& path);
    bool saveProject(bool saveAs);
    bool maybeSave();
    void newProject();
    void showNewProjectDialog(bool animation);
    void showSettingsDialog();
    void exportDialog();
    void exportCurrentFrame();

    // ---- view / navigation
    void setSolo(const QString& sourceId);  // empty = timeline
    void rebuildSequence();
    Sequence timelineSequence() const;      // the project timeline with trims, regardless of solo view
    static std::pair<int64_t, int64_t> segmentRange(const Sequence::Segment& s);
    QVector<qint64> annotatedGlobals() const;

    // ---- timeline editor (Window > Timeline)
    void buildTimelineEditor();
    void buildAnimPanel();        // Easy 2D Animation frame list panel
    void refreshAnimPanel();      // rebuild frame list from current canvas (keeps the selection)
    int initialAnimHeight() const;  // workspace-fitted initial height for the bottom strip
    void updateAnimThumbs(int frame);  // targeted: re-render one frame and its inherited run
    void addAnimFrame();          // + Add Frame: extends the exposure, creates no explicit key
    void onFramesReordered(int from, int to);  // drag & drop: one atomic animation-model edit
    void buildLayerPanel();       // Universal Layer Panel (all modes)
    void refreshLayerPanel();     // rebuild layer list
    void syncLayerOrderFromList();// mirror a drag-and-drop reorder back into Session::layers
    void toggleLayerVisible(const QString& id);
    void toggleLayerLocked(const QString& id);
    void invalidateLayerThumbs(); // drop the per-layer thumbnail cache
    // Layer stack helpers. All of them work on the active session's stack; when no session exists
    // yet (legacy project) they operate on a lazily created default layer.
    Session& layerSession();                 // active session, creating one if needed
    QString activeLayerId() const;           // layer new drawings go to
    void setActiveLayer(const QString& id);  // select + raise it in the stack
    QStringList layerStackIds() const;       // top-first layer ids of the active session
    // Annotations of `frame` that belong to `layerId` (empty = every layer), with layer opacity
    // folded into Annotation::opacity and hidden layers skipped. `respectLock` marks the
    // annotations of a locked layer as locked so the viewport refuses to edit them.
    void collectLayerAnnotations(const Source& src, int frame, const QString& layerId,
                                 QVector<Annotation>& out, bool respectLock = false,
                                 bool explicitOnly = false);
    bool activeLayerLocked() const;
    // Frame preview used by the animation strip (and the + Add Frame tile when addTile is true).
    QImage renderFrameThumb(const Source& src, int frame, const QSize& size, bool addTile);
    void buildTimelineMenu();
    void refreshTimelineEditor(bool force = false);
    void applyWaveform(QVector<float> peaks);
    // Applies `fn` to a copy of the timeline; when it changed anything the change becomes one undo step.
    bool editTimeline(const std::function<bool(TimelineDoc&)>& fn, const QString& what = QString());
    bool commitTimeline(TimelineDoc next, const QString& what, const QStringList& select = {});
    void applyTimeline(const TimelineDoc& doc);
    tl::LengthFn lengthFn() const;
    tl::OnlineFn onlineFn() const;
    int64_t sourceLength(const QString& id) const;
    QVector<TimelineClip> clipsFor(const QStringList& sourceIds) const;  // video + linked sound
    void appendToTimeline(const QStringList& sourceIds);
    void insertSources(const QStringList& sourceIds, int index);
    void dropSources(const QStringList& sourceIds, int videoTrack, int64_t frame);
    void linkLegacyAudio();
    void removeClip(const QString& uid);
    void splitClip(const QString& uid, int64_t global);
    void splitAtPlayhead();
    void trimClip(const QString& uid, int in, int out);
    void moveClip(const QString& uid, int index);
    void showClipMenu(const QString& uid, int64_t frame, QPoint global);
    void showTrackMenu(int kind, int track, QPoint global);
    void showClipProperties(const QString& uid);
    void setTrackState(int kind, int track, const TrackState& state);
    QStringList videoClipOrder() const;  // video clips in timeline order (Sources list rows)
    QImage thumbnailFor(const QString& sourceId, qint64 frame);
    QSize canvasSize() const;
    QRectF placementFor(const TimelineClip& c, QSize media, QSize canvas) const;
    struct PlacedLayer {
        const TimelineClip* clip = nullptr;
        int64_t local = 0;
        QRectF rect;
        FrameServer* server = nullptr;
    };
    // Visible video clips at a frame, bottom first, minus whatever an opaque full-frame clip hides.
    QVector<PlacedLayer> visibleLayers(int64_t global) const;
    void updateLayers(const Loc& loc);
    bool layersReady(int64_t global);
    void showGap(int64_t global);
    void timelineTick();
    void jumpEditPoint(int direction);
    void markClip();
    void shuttle(int direction);
    // ---- annotation clips (annotation lanes of the timeline)
    bool editNoteClips(const QString& sourceId, const std::function<bool(Source&, int length)>& fn, const QString& what);
    void showNoteMenu(const QString& sourceId, const QString& key, int64_t frame, QPoint global);
    void selectNoteClip(const QString& sourceId, const QString& key);
    QHash<QString, int> noteLanes(const Source& s);
    // ---- timeline sound
    void invalidateMix();
    std::shared_ptr<const AudioMix> timelineMix();
    void computePeaks(const QString& sourceId);
    bool timelineAudio() const;  // the timeline view plays its own mix (not a single source's sound)
    // ---- analysis filters (Filter menu)
    void buildFilterMenu();
    void setFilterMode(AnalysisFilter::Mode mode);
    void showFilterSettings();
    void refreshFilter();
    void requestPlate(const QString& sourceId);
    double effectiveThreshold();

    // ---- analysis grids (Grid menu, right of Video; Settings > Grid Settings)
    void buildGridMenu();
    void gridSettingsDialog();
    void persistGrid();

    // ---- window menu / layout
    void buildWindowMenu();
    void setPanelVisible(QWidget* panel, bool visible);
    void resetLayout();
    void restoreLayout();
    void saveLayout();
    void setViewerOnly(bool on, bool announce = true);  // announce: the "View mode" toast
    void toggleFullscreenMode();
    // Debounced "the window has stopped resizing, draw the viewer once" pair used by fullscreen.
    void settleViewerAfterStateChange();
    void finishViewerStateChange();
    void setAlwaysOnTop(bool on);

    // ---- sessions
    void switchToSession(int index, bool saveCurrent = true);  // swap project data, reset solo, refresh all views
    void newSession();               // create an empty session and switch to it

    // ---- animator tools
    void buildNotesPanel();
    // 1.2.9 Adjustments (fx) dock: edits the selected video clip (or the one under the playhead)
    // without a dialog; amount keys go to the playhead's source frame. Edits show at once and
    // become one undo step after a short pause (flushFxEdit commits early).
    void buildFxPanel();
    void refreshFxPanel();
    void flushFxEdit();
    // Source fx (stage 4): one undo step from `before` to `after`; applySourceFx just shows it.
    void commitSourceFx(const QString& sourceId, const AdjustStack& before, const AdjustStack& after, const QString& what);
    void applySourceFx(const QString& sourceId, const AdjustStack& stack);
    // The fx actions (add, bypass, presets, copy / paste, remove) for clips or for one source;
    // `prefix` names them for tests ("ClipFx", "SourceFx").
    void fillFxMenu(class QMenu* menu, const QStringList& clipUids, const QString& sourceId, const QString& prefix);
    void buildFxTopMenu(class QMenu* menu);
    QString fxTargetClip() const;
    QString fxTargetSource() const;
    // What a picture gets: its source's fx, then its clip's (none = the source alone), at a source frame.
    AdjustStack fxAt(const TimelineClip* clip, const QString& sourceId, int64_t local) const;
    void refreshNotes();
    void syncNoteEditor();
    void commitNoteEditor();
    void setNote(const QString& sourceId, int frame, const QString& text);  // keeps the note's title
    void setNote(const QString& sourceId, int frame, const QString& title, const QString& text);
    QVector<FrameNoteEntry> noteEntries() const;
    void openNoteWindow(const QString& sourceId, int frame);  // Item #33: "Details"
    void viewCurrentFrameNote();
    // Item #34: the note window also edits; it is where notes are written while the main
    // window is in full screen / view mode (the docks are hidden there).
    void ensureNoteWindow();
    void editNoteInWindow(const QString& sourceId, int frame);
    void writeCurrentFrameNote(bool focusTitle);  // Ctrl+Shift+N: the dock, or the window in full screen
    bool notesDockUsable() const;
    void toggleNoteTask(const QString& sourceId, int frame, int index);
    void exportNotes();
    void goToNote(const QString& sourceId, int frame);
    void buildMotionGraph();
    void refreshMotionGraph();
    void playOnNs(int n);
    void setFlip(bool on);
    void updateHud();
    void populateOnionMenu();
    void reloadMedia();

    // ---- help
    void showShortcuts();
    void openUserGuide();
    Loc locate(int64_t global);
    void goToFrame(int64_t global);
    void step(int delta);
    void togglePlay(bool stepped = false);
    void stopPlayback();
    void onPlayTick();
    void onFrameReady(const QString& id, qint64 index);
    std::pair<int64_t, int64_t> playRange() const;
    double viewFps() const;
    void setViewFps(double fps);
    bool loopEnabled() const;

    // ---- compare
    void setCompareMode(CompareMode mode);
    void setCompareSource(const QString& id);
    // Item #41 (9)(10): fill a compare slot (1 = B, 2 = C, 3 = D) / the "+" menu of an empty pane.
    void setCompareSlotSource(int slot, const QString& id);
    void showCompareAddMenu(int slot, const QPoint& globalPos);
    void setCompareByTime(bool byTime);
    void setCompareOffset(int frames);
    void refreshCompareBar();
    // B's clock (container seconds) at the start of A's clip-local frame, for sound and export.
    double compareClockFor(int64_t aFrame) const;
    void swapCompare();
    void chooseA(const QString& id);
    void chooseB(const QString& id);
    ABDelegate* makeABDelegate(QObject* parent);

    // ---- audio
    struct AudioTarget {
        std::shared_ptr<AudioClip> clip;
        QString id;
        double videoSec = 0;
        double speed = 1;
    };
    void startAudioDecode(const Source& s);
    AudioTarget audioTarget();
    bool compareAudioFromB() const;
    bool compareAudioBoth() const;
    // Both: A and B heard together, aligned on A's clock (A is the master), each at -3 dB.
    std::shared_ptr<const AudioMix> compareBothMix();
    void syncAudio(bool force);
    void scrubSound();
    void playPendingScrubSound();
    bool audioDrives();
    void countShownFrame();
    void refreshWaveform();
    void setVolume(double v);
    void setMuted(bool muted);

    // ---- context menus
    void addSourceActions(QMenu& menu, const QString& id, int timelineRow, const QString& clipUid = QString());
    void showViewportMenu(QPoint global, QString noteId, QString trackId);
    void showTimelineMenu(int64_t frame, QPoint global);
    void refreshShortcutHints(QMenu& menu);
    void openStrokePanel(QPoint global);
    void openPenSettings(QPoint global);
    void applyPenSettings(const PenSettings& settings);
    void updateCompareFrame(bool playing);
    double compareFps() const;
    int64_t compareFrameFor(int64_t aFrame) const;
    int64_t compareSpan() const;  // B's length in A frames
    double compareTimeFor(int64_t aFrame) const;  // B container time matching A's frame
    const MediaInfo* currentInfo() const;

    // ---- annotations
    void refreshAnnotations();
    void refreshMarks();
    void jumpReviewKey(int direction);
    void loopReviewRange(int64_t frame);
    QVector<qint64> playbackBookmarks() const;
    int64_t steppedFrameFor(int64_t position) const;
    struct Edit;
    void beginEdit(const QString& sourceId, int frame);
    void commitEdit();
    void commitLayerEdit(const QVector<Layer>& before, const QVector<Layer>& after,
                         const QString& activeBefore, const QString& activeAfter, bool refreshPanel = true);
    void remapLayerId(const QString& from, const QString& to);  // all live + session annotation stores
    void applyEdit(const Edit& e, bool forward);
    void undo();
    void redo();
    void clearCurrentFrame();
    void clearAllInClip();
    void deleteAnimFrame();  // Delete in the Easy 2D Animation panel removes the selected frame
    // Eraser: Object removes whole annotations, Pixel cuts strokes point by point (pixel-level).
    enum class EraserMode { Object, Pixel };
    EraserMode eraserMode() const { return m_eraserMode; }
    void setEraserMode(EraserMode mode, bool persist = true);
    void erasePixelsAt(const QPointF& mediaPoint, double radius);
    // `layerId` is only passed by the MCP tools; the canvas always uses the active layer.
    void onAnnotationCreated(Annotation a, const QString& layerId = QString());
    void onEraseAt(QPointF mediaPoint, double radius);
    void onAnnotationsEdited(QVector<Annotation> modified);
    void removeAnnotations(QStringList ids);
    bool editShownKey(const std::function<void(AnnotationList&)>& fn, bool commit = true);
    const Annotation* firstSelected();
    // Where note edits go: A at the current frame, or B (side-by-side / top-bottom) at the frame B shows.
    struct EditTarget {
        Source* source = nullptr;
        int frame = 0;
        QSizeF size;
        FrameServer* server = nullptr;
        int64_t frameCount = 0;
        bool isB = false;
        explicit operator bool() const { return source != nullptr; }
    };
    EditTarget editTarget();
    // First A frame (clip-local) whose B picture is B frame bFrame, or -1.
    int64_t compareALocalFor(int64_t bFrame) const;
    bool applyToSelection(const std::function<void(Annotation&)>& fn);
    void copySelection();
    void pasteClipboard();
    void deleteContextual();
    // Item #41 (11): Delete acts on what was picked last: the viewer's selection, a source in the
    // project panel (which never takes keyboard focus) or a note in the notes list.
    enum class DeleteContext { View, Sources, Notes };
    DeleteContext m_deleteContext = DeleteContext::View;
    QString m_deleteNoteSource;  // the note card last clicked in the notes dock
    int m_deleteNoteFrame = -1;
    bool deleteSelectedSources();
    bool deleteListedNote();
    bool timelineHasFocus() const;
    void setOnion(bool on);
    void joinSelectionToTrack(bool detach = false);

    // ---- tracking
    void beginTrackEdit(Source& s, const QString& trackId);
    void placeTrack(QPointF normalized);
    void moveTrack(QString id, QPointF normalized);
    void deleteTrack(const QString& id);
    void startTracking(int direction);
    void pollTracking();
    void buildTrackingManager();
    void refreshTrackingManager();
    void initPluginHost();
    void syncOfficialPlugins(bool userToggled = false);
    void showPluginManager();
    void toggleBookmark();
    void jumpBookmark(int direction);
    void setLoopIn();
    void setLoopOut();
    void clearLoop();
    // In / Out and loop on/off: of the timeline, or of the one source being viewed (solo).
    struct LoopState {
        bool on = false;
        int64_t in = 0, out = 0;
        bool operator==(const LoopState&) const = default;
    };
    LoopState loopState() const { return loopStateOf(m_soloId); }
    LoopState loopStateOf(const QString& soloId) const;             // soloId empty = the timeline's
    void setLoopState(const LoopState& s, const QString& soloId);  // no undo step
    void commitLoop(const LoopState& next) { commitLoopOf(next, m_soloId); }  // one undo step
    void commitLoopOf(const LoopState& next, const QString& soloId);
    void toggleLoop();
    void setTool(Tool tool);
    void setColor(const QColor& color);
    void setBrushSize(double size);

    // ---- panels / status
    void refreshProjectTree();
    void refreshClipList();
    void refreshProperties();
    // Rebuild every dock/panel from the current project. Called after the whole project is
    // replaced (new project / open) so no panel keeps the previous project's rows.
    void refreshAllPanels();
    void setDirty(bool dirty);
    void updateTitle();
    void updateReadout();
    void updateLoopUi();
    void changeCacheBudget();
    static qint64 totalPhysicalMemory();
    // ---- memory (adaptive cache, release while minimized / in the background)
    void checkMemory();
    void releaseForBackground();
    void resumeFromBackground();
    // ---- phone / tablet layout
    void updateResponsiveLayout();
    void fitTransportBar();  // hides optional transport controls that do not fit the bar
    QList<QWidget*> m_transportCollapse;  // optional transport controls, first to give way first
    void autosaveForBackground();

    MediaLibrary m_media;
    mutable QHash<QString, std::shared_ptr<const MediaInfo>> m_timingInfo;
    Project m_project;
    // 1.1 timeline
    bool m_editorStale = true;
    std::shared_ptr<const AudioMix> m_mix;
    std::map<QString, QVector<float>> m_peaks;  // per source: TimelineEditor::kPeakBins per frame
    int m_shuttle = 0;                           // J / L speed (negative = reverse)
    QElapsedTimer m_shuttleClock;
    double m_shuttlePos = 0;
    QTimer m_shuttleTimer;
    QString m_layersKey;                         // what the viewer's layers show (skip identical updates)
    QHash<QString, QHash<QString, int>> m_laneCache;  // source -> object -> display lane
    quint64 m_annotationRev = 0;
    QHash<QString, quint64> m_laneRev;
    // analysis filters
    AnalysisFilter m_filter;
    QHash<QString, double> m_otsu;               // automatic threshold per source
    QHash<QString, FrameCache::Ptr> m_plates;    // background plates (moving silhouette)
    QSet<QString> m_platePending;
    std::vector<QThread*> m_plateThreads;
    QSet<QString> m_layerSources;                // sources drawn as layers right now
    QVector<int64_t> m_layerExtra;               // frames of A's source shown on another track
    QMap<int, QAction*> m_filterActions;
    QString m_projectPath;
    bool m_dirty = false;

    QString m_soloId;
    Sequence m_seq;
    bool m_soloLoop = false;
    int64_t m_soloIn = 0, m_soloOut = 0;

    CompareMode m_compareMode = CompareMode::Off;
    CompareMode m_lastCompareMode = CompareMode::SideBySide;  // what the Compare button opens
    Source m_compareSource;  // temporary source: holds compare-canvas annotations in compare mode
    int m_compareOffset = 0;  // B frames added to B's matching frame (+ = B runs ahead)
    CompareBar* m_compareBar = nullptr;
    QString m_compareId;
    QString m_compareExtra[2];  // Item #41 (10): C and D of the Grid layout
    bool m_compareAutoSolo = false;
    bool m_compareByTime = true;  // B follows A by seconds (its own fps), not by frame number  // compare switched the view from the timeline to clip A

    // widgets
    Viewport* m_view = nullptr;
    Timeline* m_timeline = nullptr;
    ClipBar* m_clipBar = nullptr;
    QWidget* m_projectPanel = nullptr;
    QWidget* m_timelinePanel = nullptr;
    QWidget* m_toolStrip = nullptr;
    QTreeWidget* m_tree = nullptr;
    QListWidget* m_clipList = nullptr;
    QTabWidget* m_tabs = nullptr;
    QLabel* m_timelineTitle = nullptr;
    QWidget* m_props = nullptr;
    QToolButton* m_playBtn = nullptr;
    QToolButton* m_loopBtn = nullptr;
    QToolButton* m_swatch = nullptr;
    QToolButton* m_compareBtn = nullptr;
    QToolButton* m_zoomBtn = nullptr;
    QToolButton* m_resBtn = nullptr;
    QMenu* m_resMenu = nullptr;
    int m_playbackHeight = 0;  // 0 = original/source resolution
    QString m_sourceResolutionLabel = QStringLiteral("Unknown");
    QToolButton* m_fullscreenBtn = nullptr;
    QToolButton* m_viewModeBtn = nullptr;
    QToolButton* m_topmostBtn = nullptr;
    QToolButton* m_onionBtn = nullptr;
    QMenu* m_onionMenu = nullptr;
    StrokePanel* m_strokePanel = nullptr;
    PenSettingsPanel* m_penPanel = nullptr;
    PenSettings m_penSettings;
    QLabel* m_readout = nullptr;
    QLabel* m_toast = nullptr;
    QTimer m_toastTimer;
    QMap<Tool, QToolButton*> m_toolButtons;
    ConsoleDock* m_console = nullptr;
    QMap<QString, QAction*> m_hotkeys;
    QToolButton* m_penButton = nullptr;
    Tool m_penStyle = Tool::Pencil;
    bool m_endlessScrubbing = true;
    QAction* m_gridAction = nullptr;
    QAction* m_onionAction = nullptr;  // Video > Onion Skin (checkable)
    QAction* m_splitAction = nullptr;  // Edit > Split Clips at Playhead, reused by the timeline menus
    std::unique_ptr<GridOverlay> m_grid;  // analysis grids (Grid menu)
    QAction* m_realtimeAction = nullptr;

    QColor m_color{ 0xe5, 0x48, 0x3e };
    double m_brushSize = 3.0;
    double m_brushOpacity = 1.0;
    double m_textSize = 36.0;
    bool m_continueDrawing = false;
    bool m_drawingMode = false; // when enabled, annotations show only on explicitly drawn frames
    AnnotationList m_clipboard;
    std::optional<AdjustStack> m_fxClipboard;  // Copy / Paste Adjustments (clip menu)

    // Onion skin (like 2D animation packages): annotation ghosts by key or by frame distance,
    // video ghosts before / after with a step, tint colours and a falloff from the nearest ghost.
    bool m_onion = false;
    int m_onionMode = 0;  // 0 = keys, 1 = frames
    int m_onionBefore = 2;
    int m_onionAfter = 1;
    int m_onionVideoBefore = 0;
    int m_onionVideoAfter = 0;
    int m_onionStep = 1;
    double m_onionOpacity = 0.45;  // nearest ghost
    bool m_onionTint = true;
    bool m_onionWhilePlaying = false;
    QColor m_onionBeforeColor{ 0xe0, 0x6c, 0x5a };
    QColor m_onionAfterColor{ 0x5a, 0xb0, 0x7a };
    QVector<int64_t> m_onionVideoFrames;  // source frames ghosted on A (decoded on purpose)
    int m_stepEvery = 0;                  // stepped playback: 0 = bookmarks, N = every Nth frame

    // Window menu, docks, animator panels
    TimelineEditor* m_editor = nullptr;
    QDockWidget* m_editorDock = nullptr;

    // Easy 2D Animation: frame list panel (right sidebar = vertical, bottom = horizontal strip)
    QDockWidget* m_animDock = nullptr;
    QListWidget* m_animList = nullptr;
    bool m_animHeightApplied = false;  // one-shot: initial Easy 2D Animation height
    bool m_animInitialSized = false;   // one-shot: initial Easy 2D Animation width/height
    QString m_justInsertedImageId;     // Escape cancels a freshly inserted image

    // Universal Layer Panel (all modes)
    QDockWidget* m_layerDock = nullptr;
    QListWidget* m_layerList = nullptr;
    QSlider* m_layerOpacity = nullptr;      // opacity of the selected layer, 0-100
    QLabel* m_layerOpacityLabel = nullptr;  // "100%" readout next to the slider
    // Photoshop-style rows are painted by LayerRowDelegate; this is the id of the layer the
    // user last clicked in the panel (kept separate from the session so it survives a refresh).
    QString m_layerFocusId;
    // Cache of per-layer thumbnails for the current frame: layer id -> image. Invalidated by
    // content/frame/visibility/opacity/order changes (see invalidateLayerThumbs()).
    QHash<QString, QImage> m_layerThumbCache;
    qint64 m_layerThumbFrame = -1;
    QString m_layerThumbSource;
    QVector<float> m_wave;
    QDockWidget* m_notesDock = nullptr;
    QDockWidget* m_fxDock = nullptr;
    class AdjustEditor* m_fxEditor = nullptr;
    QLabel* m_fxLabel = nullptr;
    QString m_fxClipUid;
    QString m_fxSourceId;                       // the dock edits this source's own fx (else the clip's)
    class QComboBox* m_fxTargetBox = nullptr;   // Clip / Source
    QTimer* m_fxCommitTimer = nullptr;
    std::optional<TimelineDoc> m_fxBefore;  // timeline before the dock's pending edit
    std::optional<AdjustStack> m_fxSourceBefore;  // the source's stack before the dock's pending edit
    FrameNotesPanel* m_notesPanel = nullptr;  // Item #31: Markdown editor + note cards
    FrameNotesList* m_notesList = nullptr;
    MarkdownNoteEdit* m_noteEdit = nullptr;
    QLineEdit* m_noteTitle = nullptr;
    FrameNoteWindow* m_noteWindow = nullptr;
    QLabel* m_noteLabel = nullptr;
    bool m_syncingNote = false;
    QString m_noteSource;   // what the note editor is showing
    int m_noteFrame = -1;
    bool m_noteDirty = false;
    QString m_graphSignature;
    QDockWidget* m_graphDock = nullptr;
    MotionGraph* m_graph = nullptr;
    QSplitter* m_leftSplit = nullptr;
    QSplitter* m_mainSplit = nullptr;
    QWidget* m_bottomBar = nullptr;
    QByteArray m_defaultState;
    bool m_viewerOnly = false;
    bool m_fullscreenWasViewerOnly = false;
    bool m_fullscreenWasMaximized = false;
    // Borderless fullscreen (Win32 SetWindowLongPtr + SetWindowPos): avoids showFullScreen(),
    // which changes the window state and recreates the DXGI swap chain — a display signal loss
    // (monitor briefly turns off) at QHD+ on some GPU/driver/monitor combinations.
    bool m_borderlessFullscreen = false;
    QRect m_savedFrame;  // native window rect before full screen (physical pixels, Windows only)
    qintptr m_savedStyle = 0;  // Win32 GWL_STYLE (Windows only)
    // True while the window is settling into / out of fullscreen; the viewer is frozen and repainted
    // once by m_viewSettleTimer (see toggleFullscreenMode).
    bool m_viewChangingState = false;
    QTimer m_viewSettleTimer;
    bool m_alwaysOnTop = false;
    QByteArray m_beforeViewerOnly;
    QMap<QString, bool> m_panelsBeforeViewerOnly;
    QAction* m_flipAction = nullptr;
    QAction* m_hudAction = nullptr;
    QAction* m_hwAction = nullptr;
    QAction* m_mcpAction = nullptr;
    McpServer* m_mcp = nullptr;
    Open3DServer* m_open3d = nullptr;
    charonos::plugins::PluginHost* m_plugins = nullptr;
    QMenu* m_timelineMenu = nullptr;
    QMenu* m_trackMenu = nullptr;
    QMenu* m_mayaMenu = nullptr;
    QAction* m_timelineWindowAction = nullptr;
    QAction* m_trackingWindowAction = nullptr;
    QAction* m_viewport3dWindowAction = nullptr;
    QAction* m_trackerToolAction = nullptr;
    bool m_timelinePluginEnabled = false;
    bool m_trackingPluginEnabled = false;
    bool m_viewport3dPluginEnabled = false;
    bool m_mayaPluginEnabled = false;
    QStackedWidget* m_viewerStack = nullptr;
    Viewport3DPanel* m_viewport3d = nullptr;
    QString m_activeModel3dId;
    int m_current3dFrame = 0;
    int m_total3dFrames = 240;

    QString m_selectedTrackId;
    QDockWidget* m_trackingManager = nullptr;
    QPointer<QWidget> m_pluginPopup;

    QTreeWidget* m_trackTree = nullptr;
    QLabel* m_trackSourceLabel = nullptr;
    QAction* m_showTracksAction = nullptr;
    bool m_trailTail = true;     // show only the recent past of the path
    double m_trailSeconds = 5.0;
    int trailFrames() const { return m_trailTail ? std::max(1, int(std::round(m_trailSeconds * viewFps()))) : 0; }
    bool m_trackNumbers = false;
    struct TrackJob {
        QString sourceId, trackId;
        std::mutex mutex;
        std::vector<std::pair<int, QPointF>> results;
        std::atomic<bool> cancel{ false };
        std::atomic<bool> done{ false };
        int lostAt = -1;
        int total = 0;
        int processed = 0;
        QString error;
    };
    std::shared_ptr<TrackJob> m_trackJob;
    QThread* m_trackThread = nullptr;
    QTimer m_trackPoll;

    AudioEngine m_audio;
    std::map<QString, std::shared_ptr<AudioClip>> m_audioClips;
    std::vector<QThread*> m_audioThreads;
    std::shared_ptr<std::atomic<bool>> m_audioCancel = std::make_shared<std::atomic<bool>>(false);  // closing
    QString m_audioPlayingId;
    bool m_scrubAudio = true;
    bool m_scrubSoundPending = false;
    int m_audioOffsetMs = 0;  // + = picture later (compensates audio output latency)
    enum class CompareAudio { Auto, A, B, Both };
    CompareAudio m_compareAudio = CompareAudio::Auto;  // Auto: A if it has sound, else B
    bool m_muted = false;
    double m_volume = 0.8;
    QToolButton* m_muteBtn = nullptr;
    QSlider* m_volumeSlider = nullptr;

    int64_t m_current = 0;
    QString m_shownKey;
    QString m_lastSourceId;
    bool m_fillingClipList = false;
    QString m_shownCompareKey;

    bool m_playing = false;
    bool m_realtime = false;
    bool m_stepped = false;
    int64_t m_steppedPosition = 0;
    QVector<qint64> m_steppedFrames;
    QVector<ReviewRange> m_reviewRanges;
    QVector<qint64> m_reviewKeys;
    QTimer m_playTimer;
    QElapsedTimer m_clock;
    qint64 m_nextDueNs = 0;
    int m_statFrames = 0;
    QElapsedTimer m_statClock;
    double m_measuredFps = 0.0;
    QTimer m_cacheTimer;
    quint64 m_maskCacheRev = ~quint64(0);  // the cached-frames mask is rebuilt only when these change
    quint64 m_seqRev = 0, m_maskSeqRev = ~quint64(0);
    QTimer m_memoryTimer;
    QTimer m_backgroundTimer;
    bool m_adaptiveMemory = true;
    bool m_trimInBackground = true;
    bool m_memoryPressure = false;
    bool m_releasedForBackground = false;
    UpdateChecker* m_updates = nullptr;
    MayaPlayblastBridge* m_mayaBridge = nullptr;
    QAction* m_mayaReceiveAction = nullptr;
    void syncMayaReceiveUi(bool on);
    void handleMayaPlayblastReceived(const QString& path, const QString& name, const QString& source);
    QList<QMenu*> m_topMenus;  // menu bar order (folded into one menu on a phone)
    QMenu* m_compactMenu = nullptr;
    bool m_compactUi = false;
    QWidget* m_viewerColumn = nullptr;
    QWidget* m_rightPane = nullptr;

    struct Edit {
        QString sourceId;
        int frame = 0;
        std::optional<AnnotationList> before;
        std::optional<AnnotationList> after;
        bool isTrack = false;
        QString trackId;
        std::optional<Track> trackBefore;
        std::optional<Track> trackAfter;
        // Timeline edits keep the whole layout (clips, tracks).
        bool isTimeline = false;
        std::shared_ptr<TimelineDoc> docBefore;
        std::shared_ptr<TimelineDoc> docAfter;
        // Annotation clip edits keep the source's keys.
        bool isNoteClips = false;
        std::shared_ptr<std::map<int, AnnotationList>> keysBefore;
        std::shared_ptr<std::map<int, AnnotationList>> keysAfter;
        // Frame note edits
        bool isNote = false;
        std::optional<QString> noteBefore;
        std::optional<QString> noteAfter;
        QString noteTitleBefore, noteTitleAfter;  // Item #33
        // Layer-stack edits keep the whole stack and the active id so visibility is undoable.
        bool isLayer = false;
        std::shared_ptr<QVector<Layer>> layersBefore;
        std::shared_ptr<QVector<Layer>> layersAfter;
        QString activeBefore;
        QString activeAfter;
        // In / Out (loop) edits: of the timeline (loopSoloId empty) or of the source viewed solo.
        bool isLoop = false;
        QString loopSoloId;
        LoopState loopBefore, loopAfter;
        // A source's own fx (sourceId): its whole stack.
        bool isSourceFx = false;
        std::shared_ptr<AdjustStack> fxBefore;
        std::shared_ptr<AdjustStack> fxAfter;
    };
    QVector<Edit> m_undo;
    QVector<Edit> m_redo;
    std::optional<Edit> m_pending;
    bool m_eraseOpen = false;
    EraserMode m_eraserMode = EraserMode::Pixel;  // pixel-level erase is the default
};
