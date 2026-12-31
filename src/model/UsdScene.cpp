#include "model/UsdScene.h"

#include "model/SceneAnimator3D.h"
#include "model/UsdaReader.h"

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

using usda::Attribute;
using usda::Prim;
using usda::Stage;

constexpr qsizetype kMaxPoints = 4'000'000;

QVector<QVector3D> vec3s(const QByteArray& text)
{
    const QVector<double> d = usda::numbers(text);
    QVector<QVector3D> out(d.size() / 3);
    for (qsizetype i = 0; i < out.size(); ++i) out[i] = QVector3D(float(d[3 * i]), float(d[3 * i + 1]), float(d[3 * i + 2]));
    return out;
}

QVector<QVector2D> vec2s(const QByteArray& text)
{
    const QVector<double> d = usda::numbers(text);
    QVector<QVector2D> out(d.size() / 2);
    for (qsizetype i = 0; i < out.size(); ++i) out[i] = QVector2D(float(d[2 * i]), float(d[2 * i + 1]));
    return out;
}

QVector<QQuaternion> quats(const QByteArray& text)  // USD writes (real, i, j, k)
{
    const QVector<double> d = usda::numbers(text);
    QVector<QQuaternion> out(d.size() / 4);
    for (qsizetype i = 0; i < out.size(); ++i)
        out[i] = QQuaternion(float(d[4 * i]), float(d[4 * i + 1]), float(d[4 * i + 2]), float(d[4 * i + 3]));
    return out;
}

QVector<QMatrix4x4> matrices(const QByteArray& text)  // row-vector matrices -> column-vector
{
    const QVector<double> d = usda::numbers(text);
    QVector<QMatrix4x4> out(d.size() / 16);
    for (qsizetype i = 0; i < out.size(); ++i) {
        float f[16];
        for (int k = 0; k < 16; ++k) f[k] = float(d[16 * i + k]);
        out[i] = QMatrix4x4(f).transposed();
    }
    return out;
}

// USD colour values are linear; the viewport shades in display (sRGB) values like its textures.
QVector3D displayFromLinear(const QVector3D& c)
{
    auto f = [](float v) {
        v = std::clamp(v, 0.f, 1.f);
        return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f;
    };
    return QVector3D(f(c.x()), f(c.y()), f(c.z()));
}

// A property found on the prim or, for inherited skel / material properties, on an ancestor.
const Prim* findUp(const Prim* p, const std::function<bool(const Prim*)>& has)
{
    for (; p; p = p->parent)
        if (has(p)) return p;
    return nullptr;
}

struct Builder {
    const Stage& st;
    const UsdTextureLoader& loadTexture;
    SceneAnimator3D anim;
    QVector<Material3D> materials;
    QHash<QString, int> materialIndex;  // material prim path (or display color key) -> index
    QHash<QString, int> nodeIndex;      // prim path -> xform node
    QHash<QString, int> skeletonIndex;  // Skeleton prim path -> index
    QSet<double> sampleTimes;
    QVector<QVector2D> uvs;
    QVector<uint32_t> smoothGroups;
    QMap<int, QVector<uint32_t>> trianglesByMaterial;
    uint32_t groupCounter = 0;
    QStringList warnings;
    bool motion = false;
    bool anyBinding = false;  // some mesh names its material

    Builder(const Stage& s, const UsdTextureLoader& t) : st(s), loadTexture(t) {}

    void noteSamples(const QList<double>& keys)
    {
        if (keys.size() > 1) motion = true;
        for (double k : keys) sampleTimes.insert(k);
    }

    // ---- transforms ----
    int node(const Prim* p)
    {
        if (!p || p->path == QLatin1String("/")) return -1;
        auto it = nodeIndex.constFind(p->path);
        if (it != nodeIndex.constEnd()) return it.value();
        const int parent = node(p->parent);
        anim3d::XformNode n;
        n.path = p->path;
        n.parent = parent;
        QStringList order;
        if (const Attribute* a = p->attr(QStringLiteral("xformOpOrder"))) order = usda::strings(a->value);
        if (order.isEmpty()) {  // ops written without an order: translate, rotate, scale
            static const char* kCanonical[] = { "xformOp:translate", "xformOp:rotateXYZ", "xformOp:rotateX", "xformOp:rotateY",
                                                "xformOp:rotateZ", "xformOp:orient", "xformOp:scale", "xformOp:transform" };
            for (const char* c : kCanonical)
                if (p->attributes.contains(QLatin1String(c))) order << QLatin1String(c);
        }
        for (QString name : order) {
            if (name == QLatin1String("!resetXformStack!")) {
                n.resetsStack = true;
                n.ops.clear();
                continue;
            }
            anim3d::XformOp op;
            if (name.startsWith(QLatin1String("!invert!"))) {
                op.invert = true;
                name = name.mid(8);
            }
            const Attribute* a = p->attr(name);
            if (!a) continue;
            const QString kind = name.section(QLatin1Char(':'), 1, 1);
            if (kind == QLatin1String("translate")) op.kind = anim3d::XformOp::Translate;
            else if (kind == QLatin1String("scale")) op.kind = anim3d::XformOp::Scale;
            else if (kind == QLatin1String("rotateX")) op.kind = anim3d::XformOp::RotateX;
            else if (kind == QLatin1String("rotateY")) op.kind = anim3d::XformOp::RotateY;
            else if (kind == QLatin1String("rotateZ")) op.kind = anim3d::XformOp::RotateZ;
            else if (kind == QLatin1String("orient")) op.kind = anim3d::XformOp::Orient;
            else if (kind == QLatin1String("transform")) op.kind = anim3d::XformOp::Transform;
            else if (kind.startsWith(QLatin1String("rotate")) && kind.size() == 9) {
                op.kind = anim3d::XformOp::RotateEuler;
                for (int k = 0; k < 3; ++k) op.axes[k] = kind[6 + k].toLatin1() - 'X';
                if (std::any_of(op.axes.begin(), op.axes.end(), [](int x) { return x < 0 || x > 2; })) continue;
            } else {
                continue;
            }
            if (a->hasDefault) op.value = usda::numbers(a->value);
            for (auto s = a->samples.cbegin(); s != a->samples.cend(); ++s) op.samples.insert(s.key(), usda::numbers(s.value()));
            noteSamples(op.samples.keys());
            n.ops.append(std::move(op));
        }
        anim.nodes.append(std::move(n));
        const int idx = int(anim.nodes.size()) - 1;
        nodeIndex.insert(p->path, idx);
        return idx;
    }

    // ---- materials ----
    QVector3D displayColor(const Prim& mesh, bool* found)
    {
        *found = false;
        const Attribute* a = mesh.attr(QStringLiteral("primvars:displayColor"));
        if (!a || !a->hasDefault) return {};
        const QVector<QVector3D> c = vec3s(a->value);
        if (c.isEmpty()) return {};
        QVector3D avg;
        for (const QVector3D& v : c) avg += v;
        *found = true;
        return avg / float(c.size());
    }

    // Follows an input's connection through material interface inputs; returns the shader prim
    // and output it ends on, or null when the input has a plain value.
    const Prim* follow(const Prim* prim, const QString& input, QString* output = nullptr, int depth = 0)
    {
        if (!prim || depth > 8) return nullptr;
        const Attribute* a = prim->attr(input);
        if (!a || a->connections.isEmpty()) return nullptr;
        const QString target = a->connections.first();
        const Prim* t = st.find(usda::primPathOf(target));
        const QString prop = usda::propertyOf(target);
        if (t && prop.startsWith(QLatin1String("inputs:")) && t->typeName != QLatin1String("Shader"))
            return follow(t, prop, output, depth + 1);  // a Material's interface input
        if (output) *output = prop;
        return t;
    }

    const Prim* surfaceShader(const Prim* mat)
    {
        if (const Prim* s = follow(mat, QStringLiteral("outputs:surface"))) return s;
        // No surface connection: the first UsdPreviewSurface under the material.
        std::function<const Prim*(const Prim*)> walk = [&](const Prim* p) -> const Prim* {
            for (const auto& c : p->children) {
                if (const Attribute* id = c->attr(QStringLiteral("info:id"));
                    id && usda::string(id->value) == QLatin1String("UsdPreviewSurface"))
                    return c.get();
                if (const Prim* r = walk(c.get())) return r;
            }
            return nullptr;
        };
        return walk(mat);
    }

    int materialFor(const Prim* mat, const Prim& mesh)
    {
        const Prim* surface = mat ? surfaceShader(mat) : nullptr;
        if (!surface) {
            bool has = false;
            const QVector3D c = displayColor(mesh, &has);
            const QString key = has ? QStringLiteral("displayColor:%1,%2,%3").arg(c.x()).arg(c.y()).arg(c.z())
                                    : QStringLiteral("default");
            if (auto it = materialIndex.constFind(key); it != materialIndex.constEnd()) return it.value();
            Material3D m;
            m.name = mat ? mat->name : QStringLiteral("Default");
            if (has) m.diffuseColor = displayFromLinear(c);
            materials.append(std::move(m));
            materialIndex.insert(key, int(materials.size()) - 1);
            return int(materials.size()) - 1;
        }
        if (auto it = materialIndex.constFind(mat->path); it != materialIndex.constEnd()) return it.value();
        Material3D m;
        m.name = mat->name;
        if (const Prim* tex = follow(surface, QStringLiteral("inputs:diffuseColor"))) {
            const Attribute* id = tex->attr(QStringLiteral("info:id"));
            const Attribute* file = tex->attr(QStringLiteral("inputs:file"));
            if (id && usda::string(id->value) == QLatin1String("UsdUVTexture") && file && file->hasDefault) {
                QString asset = usda::asset(file->value);
                asset.replace(QLatin1String("<UDIM>"), QLatin1String("1001"));
                QString resolved;
                QImage img = loadTexture ? loadTexture(asset, &resolved) : QImage();
                if (!img.isNull()) {
                    m.diffuseImage = std::move(img);
                    m.diffuseTexturePath = resolved;
                    m.diffuseColor = QVector3D(1, 1, 1);
                } else {
                    warnings << QStringLiteral("texture not found: %1").arg(asset);
                }
            }
            if (!m.hasTexture()) {  // texture missing: its fallback colour, if any
                if (const Attribute* fb = tex->attr(QStringLiteral("inputs:fallback")); fb && fb->hasDefault) {
                    const QVector<double> v = usda::numbers(fb->value);
                    if (v.size() >= 3) m.diffuseColor = displayFromLinear(QVector3D(float(v[0]), float(v[1]), float(v[2])));
                }
            }
        } else if (const Attribute* dc = surface->attr(QStringLiteral("inputs:diffuseColor")); dc && dc->hasDefault) {
            const QVector<double> v = usda::numbers(dc->value);
            if (v.size() >= 3) m.diffuseColor = displayFromLinear(QVector3D(float(v[0]), float(v[1]), float(v[2])));
        }
        materials.append(std::move(m));
        materialIndex.insert(mat->path, int(materials.size()) - 1);
        return int(materials.size()) - 1;
    }

    const Prim* boundMaterial(const Prim* p)
    {
        static const QStringList kRels = { QStringLiteral("material:binding"), QStringLiteral("material:binding:preview"),
                                           QStringLiteral("material:binding:full") };
        for (; p; p = p->parent)
            for (const QString& r : kRels) {
                const QStringList t = p->rel(r);
                if (!t.isEmpty()) {
                    anyBinding = true;
                    return st.find(t.first());
                }
            }
        return nullptr;
    }

    // ---- skeletons ----
    int skeleton(const Prim* sp)
    {
        if (!sp || sp->typeName != QLatin1String("Skeleton")) return -1;
        if (auto it = skeletonIndex.constFind(sp->path); it != skeletonIndex.constEnd()) return it.value();
        Skeleton3D sk;
        sk.primPath = sp->path;
        sk.xformNode = node(sp);
        const Attribute* ja = sp->attr(QStringLiteral("joints"));
        const QStringList tokens = ja ? usda::strings(ja->value) : QStringList();
        const QVector<QMatrix4x4> bind =
            sp->attr(QStringLiteral("bindTransforms")) ? matrices(sp->attr(QStringLiteral("bindTransforms"))->value) : QVector<QMatrix4x4>();
        const QVector<QMatrix4x4> rest =
            sp->attr(QStringLiteral("restTransforms")) ? matrices(sp->attr(QStringLiteral("restTransforms"))->value) : QVector<QMatrix4x4>();
        QHash<QString, int> byToken;
        for (qsizetype j = 0; j < tokens.size(); ++j) {
            Joint3D jt;
            jt.path = tokens[j];
            jt.name = tokens[j].section(QLatin1Char('/'), -1);
            const qsizetype slash = tokens[j].lastIndexOf(QLatin1Char('/'));
            if (slash > 0) jt.parent = byToken.value(tokens[j].left(slash), -1);
            const QMatrix4x4 b = j < bind.size() ? bind[j] : QMatrix4x4();
            jt.inverseBind = b.inverted();
            if (j < rest.size()) jt.restLocal = rest[j];
            else jt.restLocal = jt.parent >= 0 && jt.parent < bind.size() ? bind[jt.parent].inverted() * b : b;
            byToken.insert(tokens[j], int(j));
            sk.joints.append(jt);
        }
        // Animation source: on the skeleton or inherited from the SkelRoot.
        const Prim* holder = findUp(sp, [](const Prim* p) { return !p->rel(QStringLiteral("skel:animationSource")).isEmpty(); });
        if (holder) {
            if (const Prim* ap = st.find(holder->rel(QStringLiteral("skel:animationSource")).first())) {
                const Attribute* aj = ap->attr(QStringLiteral("joints"));
                const QStringList at = aj ? usda::strings(aj->value) : tokens;
                for (const QString& t : at) sk.animJoint.append(byToken.value(t, -1));
                if (const Attribute* a = ap->attr(QStringLiteral("translations"))) {
                    if (a->hasDefault) sk.translations.value = vec3s(a->value);
                    for (auto s = a->samples.cbegin(); s != a->samples.cend(); ++s) sk.translations.samples.insert(s.key(), vec3s(s.value()));
                    noteSamples(a->samples.keys());
                }
                if (const Attribute* a = ap->attr(QStringLiteral("rotations"))) {
                    if (a->hasDefault) sk.rotations.value = quats(a->value);
                    for (auto s = a->samples.cbegin(); s != a->samples.cend(); ++s) sk.rotations.samples.insert(s.key(), quats(s.value()));
                    noteSamples(a->samples.keys());
                }
                if (const Attribute* a = ap->attr(QStringLiteral("scales"))) {
                    if (a->hasDefault) sk.scales.value = vec3s(a->value);
                    for (auto s = a->samples.cbegin(); s != a->samples.cend(); ++s) sk.scales.samples.insert(s.key(), vec3s(s.value()));
                    noteSamples(a->samples.keys());
                }
            }
        }
        anim.skeletons.append(std::move(sk));
        const int idx = int(anim.skeletons.size()) - 1;
        skeletonIndex.insert(sp->path, idx);
        return idx;
    }

    // ---- meshes ----
    void mesh(const Prim& p)
    {
        const Attribute* countsA = p.attr(QStringLiteral("faceVertexCounts"));
        const Attribute* indicesA = p.attr(QStringLiteral("faceVertexIndices"));
        const Attribute* pointsA = p.attr(QStringLiteral("points"));
        if (!countsA || !indicesA || !pointsA) return;
        const QVector<int> counts = usda::ints(countsA->value);
        const QVector<int> fvi = usda::ints(indicesA->value);
        ScenePiece3D piece;
        piece.name = p.name;
        piece.primPath = p.path;
        if (pointsA->hasDefault) piece.points = vec3s(pointsA->value);
        for (auto s = pointsA->samples.cbegin(); s != pointsA->samples.cend(); ++s) piece.pointSamples.insert(s.key(), vec3s(s.value()));
        noteSamples(pointsA->samples.keys());
        if (piece.points.isEmpty() && !piece.pointSamples.isEmpty()) piece.points = piece.pointSamples.first();
        const qsizetype nPoints = piece.points.size();
        if (nPoints == 0 || nPoints > kMaxPoints || counts.isEmpty()) return;

        const bool leftHanded = p.attr(QStringLiteral("orientation")) &&
                                usda::string(p.attr(QStringLiteral("orientation"))->value) == QLatin1String("leftHanded");
        QSet<int> holes;
        if (const Attribute* h = p.attr(QStringLiteral("holeIndices")))
            for (int f : usda::ints(h->value)) holes.insert(f);

        // UVs: primvars:st, else the first texCoord2f[] primvar.
        const Attribute* stA = p.attr(QStringLiteral("primvars:st"));
        QString stName = QStringLiteral("primvars:st");
        if (!stA)
            for (auto it = p.attributes.cbegin(); it != p.attributes.cend(); ++it)
                if (it.key().startsWith(QLatin1String("primvars:")) && !it.key().endsWith(QLatin1String(":indices")) &&
                    it.value().typeName.startsWith(QLatin1String("texCoord2"))) {
                    stA = &it.value();
                    stName = it.key();
                    break;
                }
        QVector<QVector2D> uvSrc;
        QVector<int> stIdx;
        QString stInterp;
        if (stA && stA->hasDefault) {
            uvSrc = vec2s(stA->value);
            if (const Attribute* ia = p.attr(stName + QStringLiteral(":indices"))) stIdx = usda::ints(ia->value);
            stInterp = stA->meta("interpolation");
        }
        const qsizetype stCount = stIdx.isEmpty() ? uvSrc.size() : stIdx.size();
        if (stInterp.isEmpty()) stInterp = stCount == fvi.size() ? QStringLiteral("faceVarying") : QStringLiteral("vertex");

        QVector<QVector3D> normals;
        QString nInterp;
        if (const Attribute* na = p.attr(QStringLiteral("normals")); na && na->hasDefault) {
            normals = vec3s(na->value);
            nInterp = na->meta("interpolation");
        } else if (const Attribute* pn = p.attr(QStringLiteral("primvars:normals")); pn && pn->hasDefault) {
            normals = vec3s(pn->value);
            nInterp = pn->meta("interpolation");
            if (const Attribute* ia = p.attr(QStringLiteral("primvars:normals:indices"))) {
                const QVector<int> ni = usda::ints(ia->value);
                QVector<QVector3D> flat(ni.size());
                for (qsizetype i = 0; i < ni.size(); ++i) flat[i] = ni[i] >= 0 && ni[i] < normals.size() ? normals[ni[i]] : QVector3D();
                normals = flat;
            }
        }
        if (nInterp.isEmpty()) nInterp = normals.size() == fvi.size() ? QStringLiteral("faceVarying") : QStringLiteral("vertex");

        // Per-face material from GeomSubsets of family materialBind, else the mesh's binding.
        const int meshMaterial = materialFor(boundMaterial(&p), p);
        QHash<int, int> faceMaterial;
        for (const auto& c : p.children) {
            if (c->typeName != QLatin1String("GeomSubset")) continue;
            const Attribute* fam = c->attr(QStringLiteral("familyName"));
            if (!fam || usda::string(fam->value) != QLatin1String("materialBind")) continue;
            const QStringList rel = c->rel(QStringLiteral("material:binding"));
            if (rel.isEmpty()) continue;
            anyBinding = true;
            const int m = materialFor(st.find(rel.first()), p);
            if (const Attribute* ia = c->attr(QStringLiteral("indices")))
                for (int f : usda::ints(ia->value)) faceMaterial.insert(f, m);
        }

        // Output vertices: one per (control point, normal group, uv).
        piece.vertexStart = uint32_t(anim.vertexCount);
        QVector<QVector<QPair<QVector3D, uint32_t>>> ctrlGroups(nPoints);
        QHash<QPair<uint32_t, quint64>, uint32_t> dedupe;
        auto groupFor = [&](int ctrl, const QVector3D& n) -> uint32_t {
            auto& list = ctrlGroups[ctrl];
            if (n.isNull()) {
                if (list.isEmpty()) list.append({ QVector3D(), groupCounter++ });
                return list.first().second;
            }
            const QVector3D nn = n.normalized();
            for (const auto& g : list)
                if (g.first.isNull() || QVector3D::dotProduct(g.first, nn) > 0.985f) return g.second;
            list.append({ nn, groupCounter++ });
            return list.last().second;
        };
        QVector<uint32_t> poly;
        qsizetype cursor = 0;
        for (qsizetype f = 0; f < counts.size(); ++f) {
            const int cnt = counts[f];
            if (cnt < 0 || cursor + cnt > fvi.size()) break;
            if (cnt < 3 || holes.contains(int(f))) { cursor += cnt; continue; }
            poly.clear();
            for (int k = 0; k < cnt; ++k) {
                const qsizetype fv = cursor + k;
                const int ctrl = fvi[fv];
                if (ctrl < 0 || ctrl >= nPoints) continue;
                QVector2D uv;
                if (!uvSrc.isEmpty()) {
                    qsizetype ui = -1;
                    if (stInterp == QLatin1String("faceVarying")) ui = fv;
                    else if (stInterp == QLatin1String("uniform")) ui = f;
                    else if (stInterp == QLatin1String("constant")) ui = 0;
                    else ui = ctrl;
                    if (!stIdx.isEmpty()) ui = ui >= 0 && ui < stIdx.size() ? stIdx[ui] : -1;
                    if (ui >= 0 && ui < uvSrc.size()) uv = uvSrc[ui];
                }
                QVector3D n;
                if (!normals.isEmpty()) {
                    qsizetype ni = nInterp == QLatin1String("faceVarying") ? fv : nInterp == QLatin1String("uniform") ? f : ctrl;
                    if (ni >= 0 && ni < normals.size()) n = normals[ni];
                }
                const uint32_t g = groupFor(ctrl, n);
                const quint64 uvKey = (quint64(quint32(qint32(std::lround(uv.x() * 65536.0)))) << 32) |
                                      quint64(quint32(qint32(std::lround(uv.y() * 65536.0))));
                const auto key = qMakePair(g, uvKey);
                auto it = dedupe.constFind(key);
                uint32_t out;
                if (it != dedupe.constEnd()) {
                    out = it.value();
                } else {
                    out = uint32_t(anim.vertexCount++);
                    piece.ctrl.append(ctrl);
                    uvs.append(uv);
                    smoothGroups.append(g);
                    dedupe.insert(key, out);
                }
                poly.append(out);
            }
            cursor += cnt;
            if (poly.size() < 3) continue;
            if (leftHanded) std::reverse(poly.begin(), poly.end());
            QVector<uint32_t>& tris = trianglesByMaterial[faceMaterial.value(int(f), meshMaterial)];
            for (qsizetype k = 1; k + 1 < poly.size(); ++k) tris << poly[0] << poly[k] << poly[k + 1];
        }
        if (piece.ctrl.isEmpty()) return;

        // Skinning.
        const Prim* skelHolder = findUp(&p, [](const Prim* q) { return !q->rel(QStringLiteral("skel:skeleton")).isEmpty(); });
        const Attribute* jiA = p.attr(QStringLiteral("primvars:skel:jointIndices"));
        const Attribute* jwA = p.attr(QStringLiteral("primvars:skel:jointWeights"));
        const int sk = skelHolder ? skeleton(st.find(skelHolder->rel(QStringLiteral("skel:skeleton")).first())) : -1;
        if (sk >= 0 && jiA && jwA && jiA->hasDefault && jwA->hasDefault) {
            const QVector<int> ji = usda::ints(jiA->value);
            const QVector<float> jw = usda::floats(jwA->value);
            const int es = std::max(1, jiA->meta("elementSize").toInt());
            const bool constant = jiA->meta("interpolation") == QLatin1String("constant");
            // skel:joints on the mesh (or an ancestor) reorders indices into the skeleton's joints.
            QVector<int> remap;
            const Prim* jh = findUp(&p, [](const Prim* q) { return q->attr(QStringLiteral("skel:joints")) != nullptr; });
            const Skeleton3D& skel = anim.skeletons[sk];
            if (jh) {
                const QStringList names = usda::strings(jh->attr(QStringLiteral("skel:joints"))->value);
                for (const QString& n : names) {
                    int found = -1;
                    for (qsizetype j = 0; j < skel.joints.size(); ++j)
                        if (skel.joints[j].path == n) { found = int(j); break; }
                    remap.append(found);
                }
            }
            piece.skeleton = sk;
            if (const Attribute* gb = p.attr(QStringLiteral("primvars:skel:geomBindTransform")); gb && gb->hasDefault) {
                const QVector<QMatrix4x4> m = matrices(gb->value);
                if (!m.isEmpty()) piece.geomBind = m.first();
            }
            piece.jointIndex.resize(nPoints);
            piece.jointWeight.resize(nPoints);
            for (qsizetype c = 0; c < nPoints; ++c) {
                const qsizetype base = constant ? 0 : c * es;
                QVector<QPair<float, int>> inf;
                for (int k = 0; k < es; ++k) {
                    if (base + k >= ji.size() || base + k >= jw.size()) break;
                    int j = ji[base + k];
                    if (!remap.isEmpty()) j = j >= 0 && j < remap.size() ? remap[j] : -1;
                    if (j >= 0 && jw[base + k] > 0.f) inf.append({ jw[base + k], j });
                }
                std::sort(inf.begin(), inf.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                float sum = 0.f;
                for (int k = 0; k < 4 && k < inf.size(); ++k) sum += inf[k].first;
                std::array<int, 4> idx{ -1, -1, -1, -1 };
                std::array<float, 4> w{ 0, 0, 0, 0 };
                for (int k = 0; k < 4 && k < inf.size(); ++k) {
                    idx[k] = inf[k].second;
                    w[k] = sum > 0 ? inf[k].first / sum : 0.f;
                }
                piece.jointIndex[c] = idx;
                piece.jointWeight[c] = w;
            }
        } else {
            piece.xformNode = node(&p);
        }
        anim.pieces.append(std::move(piece));
    }

    void traverse(const Prim& p)
    {
        for (const auto& cp : p.children) {
            const Prim& c = *cp;
            if (c.specifier != QLatin1String("def")) continue;
            if (const Attribute* v = c.attr(QStringLiteral("visibility"));
                v && v->hasDefault && usda::string(v->value) == QLatin1String("invisible"))
                continue;
            if (const Attribute* pu = c.attr(QStringLiteral("purpose")); pu && pu->hasDefault) {
                const QString purpose = usda::string(pu->value);
                if (purpose == QLatin1String("guide") || purpose == QLatin1String("proxy")) continue;
            }
            if (c.typeName == QLatin1String("Mesh")) mesh(c);
            else if (c.typeName == QLatin1String("Skeleton")) skeleton(&c);
            if (c.typeName == QLatin1String("Material") || c.typeName == QLatin1String("Shader")) continue;
            traverse(c);
        }
    }
};

}  // namespace

bool buildUsdScene(const QByteArray& usdaText, const UsdTextureLoader& loadTexture, Mesh3D& out, QString* error)
{
    usda::Stage stage;
    if (!usda::parse(usdaText, stage, error)) return false;
    Builder b(stage, loadTexture);
    b.traverse(*stage.root);
    if (b.anim.pieces.isEmpty() || b.anim.vertexCount == 0) {
        if (error) *error = QStringLiteral("USD file contains no readable Mesh primitives.");
        return false;
    }
    // Loosely written files (no material bindings at all) with a texture shader: as before, that
    // texture goes on the untextured materials.
    if (!b.anyBinding && loadTexture) {
        QImage img;
        QString resolved;
        for (auto it = stage.byPath.cbegin(); it != stage.byPath.cend() && img.isNull(); ++it) {
            const Prim* p = it.value();
            const Attribute* id = p->attr(QStringLiteral("info:id"));
            const Attribute* file = p->attr(QStringLiteral("inputs:file"));
            if (id && file && file->hasDefault && usda::string(id->value) == QLatin1String("UsdUVTexture"))
                img = loadTexture(usda::asset(file->value), &resolved);
        }
        if (!img.isNull())
            for (Material3D& m : b.materials)
                if (!m.hasTexture()) {
                    m.diffuseImage = img;
                    m.diffuseTexturePath = resolved;
                    m.diffuseColor = QVector3D(1, 1, 1);
                }
    }

    auto animator = std::make_shared<SceneAnimator3D>(std::move(b.anim));
    if (stage.upAxis.compare(QLatin1String("Z"), Qt::CaseInsensitive) == 0) animator->rootTransform.rotate(-90.f, 1.f, 0.f, 0.f);

    // Frames: the stage's time range when it moves, else the span of the samples.
    const double fps = stage.framesPerSecond > 0 ? stage.framesPerSecond : stage.timeCodesPerSecond;
    if (b.motion) {
        double t0 = 0, t1 = 0;
        if (stage.hasTimeRange && stage.endTime > stage.startTime) {
            t0 = stage.startTime;
            t1 = stage.endTime;
        } else if (!b.sampleTimes.isEmpty()) {
            t0 = *std::min_element(b.sampleTimes.cbegin(), b.sampleTimes.cend());
            t1 = *std::max_element(b.sampleTimes.cbegin(), b.sampleTimes.cend());
        }
        double step = 1.0;
        if (stage.framesPerSecond > 0 && stage.timeCodesPerSecond > 0) step = stage.timeCodesPerSecond / stage.framesPerSecond;
        animator->startTime = t0;
        animator->timeStep = step;
        animator->frames = std::clamp(int(std::floor((t1 - t0) / step + 0.5)) + 1, 1, 100000);
    } else {
        animator->startTime = stage.hasTimeRange ? stage.startTime : 0.0;
        animator->frames = 1;
    }
    animator->initPose();

    out.clear();
    animator->evaluate(0, out.vertices);
    out.uvs = std::move(b.uvs);
    out.smoothGroups = std::move(b.smoothGroups);
    out.materials = std::move(b.materials);
    for (auto it = b.trianglesByMaterial.cbegin(); it != b.trianglesByMaterial.cend(); ++it) {
        SubMesh3D sm;
        sm.indexOffset = uint32_t(out.indices.size());
        sm.indexCount = uint32_t(it.value().size());
        sm.materialIndex = it.key();
        out.indices += it.value();
        if (sm.indexCount) out.subMeshes.append(sm);
    }
    if (fps > 1.0 && fps <= 240.0) out.animationFps = fps;
    if (animator->hasMotion() || animator->hasRig()) out.animator = animator;
    out.format = QStringLiteral("USD (ASCII)");
    QStringList warnings = stage.warnings + b.warnings;
    warnings.removeDuplicates();
    out.warning = warnings.join(QStringLiteral("; "));
    out.computeNormals(true);
    out.computeBounds();
    out.ensureUvs();
    out.ensureDefaultSubMesh();
    return !out.isEmpty();
}

bool loadCharonosRig(const QString& jsonPath, Mesh3D& mesh, QString* error)
{
    if (!mesh.animator || mesh.animator->skeletons.isEmpty()) {
        if (error) *error = QStringLiteral("the model has no skeleton");
        return false;
    }
    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = f.errorString();
        return false;
    }
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    SceneAnimator3D& a = *mesh.animator;
    int added = 0;
    for (const QJsonValue& v : root.value(QStringLiteral("controllers")).toArray()) {
        const QJsonObject o = v.toObject();
        Controller3D c;
        c.name = o.value(QStringLiteral("name")).toString();
        const QString skel = o.value(QStringLiteral("skeleton")).toString();
        const QString joint = o.value(QStringLiteral("joint")).toString();
        for (qsizetype s = 0; s < a.skeletons.size() && c.skeleton < 0; ++s) {
            if (!skel.isEmpty() && a.skeletons[s].primPath != skel) continue;
            for (qsizetype j = 0; j < a.skeletons[s].joints.size(); ++j)
                if (a.skeletons[s].joints[j].path == joint) {
                    c.skeleton = int(s);
                    c.joint = int(j);
                    break;
                }
        }
        if (c.skeleton < 0) continue;
        c.closed = o.value(QStringLiteral("closed")).toBool(true);
        const QJsonArray col = o.value(QStringLiteral("color")).toArray();
        if (col.size() >= 3) c.color = QVector3D(float(col[0].toDouble()), float(col[1].toDouble()), float(col[2].toDouble()));
        for (const QJsonValue& pv : o.value(QStringLiteral("points")).toArray()) {
            const QJsonArray pa = pv.toArray();
            if (pa.size() >= 3) c.points.append(QVector3D(float(pa[0].toDouble()), float(pa[1].toDouble()), float(pa[2].toDouble())));
        }
        if (c.points.size() < 2) continue;
        a.controllers.append(std::move(c));
        ++added;
    }
    if (!added && error) *error = QStringLiteral("no controller matched a joint of the model");
    return added > 0;
}
