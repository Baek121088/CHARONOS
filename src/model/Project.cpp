#include "Project.h"
#include "Lang.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <new>

namespace {

constexpr int kMaxTracks = 64;

// Item #33: note titles live beside the note text (older files have none). A note may have a title
// and no text yet; it still exists then (empty text).
void readNoteTitles(Source& s, const QJsonObject& titles)
{
    for (auto it = titles.begin(); it != titles.end(); ++it) {
        bool ok = false;
        const int frame = it.key().toInt(&ok);
        const QString title = it.value().toString().trimmed();
        if (!ok || frame < 0 || title.isEmpty()) continue;
        if (!s.notes.count(frame) && s.notes.size() >= size_t(Project::kMaxFrames)) continue;
        s.notes.try_emplace(frame);
        s.noteTitles[frame] = title;
    }
}

QJsonObject framesToJson(const std::map<int, AnnotationList>& m)
{
    QJsonObject o;
    for (const auto& [frame, list] : m) o[QString::number(frame)] = annotationsToJson(list);
    return o;
}

std::map<int, AnnotationList> framesFromJson(const QJsonValue& v)
{
    std::map<int, AnnotationList> m;
    if (v.isArray()) {  // very old files: one flat list for frame 0
        m[0] = annotationsFromJson(v.toArray());
        return m;
    }
    const QJsonObject o = v.toObject();
    for (auto it = o.begin(); it != o.end() && m.size() < size_t(Project::kMaxFrames); ++it) {
        bool ok = false;
        const int frame = it.key().toInt(&ok);
        if (ok && frame >= 0) m[frame] = annotationsFromJson(it.value().toArray());
    }
    return m;
}

QString baseName(const QString& path)
{
    const qsizetype cut = std::max(path.lastIndexOf(QLatin1Char('/')), path.lastIndexOf(QLatin1Char('\\')));
    return path.mid(cut + 1);
}

// A project may only reference media inside its own folder (or a subfolder). Canonical paths
// resolve symlinks and `..` before the check, so an absolute path, a `..` escape or a symlink
// pointing outside is treated as missing instead of being handed to the decoder.
//
// Resolution state is kept for one load (ResolveScope in Project::fromJson): the canonical project
// folder is computed once and the by-name search below lists the folders once. Without it every
// missing frame of an image sequence re-canonicalized the folder and re-listed up to 400
// directories (~6 ms a frame), so a crafted project with a million missing frames froze the UI
// for hours.
struct PathResolver
{
    static constexpr int kMaxSearchDirs = 400;
    static constexpr int kMaxIndexedNames = 262144;

    QString projectDir;
    QString base;    // canonical project folder; empty = no usable project folder
    QString prefix;  // base + '/'
    bool indexed = false;
    QHash<QString, QString> dirOfName;  // file name key -> folder of its first occurrence (BFS order)

    void init(const QString& dir)
    {
        projectDir = dir;
        base = dir.isEmpty() ? QString() : QDir::fromNativeSeparators(QFileInfo(dir).canonicalFilePath());
        prefix = base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/');
    }

    static QString key(const QString& name)
    {
#ifdef Q_OS_WIN
        return name.toCaseFolded();  // NTFS lookups are case-insensitive
#else
        return name;
#endif
    }

    QString inside(const QString& path) const
    {
        if (path.isEmpty() || base.isEmpty()) return {};
        const QString target = QDir::fromNativeSeparators(QFileInfo(path).canonicalFilePath());
        if (target.isEmpty()) return {};
        if (target.compare(base, Qt::CaseInsensitive) != 0 && !target.startsWith(prefix, Qt::CaseInsensitive)) return {};
        return target;
    }

    // The project folder and its subfolders (two levels, at most 400 folders), breadth first.
    // The parent folder is deliberately not searched: it is outside the project.
    void buildIndex()
    {
        indexed = true;
        QVector<std::pair<QString, int>> queue{ { projectDir, 0 } };
        for (int visited = 0; !queue.isEmpty() && visited < kMaxSearchDirs; ++visited) {
            const auto [dir, depth] = queue.takeFirst();
            const QDir d(dir);
            for (const QString& name : d.entryList(QDir::Files | QDir::Hidden | QDir::System)) {
                if (dirOfName.size() >= kMaxIndexedNames) break;
                const QString k = key(name);
                if (!dirOfName.contains(k)) dirOfName.insert(k, dir);
            }
            if (depth >= 2) continue;
            for (const QString& sub : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks))
                queue.append({ d.filePath(sub), depth + 1 });
        }
    }

    // A project saved on another device (Android <-> Windows) keeps paths that don't exist here.
    // Media usually travels next to the project: look for the file by name in the project folder.
    QString findByName(const QString& name, QString* foundDir)
    {
        if (name.isEmpty() || projectDir.isEmpty()) return {};
        if (foundDir && !foundDir->isEmpty()) {  // the rest of an image sequence: where its first frame was
            const QString c = inside(QDir(*foundDir).filePath(name));
            if (!c.isEmpty()) return c;
        }
        if (!indexed) buildIndex();
        const auto it = dirOfName.constFind(key(name));
        if (it == dirOfName.constEnd()) return {};
        const QString c = inside(QDir(*it).filePath(name));
        if (!c.isEmpty() && foundDir) *foundDir = QFileInfo(c).absolutePath();
        return c;
    }
};

thread_local PathResolver* t_resolver = nullptr;

class ResolveScope
{
public:
    explicit ResolveScope(const QString& projectDir) : m_previous(t_resolver)
    {
        m_resolver.init(projectDir);
        t_resolver = &m_resolver;
    }
    ~ResolveScope() { t_resolver = m_previous; }
    ResolveScope(const ResolveScope&) = delete;
    ResolveScope& operator=(const ResolveScope&) = delete;

private:
    PathResolver m_resolver;
    PathResolver* m_previous;
};

QString resolvePath(const QString& absolute, const QString& relative, const QString& projectDir, QString* foundDir = nullptr)
{
    PathResolver local;
    PathResolver* r = t_resolver;
    if (!r || r->projectDir != projectDir) {
        local.init(projectDir);
        r = &local;
    }
    if (!absolute.isEmpty()) {
        const QString c = r->inside(absolute);
        if (!c.isEmpty()) return c;
    }
    if (!relative.isEmpty() && !projectDir.isEmpty()) {
        const QString p = QDir(projectDir).absoluteFilePath(QString(relative).replace(QLatin1Char('\\'), QLatin1Char('/')));
        const QString c = r->inside(p);
        if (!c.isEmpty()) return c;
    }
    return r->findByName(baseName(!relative.isEmpty() ? relative : absolute), foundDir);
}

QJsonObject mediaToJson(const MediaRef& m, const QDir& dir)
{
    QJsonObject o;
    if (m.kind == MediaRef::Kind::Video) {
        o["type"] = "video";
        o["path"] = m.path;
        o["relativePath"] = dir.relativeFilePath(m.path);
    } else if (m.kind == MediaRef::Kind::ImageSequence) {
        o["type"] = "imageSequence";
        QJsonArray abs, rel;
        for (const QString& f : m.frames) {
            abs.append(f);
            rel.append(dir.relativeFilePath(f));
        }
        o["frames"] = abs;
        o["relativeFrames"] = rel;
    } else if (m.kind == MediaRef::Kind::Canvas) {
        o["type"] = "canvas";
        if (m.canvasColor.isValid()) o["canvasColor"] = m.canvasColor.name(QColor::HexRgb);
    } else if (m.kind == MediaRef::Kind::Model3D) {
        o["type"] = "model3d";
        o["path"] = m.path;
        o["relativePath"] = dir.relativeFilePath(m.path);
    } else {
        o["type"] = "none";
    }
    o["width"] = m.width;
    o["height"] = m.height;
    o["fileName"] = m.fileName;
    return o;
}

MediaRef mediaFromJson(const QJsonObject& m, const QString& dir)
{
    MediaRef r;
    const QString type = m.value("type").toString();
    r.fileName = m.value("fileName").toString();
    r.width = m.value("width").toInt();
    r.height = m.value("height").toInt();
    if (type == "canvas") {
        r.kind = MediaRef::Kind::Canvas;
        const QColor c = QColor::fromString(m.value("canvasColor").toString());
        r.canvasColor = c.isValid() ? c : Qt::white;
    } else if (type == "video") {
        r.kind = MediaRef::Kind::Video;
        r.path = resolvePath(m.value("path").toString(), m.value("relativePath").toString(), dir);
    } else if (type == "model3d") {
        r.kind = MediaRef::Kind::Model3D;
        r.path = resolvePath(m.value("path").toString(), m.value("relativePath").toString(), dir);
    } else if (type == "imageSequence") {
        r.kind = MediaRef::Kind::ImageSequence;
        const QJsonArray abs = m.value("frames").toArray(), rel = m.value("relativeFrames").toArray();
        QString relocated;  // a moved sequence: every frame is in the folder where the first one was found
        for (qsizetype i = 0; i < abs.size() && i < Project::kMaxFrames; ++i) {
            const QString frame = resolvePath(abs[i].toString(), i < rel.size() ? rel[i].toString() : QString(), dir, &relocated);
            if (!frame.isEmpty()) r.frames << frame;  // unresolved/out-of-project frames stay missing
        }
    }
    return r;
}

} // namespace

// ---------------------------------------------------------------- Session management

void Project::ensureSession()
{
    if (currentSession >= 0 && currentSession < sessions.size()) return;
    Session s;
    s.id = QStringLiteral("session_") + QUuid::createUuid().toString(QUuid::Id128).left(10);
    s.name = timeline.name.isEmpty() ? QStringLiteral("Session 1") : timeline.name;
    s.sources = sources;
    s.timeline = timeline;
    s.folders = folders;
    layers::ensure(s);
    sessions.append(s);
    currentSession = 0;
}

void Project::switchSession(int index)
{
    if (index < 0 || index >= sessions.size() || index == currentSession) return;
    if (currentSession >= 0 && currentSession < sessions.size()) {
        sessions[currentSession].sources = sources;
        sessions[currentSession].timeline = timeline;
        sessions[currentSession].folders = folders;
    }
    currentSession = index;
    sources = sessions[index].sources;
    timeline = sessions[index].timeline;
    folders = sessions[index].folders;
    layers::ensure(sessions[index]);
}

void Project::loadSession(int index)
{
    if (index < 0 || index >= sessions.size()) return;
    currentSession = index;
    sources = sessions[index].sources;
    timeline = sessions[index].timeline;
    folders = sessions[index].folders;
    layers::ensure(sessions[index]);
}

// ---------------------------------------------------------------- Layer stack

namespace layers {

QString defaultId() { return QStringLiteral("layer_default"); }

Layer makeDefault()
{
    Layer l;
    l.id = defaultId();
    l.name = QStringLiteral("Layer 1");
    l.visible = true;
    l.locked = false;
    l.opacity = 1.0;
    return l;
}

void ensure(Session& s)
{
    if (s.layers.isEmpty()) {
        s.layers.append(makeDefault());
        if (s.activeLayerId.isEmpty()) s.activeLayerId = s.layers.first().id;
    }
    if (s.activeLayerId.isEmpty()) s.activeLayerId = s.layers.first().id;
    // Drop an active id that no longer exists.
    const bool stillThere = std::any_of(s.layers.cbegin(), s.layers.cend(),
                                        [&](const Layer& l) { return l.id == s.activeLayerId; });
    if (!stillThere) s.activeLayerId = s.layers.first().id;
}

bool visible(const Session& s, const QString& id)
{
    const Layer* l = s.layer(id);
    return l ? l->visible : true;  // unknown / legacy annotation: always shown
}

bool locked(const Session& s, const QString& id)
{
    const Layer* l = s.layer(id);
    return l ? l->locked : false;
}

double opacity(const Session& s, const QString& id)
{
    const Layer* l = s.layer(id);
    return l ? l->opacity : 1.0;
}

QString firstVisibleId(const Session& s, const QString& exclude)
{
    for (const Layer& l : s.layers)
        if (l.visible && l.id != exclude) return l.id;
    return QString();
}

void raise(Session& s, const QString& id)
{
    const int i = s.layerIndex(id);
    if (i > 0) s.layers.move(i, 0);
}

} // namespace layers

Layer* Session::layer(const QString& id) { return const_cast<Layer*>(static_cast<const Session*>(this)->layer(id)); }

const Layer* Session::layer(const QString& id) const
{
    for (const Layer& l : layers)
        if (l.id == id) return &l;
    return nullptr;
}

int Session::layerIndex(const QString& id) const
{
    for (int i = 0; i < layers.size(); ++i)
        if (layers[i].id == id) return i;
    return -1;
}

Layer* Session::activeLayer() { return layer(activeLayerId); }
const Layer* Session::activeLayer() const { return layer(activeLayerId); }

QString Session::effectiveActiveId() const
{
    if (!activeLayerId.isEmpty() && layer(activeLayerId)) return activeLayerId;
    if (!layers.isEmpty()) return layers.first().id;
    return layers::defaultId();
}

// ---------------------------------------------------------------- Serialization helpers

namespace {

QJsonArray sourcesToJson(const QVector<Source>& sources, const QDir& dir)
{
    QJsonArray srcs;
    for (const Source& s : sources) {
        QJsonObject o;
        o["id"] = s.id;
        o["folder"] = s.folder;
        o["media"] = mediaToJson(s.media, dir);
        o["fps"] = s.fps;
        o["frameCount"] = s.frameCount;
        o["annotations"] = framesToJson(s.annotations);
        o["keyframes"] = framesToJson(s.bookmarks);
        QJsonArray tracks;
        for (const Track& t : s.tracks) tracks.append(t.toJson());
        if (!tracks.isEmpty()) o["tracks"] = tracks;
        if (!s.notes.empty()) {
            QJsonObject notes, titles;
            for (const auto& [frame, text] : s.notes) {
                notes[QString::number(frame)] = text;
                if (auto t = s.noteTitles.find(frame); t != s.noteTitles.end() && !t->second.trimmed().isEmpty())
                    titles[QString::number(frame)] = t->second;
            }
            o["notes"] = notes;
            if (!titles.isEmpty()) o["noteTitles"] = titles;  // older versions ignore it and keep the text
        }
        if (!s.adjust.isEmpty()) o["adjust"] = adjust::toJson(s.adjust);
        srcs.append(o);
    }
    return srcs;
}

QJsonObject timelineToJson(const TimelineDoc& timeline)
{
    QJsonObject tl;
    tl["name"] = timeline.name;
    tl["sources"] = QJsonArray::fromStringList(timeline.sourceIds());
    QVector<const TimelineClip*> ordered;
    for (const TimelineClip& c : timeline.clips) ordered << &c;
    std::stable_sort(ordered.begin(), ordered.end(), [](const TimelineClip* a, const TimelineClip* b) {
        return a->start != b->start ? a->start < b->start : a->track < b->track;
    });
    QJsonArray clips, audioClips;
    for (const TimelineClip* c : ordered) {
        QJsonObject co;
        co["uid"] = c->uid;
        co["source"] = c->sourceId;
        co["in"] = c->in;
        co["out"] = c->out;
        if (c->sourceStart >= 0) co["sourceStart"] = c->sourceStart;
        if (c->sourceEnd >= 0) co["sourceEnd"] = c->sourceEnd;
        co["track"] = c->track;
        co["start"] = c->start;
        if (!c->enabled) co["enabled"] = false;
        if (!c->link.isEmpty()) co["link"] = c->link;
        if (!c->name.isEmpty()) co["name"] = c->name;
        if (c->color.isValid()) co["color"] = c->color.name(QColor::HexRgb);
        if (c->isVideo()) {
            if (c->opacity != 1.0) co["opacity"] = c->opacity;
            if (c->scale != 1.0) co["scale"] = c->scale;
            if (c->posX != 0.0) co["x"] = c->posX;
            if (c->posY != 0.0) co["y"] = c->posY;
            if (c->blend != BlendMode::Normal) co["blend"] = int(c->blend);
            if (!c->adjust.isEmpty()) co["adjust"] = adjust::toJson(c->adjust);
            clips.append(co);
        } else {
            if (c->gainDb != 0.0) co["gain"] = c->gainDb;
            if (c->muted) co["muted"] = true;
            if (c->fadeIn > 0) co["fadeIn"] = c->fadeIn;
            if (c->fadeOut > 0) co["fadeOut"] = c->fadeOut;
            audioClips.append(co);
        }
    }
    tl["clips"] = clips;
    tl["audioClips"] = audioClips;
    auto tracksJson = [](const QVector<TrackState>& tracks) {
        QJsonArray arr;
        for (const TrackState& t : tracks) {
            QJsonObject o;
            if (!t.name.isEmpty()) o["name"] = t.name;
            o["visible"] = t.visible;
            if (t.locked) o["locked"] = true;
            if (t.solo) o["solo"] = true;
            if (t.gainDb != 0.0) o["gain"] = t.gainDb;
            arr.append(o);
        }
        return arr;
    };
    tl["videoTracks"] = tracksJson(timeline.videoTracks);
    tl["audioTracks"] = tracksJson(timeline.audioTracks);
    tl["noteTracks"] = tracksJson(timeline.noteTracks);
    if (timeline.width > 0 && timeline.height > 0) {
        tl["width"] = timeline.width;
        tl["height"] = timeline.height;
    }
    tl["fps"] = timeline.fps;
    tl["loopEnabled"] = timeline.loopEnabled;
    tl["loopIn"] = timeline.loopIn;
    tl["loopOut"] = timeline.loopOut;
    return tl;
}

QVector<Source> sourcesFromJson(const QJsonArray& srcs, const QString& dir, QStringList& folders)
{
    QVector<Source> out;
    for (const QJsonValue& v : srcs) {
        if (out.size() >= Project::kMaxSources) break;
        const QJsonObject so = v.toObject();
        Source s;
        s.id = so.value("id").toString();
        s.folder = so.value("folder").toString();
        if (!s.folder.isEmpty() && !folders.contains(s.folder)) folders << s.folder;
        if (s.id.isEmpty()) s.id = Project::newSourceId();
        s.media = mediaFromJson(so.value("media").toObject(), dir);
        s.fps = so.value("fps").toDouble(24.0);
        s.frameCount = so.value("frameCount").toInt();
        s.annotations = framesFromJson(so.value("annotations"));
        s.bookmarks = framesFromJson(so.value("keyframes"));
        for (const QJsonValue& t : so.value("tracks").toArray()) {
            if (s.tracks.size() >= kMaxTracks) break;
            s.tracks.append(Track::fromJson(t.toObject()));
        }
        const QJsonObject notes = so.value("notes").toObject();
        for (auto it = notes.begin(); it != notes.end() && s.notes.size() < size_t(Project::kMaxFrames); ++it) {
            bool ok = false;
            const int frame = it.key().toInt(&ok);
            if (ok && frame >= 0 && !it.value().toString().trimmed().isEmpty()) s.notes[frame] = it.value().toString();
        }
        readNoteTitles(s, so.value("noteTitles").toObject());
        if (so.value("adjust").isObject()) s.adjust = adjust::fromJson(so.value("adjust").toObject());
        if (!(s.fps > 0 && s.fps <= 1000)) s.fps = 24.0;
        bool dup = false;
        for (const Source& e : out) if (e.id == s.id) { dup = true; break; }
        if (dup) s.id = Project::newSourceId();
        out.append(s);
    }
    return out;
}

TimelineDoc timelineFromJson(const QJsonObject& tl, const QVector<Source>& sources)
{
    TimelineDoc timeline;
    timeline.name = tl.value("name").toString(timeline.name);
    auto findSource = [&sources](const QString& id) -> const Source* {
        for (const Source& s : sources) if (s.id == id) return &s;
        return nullptr;
    };
    auto readClip = [&](const QJsonObject& co, TimelineClip::Kind kind) {
        if (timeline.clips.size() >= Project::kMaxTimelineClips) return;
        TimelineClip c;
        c.kind = kind;
        c.uid = co.value("uid").toString();
        c.sourceId = co.value("source").toString();
        c.in = std::max(0, co.value("in").toInt());
        c.out = co.value("out").toInt(-1);
        c.sourceStart = co.value("sourceStart").toDouble(-1);
        c.sourceEnd = co.value("sourceEnd").toDouble(-1);
        if (c.out >= 0 && c.out < c.in) c.out = c.in;
        if (c.out < -1) c.out = -1;
        c.track = std::clamp(co.value("track").toInt(0), 0, kMaxTracks - 1);
        c.start = co.contains("start") ? std::max<qint64>(-1, co.value("start").toInteger(-1)) : -1;
        c.enabled = co.value("enabled").toBool(true);
        c.link = co.value("link").toString();
        c.name = co.value("name").toString();
        if (const QColor label = QColor::fromString(co.value("color").toString()); label.isValid()) c.color = label;
        c.opacity = std::clamp(co.value("opacity").toDouble(1.0), 0.0, 1.0);
        c.scale = std::clamp(co.value("scale").toDouble(1.0), 0.01, 20.0);
        c.posX = std::clamp(co.value("x").toDouble(0.0), -10.0, 10.0);
        c.posY = std::clamp(co.value("y").toDouble(0.0), -10.0, 10.0);
        c.blend = BlendMode(std::clamp(co.value("blend").toInt(0), 0, int(BlendMode::Difference)));
        if (co.value("adjust").isObject()) c.adjust = adjust::fromJson(co.value("adjust").toObject());
        c.gainDb = std::clamp(co.value("gain").toDouble(0.0), -60.0, 24.0);
        c.muted = co.value("muted").toBool();
        c.fadeIn = std::max(0, co.value("fadeIn").toInt());
        c.fadeOut = std::max(0, co.value("fadeOut").toInt());
        if (c.uid.isEmpty() || timeline.indexOf(c.uid) >= 0) c.uid = TimelineClip::newUid();
        if (findSource(c.sourceId)) timeline.clips << c;
    };
    if (tl.contains("clips")) {
        for (const QJsonValue& v : tl.value("clips").toArray()) readClip(v.toObject(), TimelineClip::Kind::Video);
        for (const QJsonValue& v : tl.value("audioClips").toArray()) readClip(v.toObject(), TimelineClip::Kind::Audio);
        } else {
            for (const QJsonValue& v : tl.value("sources").toArray()) {
                if (timeline.clips.size() >= Project::kMaxTimelineClips) break;
                if (findSource(v.toString())) timeline.clips << TimelineClip::of(v.toString());
            }
        }
    timeline.linkAudioOnOpen = !tl.contains("audioClips");
    for (TimelineClip& c : timeline.clips)
        if (const TimelineClip* p = timeline.clip(c.link); !p || p->kind == c.kind) c.link.clear();
    auto readTracks = [&](const char* key, QVector<TrackState>& out) {
        const QJsonArray arr = tl.value(QLatin1String(key)).toArray();
        out.clear();
        for (const QJsonValue& v : arr) {
            if (out.size() >= kMaxTracks) break;
            const QJsonObject o = v.toObject();
            TrackState t;
            t.name = o.value("name").toString();
            t.visible = o.value("visible").toBool(true);
            t.locked = o.value("locked").toBool();
            t.solo = o.value("solo").toBool();
            t.gainDb = std::clamp(o.value("gain").toDouble(0.0), -60.0, 24.0);
            out << t;
        }
        if (out.isEmpty()) out << TrackState{};
    };
    readTracks("videoTracks", timeline.videoTracks);
    readTracks("audioTracks", timeline.audioTracks);
    readTracks("noteTracks", timeline.noteTracks);
    for (const TimelineClip& c : timeline.clips)
        while (timeline.tracks(c.kind).size() <= c.track) timeline.tracks(c.kind) << TrackState{};
    timeline.width = std::clamp(tl.value("width").toInt(0), 0, 16384);
    timeline.height = std::clamp(tl.value("height").toInt(0), 0, 16384);
    if (timeline.width <= 0 || timeline.height <= 0) timeline.width = timeline.height = 0;
    timeline.fps = tl.value("fps").toDouble(sources.isEmpty() ? 24.0 : sources.first().fps);
    if (!(timeline.fps > 0 && timeline.fps <= 1000)) timeline.fps = 24.0;
    timeline.loopEnabled = tl.value("loopEnabled").toBool();
    timeline.loopIn = tl.value("loopIn").toInt();
    timeline.loopOut = tl.value("loopOut").toInt();
    return timeline;
}

} // namespace

bool MediaRef::exists() const
{
    if (kind == Kind::Canvas) return true;
    const QString f = firstFile();
    return !f.isEmpty() && QFileInfo::exists(f);
}

// ---------------------------------------------------------------- Source

QVector<Source::Entry> Source::renderable(int frame, bool explicitOnly) const
{
    QVector<Entry> out;
    auto it = annotations.upper_bound(frame);
    if (it == annotations.begin()) return out;
    --it;
    const bool inherited = it->first != frame;
    if (explicitOnly && inherited) return out;
    out.reserve(it->second.size());
    for (const Annotation& a : it->second) out.append({ &a, inherited });
    return out;
}

std::optional<AnnotationList> Source::explicitAt(int frame) const
{
    auto it = annotations.find(frame);
    if (it == annotations.end()) return std::nullopt;
    return it->second;
}

Annotation Source::evaluated(Annotation a, int frame, bool inverse) const
{
    for (const Track& t : tracks) {
        if (t.id != a.trackId || t.points.empty()) continue;
        // Hold the nearest endpoint outside the solved range; interpolate internal gaps.
        auto hi = t.points.lower_bound(frame);
        QPointF pos;
        if (hi == t.points.end()) pos = t.points.rbegin()->second;
        else if (hi == t.points.begin() || hi->first == frame) pos = hi->second;
        else {
            const auto lo = std::prev(hi);
            const double k = double(frame - lo->first) / (hi->first - lo->first);
            pos = lo->second * (1-k) + hi->second * k;
        }
        const QPointF delta = (pos - a.trackAnchor) * (inverse ? -1 : 1);
        a.tx += delta.x();
        a.ty += delta.y();
        break;
    }
    return a;
}

void Source::setExplicit(int frame, std::optional<AnnotationList> list)
{
    if (list)
        annotations[frame] = std::move(*list);
    else
        annotations.erase(frame);
}

AnnotationList& Source::editable(int frame, bool explicitOnly)
{
    auto it = annotations.find(frame);
    if (it != annotations.end()) return it->second;
    AnnotationList copy;
    for (const Entry& e : renderable(frame, explicitOnly)) copy.append(*e.annotation);
    return annotations[frame] = std::move(copy);
}

bool Source::reorderFrames(const QVector<int>& order)
{
    const int n = int(frameCount);
    if (n <= 0 || order.size() != n) return false;
    // Validate: `order` must be a permutation of 0..n-1.
    QVector<int> seen(n, 0);
    for (const int v : order) {
        if (v < 0 || v >= n) return false;
        ++seen[v];
    }
    for (const int c : seen)
        if (c != 1) return false;

    // Snapshot the *effective* content of every new position. Annotations are copied by value so
    // their ids (and therefore their identity across runs) survive the rewrite.
    QVector<AnnotationList> effective(n);
    for (int j = 0; j < n; ++j) {
        effective[j].reserve(renderable(order[j], false).size());
        for (const Entry& e : renderable(order[j], false)) effective[j].append(*e.annotation);
    }

    // Re-diff: keep an explicit key only where the effective content changes. This preserves the
    // rendered sequence exactly while keeping the sparse exposure map minimal.
    std::map<int, AnnotationList> out;
    for (int j = 0; j < n; ++j) {
        if (j == 0) {
            if (!effective[0].isEmpty()) out.emplace(0, effective[0]);
            continue;
        }
        if (annotationsEqual(effective[j - 1], effective[j])) continue;
        out.emplace(j, effective[j]);
    }
    annotations = std::move(out);
    return true;
}

bool Source::deleteFrame(int frame)
{
    const int n = int(frameCount);
    if (n <= 1 || frame < 0 || frame >= n) return false;

    // Effective content of every remaining position, in the new order.
    QVector<int> order;
    order.reserve(n - 1);
    for (int i = 0; i < n; ++i)
        if (i != frame) order.append(i);

    QVector<AnnotationList> effective(n - 1);
    for (int j = 0; j < n - 1; ++j) {
        effective[j].reserve(renderable(order[j], false).size());
        for (const Entry& e : renderable(order[j], false)) effective[j].append(*e.annotation);
    }

    std::map<int, AnnotationList> out;
    for (int j = 0; j < n - 1; ++j) {
        if (j == 0) {
            if (!effective[0].isEmpty()) out.emplace(0, effective[0]);
            continue;
        }
        if (annotationsEqual(effective[j - 1], effective[j])) continue;
        out.emplace(j, effective[j]);
    }
    annotations = std::move(out);
    frameCount = n - 1;
    return true;
}

bool Source::annotationsEqual(const AnnotationList& a, const AnnotationList& b)
{
    if (a.size() != b.size()) return false;
    for (qsizetype i = 0; i < a.size(); ++i)
        if (a.at(i).toJson() != b.at(i).toJson()) return false;
    return true;
}

QVector<int> Source::annotatedFrames() const
{
    QVector<int> out;
    for (const auto& [frame, list] : annotations)
        if (!list.isEmpty()) out.append(frame);
    return out;
}

int Source::keyAt(int frame) const
{
    auto it = annotations.upper_bound(frame);
    if (it == annotations.begin()) return -1;
    return std::prev(it)->first;
}

QVector<ReviewRange> Source::reviewRanges(qint64 count) const
{
    QVector<ReviewRange> ranges;
    if (count <= 0) return ranges;
    for (auto it = annotations.begin(); it != annotations.end(); ++it) {
        const auto next = std::next(it);
        // Empty keys are edits too, but do not color the empty held interval.
        const qint64 end = it->second.isEmpty() ? it->first :
            (next == annotations.end() ? count - 1 : qint64(next->first) - 1);
        const qint64 start = std::max<qint64>(0, it->first);
        if (start < count && end >= start) ranges.append({start, std::min(end, count - 1)});
    }
    for (const Track& track : tracks) {
        if (track.points.empty()) continue;
        const qint64 first = std::max<qint64>(0, track.points.begin()->first);
        const qint64 last = std::min<qint64>(count - 1, track.points.rbegin()->first);
        if (first <= last) ranges.append({first, last});
    }
    return mergedReviewRanges(std::move(ranges));
}

Track* Source::track(const QString& id)
{
    for (Track& t : tracks)
        if (t.id == id) return &t;
    return nullptr;
}

QVector<int> Source::bookmarkFrames() const
{
    QVector<int> out;
    for (const auto& [frame, list] : bookmarks) out.append(frame);
    return out;
}

// ---------------------------------------------------------------- Project

Source* Project::find(const QString& id)
{
    for (Source& s : sources)
        if (s.id == id) return &s;
    return nullptr;
}

const Source* Project::find(const QString& id) const
{
    for (const Source& s : sources)
        if (s.id == id) return &s;
    return nullptr;
}

QString Project::newSourceId() { return QStringLiteral("s") + QUuid::createUuid().toString(QUuid::Id128).left(10); }

QString TimelineClip::newUid() { return QStringLiteral("c") + QUuid::createUuid().toString(QUuid::Id128).left(10); }

QStringList TimelineDoc::sourceIds() const
{
    QVector<const TimelineClip*> video;
    for (const TimelineClip& c : clips)
        if (c.isVideo()) video << &c;
    std::stable_sort(video.begin(), video.end(), [](const TimelineClip* a, const TimelineClip* b) {
        return a->start != b->start ? a->start < b->start : a->track < b->track;
    });
    QStringList ids;
    for (const TimelineClip* c : video) ids << c->sourceId;
    return ids;
}

QJsonObject Project::toJson(const QString& projectPath) const
{
    const QDir dir = QFileInfo(projectPath).absoluteDir();
    QJsonObject o;
    o["format"] = "FrameReview";
    o["version"] = 8;
    o["app"] = QStringLiteral("CHARONOS " FRAMEREVIEW_VERSION);

    if (currentSession >= 0 && currentSession < sessions.size()) {
        // v8: multiple sessions. The active session's live data (sources/timeline) may have
        // unsaved edits, so read from the live fields for the current session.
        o["folders"] = QJsonArray::fromStringList(folders);
        QJsonArray sessArr;
        for (int i = 0; i < sessions.size(); ++i) {
            const Session& s = sessions[i];
            QJsonObject so;
            so["id"] = s.id;
            so["name"] = s.name;
            so["sources"] = sourcesToJson(i == currentSession ? sources : s.sources, dir);
            so["timeline"] = timelineToJson(i == currentSession ? timeline : s.timeline);
            if (!s.folders.isEmpty()) so["folders"] = QJsonArray::fromStringList(s.folders);
            // Compare-mode canvases (per mode: frame -> annotations)
            QJsonObject ccJson;
            for (int m = 0; m < 5; ++m) {
                if (s.compareCanvases[m].empty()) continue;
                QJsonObject modeJson;
                for (const auto& [frame, list] : s.compareCanvases[m])
                    modeJson[QString::number(frame)] = annotationsToJson(list);
                ccJson[QString::number(m)] = modeJson;
            }
            if (!ccJson.isEmpty()) so["compareCanvases"] = ccJson;
            // Layers (Photoshop-style)
            if (!s.layers.isEmpty()) {
                QJsonArray la;
                for (const Layer& l : s.layers) {
                    QJsonObject lo;
                    lo["id"] = l.id; lo["name"] = l.name;
                    lo["visible"] = l.visible; lo["locked"] = l.locked;
                    lo["opacity"] = l.opacity;
                    la.append(lo);
                }
                so["layers"] = la;
            }
            if (!s.activeLayerId.isEmpty()) so["activeLayer"] = s.activeLayerId;
            sessArr.append(so);
        }
        o["sessions"] = sessArr;
        o["currentSession"] = currentSession;
    } else {
        // v7: single session (legacy / no sessions array)
        o["folders"] = QJsonArray::fromStringList(folders);
        o["sources"] = sourcesToJson(sources, dir);
        o["timelines"] = QJsonArray{ timelineToJson(timeline) };
    }
    return o;
}

void Project::fromJson(const QJsonObject& o, const QString& projectPath)
{
    const QString dir = QFileInfo(projectPath).absolutePath();
    const ResolveScope resolveScope(dir);
    *this = Project();

    if (o.value("version").toInt() >= 8 && !o.value("sessions").toArray().isEmpty()) {
        // v8: multiple sessions
        for (const auto& name : o.value("folders").toArray())
            if (!name.toString().trimmed().isEmpty() && !folders.contains(name.toString()) && folders.size() < Project::kMaxFolders)
                folders << name.toString();
        const QJsonArray sessArr = o.value("sessions").toArray();
        for (const QJsonValue& v : sessArr) {
            if (sessions.size() >= Project::kMaxSessions) break;
            const QJsonObject so = v.toObject();
            Session s;
            s.id = so.value("id").toString();
            if (s.id.isEmpty()) s.id = QStringLiteral("session_") + QUuid::createUuid().toString(QUuid::Id128).left(10);
            s.name = so.value("name").toString();
            s.sources = sourcesFromJson(so.value("sources").toArray(), dir, folders);
            int totalSources = 0;
            for (const Session& existing : sessions) totalSources += existing.sources.size();
            if (totalSources + s.sources.size() > Project::kMaxTotalSources) {
                const int remaining = std::max(0, Project::kMaxTotalSources - totalSources);
                if (s.sources.size() > remaining) s.sources.resize(remaining);
            }
            s.timeline = timelineFromJson(so.value("timeline").toObject(), s.sources);
            for (const auto& name : so.value("folders").toArray())
                if (!name.toString().trimmed().isEmpty() && !s.folders.contains(name.toString()) && s.folders.size() < Project::kMaxFolders)
                    s.folders << name.toString();
            // Compare-mode canvases
            const QJsonObject ccJson = so.value("compareCanvases").toObject();
            for (auto it = ccJson.begin(); it != ccJson.end(); ++it) {
                bool ok = false;
                const int mode = it.key().toInt(&ok);
                if (!ok || mode < 0 || mode >= 5) continue;
                const QJsonObject modeJson = it.value().toObject();
                for (auto jt = modeJson.begin(); jt != modeJson.end() && s.compareCanvases[mode].size() < size_t(Project::kMaxFrames); ++jt) {
                    bool fok = false;
                    const int frame = jt.key().toInt(&fok);
                    if (fok && frame >= 0) s.compareCanvases[mode][frame] = annotationsFromJson(jt.value().toArray());
                }
            }
            // Layers
            for (const QJsonValue& lv : so.value("layers").toArray()) {
                if (s.layers.size() >= Project::kMaxLayers) break;
                const QJsonObject lo = lv.toObject();
                Layer l;
                l.id = lo.value("id").toString();
                if (l.id.isEmpty()) l.id = QStringLiteral("layer_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
                l.name = lo.value("name").toString();
                l.visible = lo.value("visible").toBool(true);
                l.locked = lo.value("locked").toBool();
                l.opacity = std::clamp(lo.value("opacity").toDouble(1.0), 0.0, 1.0);
                s.layers.append(l);
            }
            s.activeLayerId = so.value("activeLayer").toString();
            sessions.append(s);
        }
        if (!sessions.isEmpty()) {
            currentSession = std::clamp(o.value("currentSession").toInt(0), 0, static_cast<int>(sessions.size()) - 1);
            sources = sessions[currentSession].sources;
            timeline = sessions[currentSession].timeline;
            folders = sessions[currentSession].folders;
        }
        return;
    }

    if (o.value("version").toInt() >= 4) {
        for (const auto& name : o.value("folders").toArray())
            if (!name.toString().trimmed().isEmpty() && !folders.contains(name.toString()) && folders.size() < Project::kMaxFolders)
                folders << name.toString();
        for (const QJsonValue& v : o.value("sources").toArray()) {
            if (sources.size() >= Project::kMaxSources) break;
            const QJsonObject so = v.toObject();
            Source s;
            s.id = so.value("id").toString();
            s.folder = so.value("folder").toString();
            if (!s.folder.isEmpty() && !folders.contains(s.folder)) folders << s.folder;
            if (s.id.isEmpty()) s.id = newSourceId();
            s.media = mediaFromJson(so.value("media").toObject(), dir);
            s.fps = so.value("fps").toDouble(24.0);
            s.frameCount = so.value("frameCount").toInt();
            s.annotations = framesFromJson(so.value("annotations"));
            s.bookmarks = framesFromJson(so.value("keyframes"));
            for (const QJsonValue& t : so.value("tracks").toArray()) s.tracks.append(Track::fromJson(t.toObject()));
            const QJsonObject notes = so.value("notes").toObject();
            for (auto it = notes.begin(); it != notes.end(); ++it) {
                bool ok = false;
                const int frame = it.key().toInt(&ok);
                if (ok && frame >= 0 && !it.value().toString().trimmed().isEmpty()) s.notes[frame] = it.value().toString();
            }
            readNoteTitles(s, so.value("noteTitles").toObject());
            if (so.value("adjust").isObject()) s.adjust = adjust::fromJson(so.value("adjust").toObject());
            if (!(s.fps > 0 && s.fps <= 1000)) s.fps = 24.0;
            // Two sources with one id would make every lookup ambiguous; keep the first.
            if (find(s.id)) s.id = newSourceId();
            sources.append(s);
        }
        const QJsonArray timelines = o.value("timelines").toArray();
        const QJsonObject tl = timelines.isEmpty() ? QJsonObject() : timelines.first().toObject();
        timeline.name = tl.value("name").toString(timeline.name);
        auto readClip = [&](const QJsonObject& co, TimelineClip::Kind kind) {
            TimelineClip c;
            c.kind = kind;
            c.uid = co.value("uid").toString();
            c.sourceId = co.value("source").toString();
            c.in = std::max(0, co.value("in").toInt());
            c.out = co.value("out").toInt(-1);
            c.sourceStart = co.value("sourceStart").toDouble(-1);
            c.sourceEnd = co.value("sourceEnd").toDouble(-1);
            if (c.out >= 0 && c.out < c.in) c.out = c.in;
            if (c.out < -1) c.out = -1;
            c.track = std::clamp(co.value("track").toInt(0), 0, kMaxTracks - 1);
            c.start = co.contains("start") ? std::max<qint64>(-1, co.value("start").toInteger(-1)) : -1;
            c.enabled = co.value("enabled").toBool(true);
            c.link = co.value("link").toString();
            c.name = co.value("name").toString();
            if (const QColor label = QColor::fromString(co.value("color").toString()); label.isValid()) c.color = label;
            c.opacity = std::clamp(co.value("opacity").toDouble(1.0), 0.0, 1.0);
            c.scale = std::clamp(co.value("scale").toDouble(1.0), 0.01, 20.0);
            c.posX = std::clamp(co.value("x").toDouble(0.0), -10.0, 10.0);
            c.posY = std::clamp(co.value("y").toDouble(0.0), -10.0, 10.0);
            c.blend = BlendMode(std::clamp(co.value("blend").toInt(0), 0, int(BlendMode::Difference)));
            if (co.value("adjust").isObject()) c.adjust = adjust::fromJson(co.value("adjust").toObject());
            c.gainDb = std::clamp(co.value("gain").toDouble(0.0), -60.0, 24.0);
            c.muted = co.value("muted").toBool();
            c.fadeIn = std::max(0, co.value("fadeIn").toInt());
            c.fadeOut = std::max(0, co.value("fadeOut").toInt());
            if (c.uid.isEmpty() || timeline.indexOf(c.uid) >= 0) c.uid = TimelineClip::newUid();
            if (find(c.sourceId)) timeline.clips << c;
        };
        if (tl.contains("clips")) {
            for (const QJsonValue& v : tl.value("clips").toArray()) readClip(v.toObject(), TimelineClip::Kind::Video);
            for (const QJsonValue& v : tl.value("audioClips").toArray()) readClip(v.toObject(), TimelineClip::Kind::Audio);
        } else {
            for (const QJsonValue& v : tl.value("sources").toArray()) {
                if (timeline.clips.size() >= Project::kMaxTimelineClips) break;
                if (find(v.toString())) timeline.clips << TimelineClip::of(v.toString());
            }
        }
        // Before 1.1 a clip's sound was simply part of it: make the sound clips once the media is open.
        timeline.linkAudioOnOpen = !tl.contains("audioClips");
        // A link must point at an existing partner of the other kind.
        for (TimelineClip& c : timeline.clips)
            if (const TimelineClip* p = timeline.clip(c.link); !p || p->kind == c.kind) c.link.clear();
        auto readTracks = [&](const char* key, QVector<TrackState>& out) {
            const QJsonArray arr = tl.value(QLatin1String(key)).toArray();
            out.clear();
            for (const QJsonValue& v : arr) {
                if (out.size() >= kMaxTracks) break;
                const QJsonObject o = v.toObject();
                TrackState t;
                t.name = o.value("name").toString();
                t.visible = o.value("visible").toBool(true);
                t.locked = o.value("locked").toBool();
                t.solo = o.value("solo").toBool();
                t.gainDb = std::clamp(o.value("gain").toDouble(0.0), -60.0, 24.0);
                out << t;
            }
            if (out.isEmpty()) out << TrackState{};
        };
        readTracks("videoTracks", timeline.videoTracks);
        readTracks("audioTracks", timeline.audioTracks);
        readTracks("noteTracks", timeline.noteTracks);
        for (const TimelineClip& c : timeline.clips)
            while (timeline.tracks(c.kind).size() <= c.track) timeline.tracks(c.kind) << TrackState{};
        timeline.width = std::clamp(tl.value("width").toInt(0), 0, 16384);
        timeline.height = std::clamp(tl.value("height").toInt(0), 0, 16384);
        if (timeline.width <= 0 || timeline.height <= 0) timeline.width = timeline.height = 0;
        timeline.fps = tl.value("fps").toDouble(sources.isEmpty() ? 24.0 : sources.first().fps);
        if (!(timeline.fps > 0 && timeline.fps <= 1000)) timeline.fps = 24.0;
        timeline.loopEnabled = tl.value("loopEnabled").toBool();
        timeline.loopIn = tl.value("loopIn").toInt();
        timeline.loopOut = tl.value("loopOut").toInt();
        ensureSession();  // wrap legacy single-timeline project into a session
        return;
    }

    // v3 .frvm or legacy Electron .json: a single clip.
    Source s;
    s.id = newSourceId();
    s.fps = o.value("fps").toDouble(24.0);
    if (s.fps <= 0) s.fps = 24.0;
    s.annotations = framesFromJson(o.value("annotations"));
    s.bookmarks = framesFromJson(o.value("keyframes"));
    if (o.contains("media")) {
        s.media = mediaFromJson(o.value("media").toObject(), dir);
    } else {
        s.media.fileName = o.value("videoFileName").toString();
        const QJsonObject seq = o.value("imageSequence").toObject();
        if (o.value("mode").toString() == "imageSequence" && !seq.isEmpty()) {
            s.media.kind = MediaRef::Kind::ImageSequence;
            QString relocated;
            for (const QJsonValue& v : seq.value("frames").toArray()) {
                if (s.media.frames.size() >= Project::kMaxFrames) break;
                const QString frame = resolvePath(v.toString(), QString(), dir, &relocated);
                if (!frame.isEmpty()) s.media.frames << frame;
            }
            s.media.width = seq.value("width").toInt();
            s.media.height = seq.value("height").toInt();
        } else if (!s.media.fileName.isEmpty()) {
            s.media.kind = MediaRef::Kind::Video;
            s.media.path = resolvePath(QString(), s.media.fileName, dir);
        }
    }
    sources.append(s);
    timeline.clips << TimelineClip::of(s.id);
    timeline.linkAudioOnOpen = true;
    timeline.fps = s.fps;
    timeline.loopEnabled = o.value("loopEnabled").toBool();
    timeline.loopIn = o.value("loopIn").toInt();
    timeline.loopOut = o.value("loopOut").toInt();
    ensureSession();  // wrap legacy single-source project into a session
}

bool Project::save(const QString& path, QString* error) const
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = f.errorString();
        return false;
    }
    f.write(QJsonDocument(toJson(path)).toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        if (error) *error = f.errorString();
        return false;
    }
    return true;
}

bool Project::load(const QString& path, QString* error)
{
    // Memory grows roughly linearly with the file (about 8x; kMaxProjectBytes bounds it near 2 GB).
    // When an allocation fails -- low memory, or a per-process limit -- refuse the project instead
    // of letting std::bad_alloc terminate the application.
    try {
        return loadUnguarded(path, error);
    } catch (const std::bad_alloc&) {
        *this = Project();
        if (error) *error = L("Not enough memory to open this project.", "이 프로젝트를 열기에 메모리가 부족합니다.");
        return false;
    }
}

bool Project::loadUnguarded(const QString& path, QString* error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = f.errorString();
        return false;
    }
    if (f.size() > kMaxProjectBytes) {
        if (error) *error = L("Project file is too large.", "프로젝트 파일이 너무 큽니다.");
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!doc.isObject()) {
        if (error) *error = L("Invalid project file: %1", "프로젝트 파일 형식이 올바르지 않습니다: %1").arg(pe.errorString());
        return false;
    }
    const QJsonObject o = doc.object();
    const int version = o.value("version").toInt(0);
    const bool hasSessions = o.value("sessions").isArray();
    const bool hasSources = o.value("sources").isArray();
    const bool hasLegacy = o.contains("media") || o.contains("videoFileName") || o.contains("imageSequence")
                        || o.contains("annotations") || o.contains("keyframes");
    // An unrelated JSON object used to fall through to the v3 reader and fabricate a phantom
    // source; a future format would be silently misread. Validate the shape first.
    if (version > kFormatVersion) {
        if (error) *error = L("This project was made with a newer CHARONOS version.", "이 프로젝트는 더 새로운 CHARONOS 버전에서 만들어졌습니다.");
        return false;
    }
    if (version >= 8) {
        const bool emptySessions = hasSessions && o.value("sessions").toArray().isEmpty();
        // A v8 save made without a session still writes the v7-style sources/timelines; accept
        // it as a single-session file. A v8 object with neither sessions nor sources is corrupt.
        if ((!hasSessions && !hasSources) || (emptySessions && !hasSources)) {
            if (error) *error = L("Invalid project file: no sessions.", "프로젝트 파일 형식이 올바르지 않습니다: 세션이 없습니다.");
            return false;
        }
    }
    if (version >= 4 && version < 8 && !hasSources) {
        if (error) *error = L("Invalid project file: no sources.", "프로젝트 파일 형식이 올바르지 않습니다: 소스가 없습니다.");
        return false;
    }
    if (version >= 3 && version < 4 && !hasLegacy && !hasSources) {
        if (error) *error = L("Invalid project file.", "프로젝트 파일 형식이 올바르지 않습니다.");
        return false;
    }
    if (version < 3 && !hasLegacy && !hasSources && !hasSessions) {
        if (error) *error = L("Not a CHARONOS project.", "CHARONOS 프로젝트가 아닙니다.");
        return false;
    }
    fromJson(o, path);
    if (sessions.isEmpty() && sources.isEmpty()) {
        if (error) *error = L("Invalid project file: empty project.", "프로젝트 파일 형식이 올바르지 않습니다: 빈 프로젝트.");
        return false;
    }
    migrateLayers();
    return true;
}

void Project::migrateLayers()
{
    ensureSession();
    for (Session& s : sessions) {
        layers::ensure(s);
        // Duplicate ids make visibility ambiguous: the first layer wins in Session::layer().
        // Give later duplicates a fresh id, but leave annotation ids alone: an id shared by two
        // layers always resolved to the first one, so its drawings must stay there.
        QSet<QString> seen;
        QVector<Layer> unique;
        unique.reserve(s.layers.size());
        for (Layer l : s.layers) {
            if (l.id.isEmpty() || seen.contains(l.id))
                l.id = QStringLiteral("layer_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
            seen.insert(l.id);
            unique.append(l);
        }
        s.layers = unique;
        if (s.activeLayerId.isEmpty() || !s.layer(s.activeLayerId))
            s.activeLayerId = s.layers.isEmpty() ? QString() : s.layers.first().id;
        // Annotations saved before layers were wired to drawings, or carrying a stale layer id,
        // are assigned to the bottom-most (default) layer without touching geometry/colour/frame.
        // The stack is top-first, so the default layer is constLast().
        const QString fallback = s.layers.isEmpty() ? layers::defaultId() : s.layers.constLast().id;
        for (Source& src : s.sources) {
            for (auto& [frame, list] : src.annotations)
                for (Annotation& a : list)
                    if (a.layerId.isEmpty() || !s.layer(a.layerId)) a.layerId = fallback;
        }
        for (auto& canvas : s.compareCanvases)
            for (auto& [frame, list] : canvas)
                for (Annotation& a : list)
                    if (a.layerId.isEmpty() || !s.layer(a.layerId)) a.layerId = fallback;
    }
    if (currentSession >= 0 && currentSession < sessions.size()) {
        sources = sessions[currentSession].sources;
        timeline = sessions[currentSession].timeline;
        folders = sessions[currentSession].folders;
    }
}
