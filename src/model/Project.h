#pragma once

#include "Annotation.h"
#include "Track.h"
#include "ReviewRange.h"
#include "Adjust.h"

#include <QStringList>

#include <map>
#include <optional>

struct MediaRef {
    enum class Kind { None, Video, ImageSequence, Canvas, Model3D };
    Kind kind = Kind::None;
    QString path;        // video or 3D model file (absolute)
    QStringList frames;  // image sequence files (absolute)
    int width = 0;
    int height = 0;
    QString fileName;    // display name / relink hint
    QColor canvasColor = Qt::white;  // 2D animation canvas background

    bool isSequence() const { return kind == Kind::ImageSequence; }
    bool isModel3D() const { return kind == Kind::Model3D; }
    QString firstFile() const { return isSequence() ? frames.value(0) : path; }
    bool exists() const;
};

// One imported clip with its own annotations and bookmarks (keyed by the clip's own frame).
// Inheritance rule (same as the Electron app): a frame with an explicit entry shows exactly
// that list (an empty list breaks inheritance); otherwise the nearest earlier explicit entry.
struct Source {
    QString id;
    MediaRef media;
    QString folder;  // project bin, independent of timeline order
    double fps = 24.0;
    int frameCount = 0;  // cached from the decoder, informational
    std::map<int, AnnotationList> annotations;
    std::map<int, AnnotationList> bookmarks;
    std::map<int, QString> notes;  // review notes per source frame (Window > Frame Notes); Markdown
    std::map<int, QString> noteTitles;  // optional title of a note (Item #33); only frames that have a note
    QVector<Track> tracks;
    AdjustStack adjust;  // the source's own fx (1.2.9 stage 4): every clip of it, and the source on its own

    struct Entry {
        const Annotation* annotation;
        bool inherited;
    };
    QVector<Entry> renderable(int frame, bool explicitOnly = false) const;
    Annotation evaluated(Annotation a, int frame, bool inverse = false) const;
    std::optional<AnnotationList> explicitAt(int frame) const;
    void setExplicit(int frame, std::optional<AnnotationList> list);
    AnnotationList& editable(int frame, bool explicitOnly = false);  // materializes inherited annotations into this frame
    // Reorders the frames of this source. `order[j]` is the old frame index shown at new position j
    // and must be a permutation of 0..frameCount-1. The sparse annotation map is rebuilt by
    // re-diffing the *effective* content, so the rendered result is preserved exactly while the
    // map stays minimal (one explicit key per content change) instead of duplicating a list per
    // frame. Returns false when the order is not a valid permutation.
    bool reorderFrames(const QVector<int>& order);
    // Removes one frame and closes the gap: the frame sequence becomes 0..frameCount-2 with the
    // remaining frames' effective content shifted up. The sparse map is rebuilt by re-diffing, so
    // no explicit empty keys are invented and nothing is duplicated per frame.
    bool deleteFrame(int frame);
    static bool annotationsEqual(const AnnotationList& a, const AnnotationList& b);
    QVector<int> annotatedFrames() const;
    QVector<ReviewRange> reviewRanges(qint64 count) const;
    int keyAt(int frame) const;  // explicit frame whose annotations show at this frame, or -1
    Track* track(const QString& id);
    QVector<int> bookmarkFrames() const;
    QString displayName() const { return media.fileName; }
};

// How a video clip is composited over the tracks below it.
enum class BlendMode { Normal, Add, Screen, Multiply, Difference };

// One entry on the timeline: a source, optionally trimmed, on a video or audio track. The same
// source can appear more than once (e.g. after splitting); annotations stay on the source, so
// every instance shows them. Clips sit at explicit timeline frames, so gaps between them are kept.
struct TimelineClip {
    enum class Kind { Video, Audio };
    QString uid;
    QString sourceId;
    int in = 0;    // first source frame used
    int out = -1;  // last source frame used (inclusive); -1 = to the end of the source

    Kind kind = Kind::Video;
    int track = 0;         // V1 / A1 = 0
    qint64 start = -1;     // timeline frame showing `in`; -1 = right after the previous clip on the track (1.0 files)
    double sourceStart = -1, sourceEnd = -1;  // exact source seconds after a timeline edit; -1 resolves in/out
    bool enabled = true;
    QString link;          // uid of the linked partner (a video clip's sound, or the picture of a sound clip)
    QString name;          // label override (empty = source name)
    QColor color;          // label colour (invalid = automatic)
    // video compositing (relative to the timeline canvas)
    double opacity = 1.0;
    double scale = 1.0;
    double posX = 0.0, posY = 0.0;  // offset in canvas widths / heights
    BlendMode blend = BlendMode::Normal;
    AdjustStack adjust;    // 1.2.9: non-destructive picture adjustments (fx), see Adjust.h
    // sound
    double gainDb = 0.0;
    bool muted = false;
    int fadeIn = 0, fadeOut = 0;  // frames

    static QString newUid();
    static TimelineClip of(const QString& sourceId, Kind kind = Kind::Video)
    {
        TimelineClip c;
        c.uid = newUid();
        c.sourceId = sourceId;
        c.kind = kind;
        return c;
    }
    bool trimmed() const { return in > 0 || out >= 0; }
    bool isVideo() const { return kind == Kind::Video; }
    bool isAudio() const { return kind == Kind::Audio; }
    bool hasTransform() const { return scale != 1.0 || posX != 0.0 || posY != 0.0; }
    bool operator==(const TimelineClip&) const = default;
};

// Per-track switches. Video and annotation tracks: shown / hidden. Audio tracks: audible / muted.
struct TrackState {
    QString name;          // empty = "V1", "A2", "N1"...
    bool visible = true;
    bool locked = false;
    bool solo = false;     // audio
    double gainDb = 0.0;   // audio
    bool operator==(const TrackState&) const = default;
};

struct TimelineDoc {
    QString name = QStringLiteral("Session 1");
    QVector<TimelineClip> clips;  // video and audio clips, each at its own track and start frame
    double fps = 24.0;
    bool loopEnabled = false;
    int loopIn = 0;
    int loopOut = 0;
    QVector<TrackState> videoTracks{ TrackState{} };
    QVector<TrackState> audioTracks{ TrackState{} };
    QVector<TrackState> noteTracks{ TrackState{} };  // annotation lanes above the video tracks
    int width = 0, height = 0;  // canvas; 0 = the size of the first video clip
    bool linkAudioOnOpen = false;  // 1.0 file: create the sound clips once the media is open (not saved)

    // Video sources in timeline order (what builds before 1.1 play back to back).
    QStringList sourceIds() const;
    int indexOf(const QString& uid) const
    {
        for (int i = 0; i < clips.size(); ++i)
            if (clips[i].uid == uid) return i;
        return -1;
    }
    TimelineClip* clip(const QString& uid)
    {
        const int i = indexOf(uid);
        return i < 0 ? nullptr : &clips[i];
    }
    const TimelineClip* clip(const QString& uid) const
    {
        const int i = indexOf(uid);
        return i < 0 ? nullptr : &clips[i];
    }
    QVector<TrackState>& tracks(TimelineClip::Kind k) { return k == TimelineClip::Kind::Video ? videoTracks : audioTracks; }
    const QVector<TrackState>& tracks(TimelineClip::Kind k) const { return k == TimelineClip::Kind::Video ? videoTracks : audioTracks; }
    int videoClipCount() const
    {
        int n = 0;
        for (const TimelineClip& c : clips) n += c.isVideo();
        return n;
    }
    // The editable part (what undo restores): clips, tracks, canvas and timeline rate (not the loop).
    bool sameLayout(const TimelineDoc& o) const
    {
        return clips == o.clips && videoTracks == o.videoTracks && audioTracks == o.audioTracks &&
               noteTracks == o.noteTracks && width == o.width && height == o.height && fps == o.fps;
    }
    void takeLayout(const TimelineDoc& o)
    {
        clips = o.clips;
        videoTracks = o.videoTracks;
        audioTracks = o.audioTracks;
        noteTracks = o.noteTracks;
        width = o.width;
        height = o.height;
        fps = o.fps;
    }
};

// One editing session: its own sources, timeline and folders. Switching sessions swaps the
// Project's active sources/timeline (existing code keeps using m_project.timeline / .sources).
struct Session;

struct Layer {
    QString id;
    QString name;
    bool visible = true;
    bool locked = false;
    double opacity = 1.0;
};

// Layer-stack helpers shared by the model, the panels and the renderer. The stack is stored
// top-first (index 0 paints last / on top), matching the Layers panel order.
namespace layers {

QString defaultId();                 // stable id of the implicit default layer
Layer makeDefault();                 // "Layer 1", visible, unlocked, opaque
void ensure(Session& s);             // create the default layer if the stack is empty
bool visible(const Session& s, const QString& id);   // unknown id = visible (legacy)
bool locked(const Session& s, const QString& id);    // unknown id = unlocked
double opacity(const Session& s, const QString& id); // unknown id = opaque
// First visible layer, optionally skipping one; empty when every layer is hidden.
QString firstVisibleId(const Session& s, const QString& exclude = QString());
// Move `id` to the top of the stack (used when a layer becomes active).
void raise(Session& s, const QString& id);

} // namespace layers

struct Session {
    QString id;
    QString name = QStringLiteral("Session 1");
    QVector<Source> sources;
    TimelineDoc timeline;
    QStringList folders;  // per-session bin folders
    QVector<Layer> layers;  // Photoshop-style layer stack (index 0 = top of the stack)
    QString activeLayerId;  // the layer new drawings go to; empty = first layer
    // Compare-mode annotations: one independent canvas per compare mode (Wipe, SideBySide,
    // TopBottom, Blend). These are separate from source annotations — compare-mode edits only
    // show in compare mode, normal-mode edits only show in normal mode.
    std::map<int, AnnotationList> compareCanvases[5];  // frame -> annotations, per mode (Item #41: + Grid)

    // Layer stack helpers. A layer with no id is never valid; `find` returns nullptr for unknown ids
    // so callers can fall back to "always visible / editable" for legacy annotations.
    Layer* layer(const QString& id);
    const Layer* layer(const QString& id) const;
    int layerIndex(const QString& id) const;
    Layer* activeLayer();
    const Layer* activeLayer() const;
    QString effectiveActiveId() const;  // activeLayerId, or the first layer's id, or defaultLayerId()
};

class Project {
public:
    static constexpr const char* kExtension = "frvm";
    static constexpr int kFormatVersion = 8;

    // Generous parse limits: they stop crafted projects from exhausting memory/CPU while leaving
    // normal large projects (and ~4 h media) far below the caps.
    static constexpr int kMaxSources = 4096;
    static constexpr int kMaxTotalSources = 16384;
    static constexpr int kMaxFrames = 1000000;
    static constexpr int kMaxAnnotationsPerFrame = 100000;
    static constexpr int kMaxSessions = 256;
    static constexpr int kMaxLayers = 256;
    static constexpr int kMaxFolders = 10000;
    static constexpr int kMaxTimelineClips = 1000000;
    static constexpr int kMaxTrackPoints = 1000000;
    // Loading takes roughly 8x the file size in memory, so 256 MB keeps a project near 2 GB.
    static constexpr qint64 kMaxProjectBytes = qint64(256) * 1024 * 1024;

    QStringList folders;
    QVector<Source> sources;
    TimelineDoc timeline;
    // Multiple sessions (v5+). The active session's data is mirrored into sources/timeline above
    // so all existing code works unchanged; switchSession() performs the swap.
    QVector<Session> sessions;
    int currentSession = -1;  // -1 = legacy (no sessions array); 0+ = active session index

    Source* find(const QString& id);
    const Source* find(const QString& id) const;
    static QString newSourceId();

    // Session management
    void ensureSession();  // create a default session if none exist (legacy projects)
    void switchSession(int index);  // save current into sessions[currentSession], load target
    void loadSession(int index);    // load target without saving the live fields (deleted session)
    int sessionCount() const { return sessions.size(); }
    const Session& session() const { return hasSessions() ? sessions.at(currentSession) : emptySession(); }
    Session& session() { return sessions[currentSession]; }
    bool hasSessions() const { return currentSession >= 0 && currentSession < sessions.size(); }
    static const Session& emptySession()
    {
        static const Session empty;  // safe fallback for legacy projects with no session yet
        return empty;
    }

    bool save(const QString& path, QString* error) const;
    bool load(const QString& path, QString* error);  // .frvm v3/v4/v5 and legacy Electron .json
    // After load: guarantee every session has a layer stack and every annotation belongs to one.
    // Runs once per load; never rewrites existing layer ids or annotation geometry.
    void migrateLayers();

private:
    QJsonObject toJson(const QString& projectPath) const;
    void fromJson(const QJsonObject& o, const QString& projectPath);
    bool loadUnguarded(const QString& path, QString* error);
};
