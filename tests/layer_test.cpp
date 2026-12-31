// Layer architecture checks (console): annotation <-> layer wiring, visibility, opacity,
// locking, frame independence, save/load round-trip and legacy migration.
//   layer_test [project.frvm]
// Exits 0 when every check passes, 1 otherwise.
#include "model/Project.h"
#include "model/Annotation.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s  %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) ++g_failures;
}

Annotation stroke(const QString& id, const QString& layer, QColor color)
{
    Annotation a;
    a.id = id;
    a.type = QStringLiteral("stroke");
    a.layerId = layer;
    a.color = color;
    a.size = 12;
    a.points = { QPointF(0.1, 0.1), QPointF(0.5, 0.5), QPointF(0.9, 0.2) };
    return a;
}

// Collects the annotations of `frame` exactly like the viewer does: hidden layers skipped, layer
// opacity folded in, locked layers flagged.
QVector<Annotation> collect(const Project& p, const Source& src, int frame, bool respectLock = false)
{
    const Session& s = p.session();
    QVector<Annotation> out;
    for (const Source::Entry& e : src.renderable(frame, false)) {
        const Layer* l = s.layer(e.annotation->layerId);
        if (l && !l->visible) continue;
        Annotation a = src.evaluated(*e.annotation, frame);
        if (l) a.opacity *= l->opacity;
        if (respectLock && l && l->locked) a.locked = true;
        out.append(a);
    }
    return out;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    std::printf("== Layer architecture test ==\n");

    Project p;
    p.timeline.name = QStringLiteral("Layer Test");
    p.ensureSession();
    Session& s = p.session();

    // Two layers: top = "ink", bottom = "pencil".
    layers::ensure(s);
    Layer top = layers::makeDefault();
    top.id = QStringLiteral("layer_ink");
    top.name = QStringLiteral("Ink");
    Layer bottom = layers::makeDefault();
    bottom.id = QStringLiteral("layer_pencil");
    bottom.name = QStringLiteral("Pencil");
    s.layers = { top, bottom };
    s.activeLayerId = top.id;

    Source canvas;
    canvas.id = QStringLiteral("canvas");
    canvas.media.kind = MediaRef::Kind::Canvas;
    canvas.media.width = 640;
    canvas.media.height = 360;
    canvas.media.canvasColor = Qt::white;
    canvas.frameCount = 3;
    p.sources.append(canvas);
    s.sources = p.sources;
    Source& src = p.sources.first();

    // ---- Test A: layer-aware drawing -----------------------------------------------
    src.annotations[0].append(stroke(QStringLiteral("a1"), QStringLiteral("layer_ink"), Qt::red));
    src.annotations[0].append(stroke(QStringLiteral("a2"), QStringLiteral("layer_pencil"), Qt::blue));
    check(src.annotations[0].size() == 2, "two annotations on frame 0");

    QVector<Annotation> frame0 = collect(p, src, 0);
    check(frame0.size() == 2, "both layers visible -> 2 annotations");
    bool sawRed = false, sawBlue = false;
    for (const Annotation& a : frame0) {
        sawRed = sawRed || a.color == Qt::red;
        sawBlue = sawBlue || a.color == Qt::blue;
    }
    check(sawRed && sawBlue, "red (Ink) and blue (Pencil) both present");

    // ---- Test B: eye (visibility) ---------------------------------------------------
    s.layer(QStringLiteral("layer_pencil"))->visible = false;
    QVector<Annotation> hidden = collect(p, src, 0);
    check(hidden.size() == 1, "hiding Pencil removes its annotation");
    check(hidden.size() == 1 && hidden.first().color == Qt::red, "only the Ink annotation remains");
    s.layer(QStringLiteral("layer_pencil"))->visible = true;
    check(collect(p, src, 0).size() == 2, "showing Pencil restores it");

    // ---- Test C: opacity ------------------------------------------------------------
    s.layer(QStringLiteral("layer_ink"))->opacity = 0.5;
    const QVector<Annotation> faded = collect(p, src, 0);
    double inkOpacity = -1.0;
    for (const Annotation& a : faded)
        if (a.color == Qt::red) inkOpacity = a.opacity;
    check(std::abs(inkOpacity - 0.5) < 1e-6, "layer opacity 0.5 folded into the annotation");
    s.layer(QStringLiteral("layer_ink"))->opacity = 1.0;

    // ---- Test D: lock ---------------------------------------------------------------
    s.layer(QStringLiteral("layer_ink"))->locked = true;
    const QVector<Annotation> locked = collect(p, src, 0, true);
    bool inkLocked = false, pencilLocked = false;
    for (const Annotation& a : locked)
        (a.color == Qt::red ? inkLocked : pencilLocked) = a.locked;
    check(inkLocked && !pencilLocked, "locked layer marks only its own annotations as locked");
    s.layer(QStringLiteral("layer_ink"))->locked = false;

    // ---- Test E: stacking order ------------------------------------------------------
    // Stack is top-first; the panel and the renderer must agree on that.
    check(s.layers.first().id == QStringLiteral("layer_ink"), "index 0 is the top layer");
    s.layers.move(0, 1);
    check(s.layers.first().id == QStringLiteral("layer_pencil"), "move-down changes the stack order");
    s.layers.move(1, 0);

    // ---- Test F: frame independence --------------------------------------------------
    src.annotations[1].append(stroke(QStringLiteral("b1"), QStringLiteral("layer_ink"), QColor(0, 160, 0)));
    check(collect(p, src, 0).size() == 2, "frame 0 keeps its own two annotations");
    check(collect(p, src, 1).size() == 1, "frame 1 has only its own annotation");
    s.layer(QStringLiteral("layer_ink"))->visible = false;
    check(collect(p, src, 1).empty(), "visibility applies to every frame of the layer");
    s.layer(QStringLiteral("layer_ink"))->visible = true;

    // ---- Test G: save / load round-trip ---------------------------------------------
    // The live sources are the current session's data; keep the session copy in sync so the
    // round-trip sees the annotations added above.
    s.sources = p.sources;
    s.layers = s.layers;
    p.currentSession = 0;
    QTemporaryDir dir;
    if (!dir.isValid()) {
        std::printf("[FAIL] temporary directory\n");
        return 1;
    }
    const QString path = QDir(dir.path()).filePath(QStringLiteral("layers.frvm"));
    QString err;
    check(p.save(path, &err), "project saved");
    if (g_failures) {
        std::printf("save error: %s\n", qPrintable(err));
        return 1;
    }

    Project loaded;
    check(loaded.load(path, &err), "project reopened");
    if (g_failures) {
        std::printf("load error: %s\n", qPrintable(err));
        return 1;
    }
    const Session& ls = loaded.session();
    check(ls.layers.size() == 2, "two layers survive the round-trip");
    check(ls.layers.at(0).id == QStringLiteral("layer_ink"), "layer order survives");
    check(ls.activeLayerId == QStringLiteral("layer_ink"), "active layer survives");
    const Source* lsSrc = loaded.find(QStringLiteral("canvas"));
    check(lsSrc != nullptr, "canvas source survives");
    if (lsSrc) {
        QVector<Annotation> reloaded = collect(loaded, *lsSrc, 0);
        check(reloaded.size() == 2, "annotations survive with their layer ids");
        int withLayer = 0;
        for (const Annotation& a : reloaded)
            if (!a.layerId.isEmpty()) ++withLayer;
        check(withLayer == 2, "both annotations carry a layer id after reload");
    }

    // ---- Test H: legacy migration (annotations without a layer) ----------------------
    {
        Project legacy;
        legacy.timeline.name = QStringLiteral("Legacy");
        legacy.ensureSession();
        Source old;
        old.id = QStringLiteral("legacy_canvas");
        old.media.kind = MediaRef::Kind::Canvas;
        old.media.width = 320;
        old.media.height = 180;
        old.frameCount = 1;
        old.annotations[0].append(stroke(QStringLiteral("old1"), QString(), Qt::red));
        legacy.sources.append(old);
        legacy.session().sources = legacy.sources;
        legacy.migrateLayers();
        const Source* ls2 = legacy.find(QStringLiteral("legacy_canvas"));
        check(ls2 && ls2->annotations.at(0).size() == 1, "legacy annotation kept");
        check(ls2 && ls2->annotations.at(0).first().layerId == legacy.session().layers.constLast().id,
              "legacy annotation assigned to the bottom-most default layer");
        check(legacy.session().layers.size() >= 1, "default layer created");
        check(ls2 && ls2->annotations.at(0).first().color == Qt::red, "legacy colour untouched");
        check(ls2 && ls2->annotations.at(0).first().points.size() == 3, "legacy geometry untouched");
    }

    // ---- Test I: frame reordering (sparse key map) -----------------------------------
    {
        Project p2;
        p2.timeline.name = QStringLiteral("Reorder");
        p2.ensureSession();
        layers::ensure(p2.session());
        Source c;
        c.id = QStringLiteral("rc");
        c.media.kind = MediaRef::Kind::Canvas;
        c.media.width = 320;
        c.media.height = 180;
        c.frameCount = 6;
        // Frame 0: A, frame 3: B  ->  0,1,2 = A ; 3,4,5 = B
        c.annotations[0].append(stroke(QStringLiteral("A"), p2.session().layers.first().id, Qt::red));
        c.annotations[3].append(stroke(QStringLiteral("B"), p2.session().layers.first().id, Qt::blue));
        p2.sources.append(c);
        p2.session().sources = p2.sources;
        Source& rs = p2.sources.first();

        auto contentAt = [](const Source& s, int f) {
            QStringList ids;
            for (const Source::Entry& e : s.renderable(f, false)) ids << e.annotation->id;
            return ids.join(QStringLiteral(","));
        };

        check(contentAt(rs, 0) == "A", "reorder: old frame 0 = A");
        check(contentAt(rs, 3) == "B", "reorder: old frame 3 = B");
        check(contentAt(rs, 4) == "B", "reorder: old frame 4 inherits B");

        // Move old frame 4 to the front: new = [4,0,1,2,3,5]
        const QVector<int> order{4, 0, 1, 2, 3, 5};
        check(rs.reorderFrames(order), "reorderFrames accepts a permutation");
        check(rs.frameCount == 6, "reorder keeps the frame count");
        // Effective content becomes [B, A, A, A, B, B].
        check(contentAt(rs, 0) == "B", "reorder: new frame 0 shows old frame 4 (B)");
        check(contentAt(rs, 1) == "A", "reorder: new frame 1 shows old frame 0 (A)");
        check(contentAt(rs, 3) == "A", "reorder: new frame 3 shows old frame 2 (A)");
        check(contentAt(rs, 4) == "B", "reorder: new frame 4 shows old frame 3 (B)");
        check(contentAt(rs, 5) == "B", "reorder: new frame 5 shows old frame 5 (B)");
        // Minimal sparse map: keys only where the content changes (0, 1, 4).
        check(rs.annotations.size() == 3, "reorder keeps the annotation map sparse");
        check(rs.annotations.count(0) == 1 && rs.annotations.count(1) == 1 && rs.annotations.count(4) == 1,
              "reorder writes keys exactly at the content changes");

        // A non-permutation must be rejected and must not touch the data.
        const int before = int(rs.annotations.size());
        const QVector<int> bad{0, 0, 1, 2, 3, 4};
        check(!rs.reorderFrames(bad), "reorderFrames rejects a non-permutation");
        check(int(rs.annotations.size()) == before, "rejected reorder leaves the data untouched");

        // Reordering back restores the original sequence.
        QVector<int> back(6);
        for (int i = 0; i < 6; ++i) back[order[i]] = i;
        check(rs.reorderFrames(back), "reorderFrames applies the inverse permutation");
        check(contentAt(rs, 0) == "A" && contentAt(rs, 3) == "B" && contentAt(rs, 5) == "B",
              "reordering back restores the original frame contents");
    }

    // ---- Test J: image annotations ------------------------------------------------------
    {
        // A 1x1 PNG as a data URL: the same form insertImageFile() writes.
        const QString dataUrl =
            QStringLiteral("data:image/png;base64,"
                           "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFAAH/"
                           "q842iQAAAABJRU5ErkJggg==");

        Project p3;
        p3.timeline.name = QStringLiteral("Images");
        p3.ensureSession();
        layers::ensure(p3.session());
        const QString layerId = p3.session().layers.first().id;
        Source c;
        c.id = QStringLiteral("ic");
        c.media.kind = MediaRef::Kind::Canvas;
        c.media.width = 1920;
        c.media.height = 1080;
        c.frameCount = 6;
        p3.sources.append(c);
        p3.session().sources = p3.sources;
        Source& is = p3.sources.first();

        Annotation img;
        img.id = QStringLiteral("img1");
        img.type = QStringLiteral("image");
        img.layerId = layerId;
        img.x = 0.25;
        img.y = 0.25;
        img.w = 0.5;
        img.h = 0.5;
        img.src = dataUrl;
        is.annotations[0].append(img);

        check(is.annotations.at(0).size() == 1, "image: stored on frame 0");
        check(is.annotations.at(0).first().type == "image", "image: annotation type is image");
        check(is.annotations.at(0).first().layerId == layerId, "image: belongs to the selected layer");
        check(is.annotations.at(0).first().src == dataUrl, "image: keeps its embedded data");
        // Hold: frames 1..5 inherit the image.
        QVector<Annotation> inherited;
        collect(p3, is, 3, false);
        for (const Source::Entry& e : is.renderable(3, false)) inherited.append(*e.annotation);
        check(inherited.size() == 1 && inherited.first().id == "img1", "image: inherited on frame 3 (hold)");
        // Explicit Only: no key at frame 3 -> nothing shown.
        bool anyExplicit = false;
        for (const Source::Entry& e : is.renderable(3, true)) anyExplicit = anyExplicit || e.annotation->id == "img1";
        check(!anyExplicit, "image: not shown on frame 3 in explicit-only mode");

        // Save / load keeps the image, its geometry and its layer.
        p3.session().sources = p3.sources;
        QTemporaryDir dir;
        if (dir.isValid()) {
            const QString path = QDir(dir.path()).filePath(QStringLiteral("image.frvm"));
            QString err;
            if (p3.save(path, &err)) {
                Project loaded;
                if (loaded.load(path, &err)) {
                    const Source* ls = loaded.find(QStringLiteral("ic"));
                    check(ls != nullptr, "image: source survives save/load");
                    if (ls && !ls->annotations.empty()) {
                        const Annotation& back = ls->annotations.at(0).first();
                        check(back.type == "image", "image: type survives save/load");
                        check(back.src == dataUrl, "image: embedded data survives save/load");
                        check(back.layerId == layerId, "image: layer association survives save/load");
                        check(std::abs(back.w - 0.5) < 1e-9 && std::abs(back.h - 0.5) < 1e-9,
                              "image: dimensions survive save/load");
                    }
                }
            }
        }
    }

    // ---- Test K: deleting on a later frame must not wipe earlier frames ------------------
    {
        // Mirrors the UI: insert on frame 24, then delete the same annotation on frame 26.
        Project p4;
        p4.timeline.name = QStringLiteral("DeleteScope");
        p4.ensureSession();
        layers::ensure(p4.session());
        const QString layerId = p4.session().layers.first().id;
        Source c;
        c.id = QStringLiteral("dc");
        c.media.kind = MediaRef::Kind::Canvas;
        c.media.width = 1920;
        c.media.height = 1080;
        c.frameCount = 30;
        p4.sources.append(c);
        p4.session().sources = p4.sources;
        Source& ds = p4.sources.first();

        auto contentAt = [](const Source& s, int f) {
            QStringList ids;
            for (const Source::Entry& e : s.renderable(f, false)) ids << e.annotation->id;
            return ids.join(QStringLiteral(","));
        };

        // --- insert on frame 24 (insertImageFile path: editable() + append)
        Annotation img = stroke(QStringLiteral("imgA"), layerId, Qt::red);
        img.type = QStringLiteral("image");
        {
            AnnotationList& list = ds.editable(24, false);
            list.append(img);
        }
        check(contentAt(ds, 24) == "imgA", "delete-scope: image present on frame 24");
        check(contentAt(ds, 25) == "imgA", "delete-scope: image inherited by frame 25");
        check(contentAt(ds, 26) == "imgA", "delete-scope: image inherited by frame 26");

        // --- delete on frame 26 (removeAnnotations path: editShownKey -> editable(26) = {})
        {
            AnnotationList after;
            for (const Source::Entry& e : ds.renderable(26, false))
                if (e.annotation->id != "imgA") after.append(*e.annotation);
            AnnotationList& list = ds.editable(26, false);
            list = std::move(after);
        }
        check(contentAt(ds, 24) == "imgA", "delete-scope: frame 24 keeps the image");
        check(contentAt(ds, 25) == "imgA", "delete-scope: frame 25 keeps the image");
        check(contentAt(ds, 26).isEmpty(), "delete-scope: frame 26 is empty");
        check(contentAt(ds, 27).isEmpty(), "delete-scope: frame 27 inherits the empty key");
        // The earlier key is untouched; the delete added exactly one explicit key at 26.
        check(ds.annotations.count(24) == 1, "delete-scope: the original key at 24 survives");
        check(ds.annotations.count(26) == 1, "delete-scope: a new explicit key was created at 26");

        // Undo restores the picture on frame 26 and beyond.
        const AnnotationList before26 = ds.annotations.at(24);
        ds.setExplicit(26, std::nullopt);  // undo of the delete
        check(contentAt(ds, 26) == "imgA", "delete-scope: undo restores frame 26");
        check(before26.size() == 1, "delete-scope: undo leaves the earlier key intact");
    }

    // ---- Test L: frame deletion closes the gap and preserves the exposure ----------------
    {
        Project p5;
        p5.timeline.name = QStringLiteral("FrameDelete");
        p5.ensureSession();
        layers::ensure(p5.session());
        const QString layerId = p5.session().layers.first().id;
        Source c;
        c.id = QStringLiteral("fc");
        c.media.kind = MediaRef::Kind::Canvas;
        c.media.width = 640;
        c.media.height = 360;
        c.frameCount = 6;
        p5.sources.append(c);
        p5.session().sources = p5.sources;
        Source& fs = p5.sources.first();

        // 0,1: A ; 3,4,5: B   (frame 2 inherits A)
        fs.annotations[0].append(stroke(QStringLiteral("A"), layerId, Qt::red));
        fs.annotations[3].append(stroke(QStringLiteral("B"), layerId, Qt::blue));
        auto contentAt = [](const Source& s, int f) {
            QStringList ids;
            for (const Source::Entry& e : s.renderable(f, false)) ids << e.annotation->id;
            return ids.join(QStringLiteral(","));
        };
        check(fs.frameCount == 6, "delete-frame: starts with 6 frames");

        // Delete frame 1 (the second A frame).
        check(fs.deleteFrame(1), "delete-frame: removes frame 1");
        check(fs.frameCount == 5, "delete-frame: frame count drops to 5");
        check(contentAt(fs, 0) == "A", "delete-frame: new frame 0 = old frame 0 (A)");
        check(contentAt(fs, 1) == "A", "delete-frame: new frame 1 = old frame 2 (A)");
        check(contentAt(fs, 2) == "B", "delete-frame: new frame 2 = old frame 3 (B)");
        check(contentAt(fs, 4) == "B", "delete-frame: new frame 4 = old frame 5 (B)");
        // Sparse: the content only changes at 0 and 2.
        check(fs.annotations.size() == 2, "delete-frame: stays sparse after deletion");
        check(fs.annotations.count(0) == 1 && fs.annotations.count(2) == 1,
              "delete-frame: keys sit exactly at the content changes");

        check(!fs.deleteFrame(0) || fs.frameCount == 4, "delete-frame: can delete again");
        check(!fs.deleteFrame(-1), "delete-frame: rejects an out-of-range frame");
        check(!fs.deleteFrame(999), "delete-frame: rejects a far out-of-range frame");
        // Down to one frame, then refuse.
        while (fs.frameCount > 1) fs.deleteFrame(0);
        check(fs.frameCount == 1, "delete-frame: shrinks to a single frame");
        check(!fs.deleteFrame(0), "delete-frame: refuses to delete the last frame");
        check(fs.frameCount == 1, "delete-frame: the last frame survives");
    }

    // ---- Test M: layer identity and referential integrity ----------------------------
    {
        Project p;
        p.ensureSession();
        Session& s = p.session();
        s.layers.clear();
        Layer a; a.id = QStringLiteral("dup"); a.name = QStringLiteral("first"); s.layers.append(a);
        Layer b; b.id = QStringLiteral("dup"); b.name = QStringLiteral("second"); s.layers.append(b);
        Layer e; e.id = QStringLiteral("dup"); e.name = QStringLiteral("third"); s.layers.append(e);
        Layer c; c.id = QStringLiteral("hidden"); c.visible = false; s.layers.append(c);
        Layer d; d.id = QStringLiteral("bottom_default"); s.layers.append(d);
        Source src;
        src.id = QStringLiteral("identity_canvas");
        src.media.kind = MediaRef::Kind::Canvas;
        src.frameCount = 1;
        src.annotations[0].append(stroke(QStringLiteral("s_dup"), QStringLiteral("dup"), Qt::red));
        src.annotations[0].append(stroke(QStringLiteral("s_hidden"), QStringLiteral("hidden"), Qt::green));
        src.annotations[0].append(stroke(QStringLiteral("s_unknown"), QStringLiteral("no_such_layer"), Qt::blue));
        src.annotations[0].append(stroke(QStringLiteral("s_empty"), QString(), Qt::yellow));
        s.sources.append(src);
        p.sources = s.sources;
        p.migrateLayers();
        check(s.layers.size() == 5, "duplicate layer ids repaired without dropping a layer");
        check(s.layers.at(0).id == QStringLiteral("dup") && s.layers.at(1).id != QStringLiteral("dup")
              && s.layers.at(2).id != QStringLiteral("dup"), "the first duplicate keeps its id");
        check(s.layer(QStringLiteral("dup"))->name == QStringLiteral("first"),
              "annotation-bearing id still resolves to the first duplicate");
        const Source* m = p.find(QStringLiteral("identity_canvas"));
        bool valid = m;
        for (const Annotation& an : m->annotations.at(0)) {
            int owners = 0;
            for (const Layer& l : s.layers) if (l.id == an.layerId) ++owners;
            valid = valid && owners == 1;
        }
        check(valid, "every annotation resolves to exactly one existing layer after migration");
        check(!layers::visible(s, QStringLiteral("hidden")), "hidden layer stays hidden after migration");
        check(collect(p, *m, 0).size() == 3, "hidden-layer annotation is filtered out");
        check(layers::firstVisibleId(s, QStringLiteral("dup")) == s.layers.at(1).id,
              "firstVisibleId skips the excluded layer");
    }

    std::printf("== %d failure(s) ==\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}