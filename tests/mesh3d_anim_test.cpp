#include "model/Mesh3D.h"
#include "model/SceneAnimator3D.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtEndian>

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool writeTemp(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    return f.write(bytes) == bytes.size();
}

// Minimal FBX Binary v7400 writer for testing Geometry + Model + AnimationCurve + Connections.
struct FbxBinWriter {
    QByteArray out;

    void writeU8(quint8 v) { out.append(char(v)); }
    void writeU32(quint32 v) {
        char buf[4];
        qToLittleEndian(v, reinterpret_cast<uchar*>(buf));
        out.append(buf, 4);
    }
    void writeI32(qint32 v) { writeU32(quint32(v)); }
    void writeI64(qint64 v) {
        char buf[8];
        qToLittleEndian(v, reinterpret_cast<uchar*>(buf));
        out.append(buf, 8);
    }
    void writeF64(double v) {
        char buf[8];
        std::memcpy(buf, &v, 8);
        out.append(buf, 8);
    }

    QByteArray propS(const QByteArray& s) {
        QByteArray b;
        b.append('S');
        char len[4];
        qToLittleEndian<quint32>(quint32(s.size()), reinterpret_cast<uchar*>(len));
        b.append(len, 4);
        b.append(s);
        return b;
    }
    QByteArray propL(qint64 v) {
        QByteArray b;
        b.append('L');
        char buf[8];
        qToLittleEndian(v, reinterpret_cast<uchar*>(buf));
        b.append(buf, 8);
        return b;
    }
    QByteArray propD(double v) {
        QByteArray b;
        b.append('D');
        char buf[8];
        std::memcpy(buf, &v, 8);
        b.append(buf, 8);
        return b;
    }
    QByteArray propArrD(const QVector<double>& arr) {
        QByteArray b;
        b.append('d');
        char hdr[12];
        qToLittleEndian<quint32>(quint32(arr.size()), reinterpret_cast<uchar*>(hdr));
        qToLittleEndian<quint32>(0u, reinterpret_cast<uchar*>(hdr + 4));
        qToLittleEndian<quint32>(quint32(arr.size() * 8), reinterpret_cast<uchar*>(hdr + 8));
        b.append(hdr, 12);
        for (double v : arr) {
            char buf[8];
            std::memcpy(buf, &v, 8);
            b.append(buf, 8);
        }
        return b;
    }
    QByteArray propArrI(const QVector<qint32>& arr) {
        QByteArray b;
        b.append('i');
        char hdr[12];
        qToLittleEndian<quint32>(quint32(arr.size()), reinterpret_cast<uchar*>(hdr));
        qToLittleEndian<quint32>(0u, reinterpret_cast<uchar*>(hdr + 4));
        qToLittleEndian<quint32>(quint32(arr.size() * 4), reinterpret_cast<uchar*>(hdr + 8));
        b.append(hdr, 12);
        for (qint32 v : arr) {
            char buf[4];
            qToLittleEndian(v, reinterpret_cast<uchar*>(buf));
            b.append(buf, 4);
        }
        return b;
    }
    QByteArray propArrL(const QVector<qint64>& arr) {
        QByteArray b;
        b.append('l');
        char hdr[12];
        qToLittleEndian<quint32>(quint32(arr.size()), reinterpret_cast<uchar*>(hdr));
        qToLittleEndian<quint32>(0u, reinterpret_cast<uchar*>(hdr + 4));
        qToLittleEndian<quint32>(quint32(arr.size() * 8), reinterpret_cast<uchar*>(hdr + 8));
        b.append(hdr, 12);
        for (qint64 v : arr) {
            char buf[8];
            qToLittleEndian(v, reinterpret_cast<uchar*>(buf));
            b.append(buf, 8);
        }
        return b;
    }

    int beginNode(const QByteArray& name, const QVector<QByteArray>& props) {
        const int start = out.size();
        writeU32(0); // endOffset placeholder
        writeU32(quint32(props.size()));
        int plen = 0;
        for (const auto& p : props) plen += p.size();
        writeU32(quint32(plen));
        writeU8(quint8(name.size()));
        out.append(name);
        for (const auto& p : props) out.append(p);
        return start;
    }

    void endNode(int startPos, bool hasChildren) {
        if (hasChildren) out.append(QByteArray(13, '\0'));
        const quint32 endOff = quint32(out.size());
        char buf[4];
        qToLittleEndian(endOff, reinterpret_cast<uchar*>(buf));
        std::memcpy(out.data() + startPos, buf, 4);
    }

    void leafNode(const QByteArray& name, const QVector<QByteArray>& props) {
        const int s = beginNode(name, props);
        endNode(s, false);
    }
};

QByteArray buildAnimatedBinaryFbx()
{
    FbxBinWriter w;
    w.out.append("Kaydara FBX Binary  \0\x1a\0", 23);
    w.writeU32(7400);

    // Objects
    int objs = w.beginNode("Objects", {});
    {
        // Geometry id=100
        int geom = w.beginNode("Geometry", { w.propL(100), w.propS("Cube\0\1Geometry"), w.propS("Mesh") });
        w.leafNode("Vertices", { w.propArrD({ 0.0, 0.0, 0.0,  1.0, 0.0, 0.0,  0.0, 1.0, 0.0 }) });
        w.leafNode("PolygonVertexIndex", { w.propArrI({ 0, 1, ~2 }) });
        w.endNode(geom, true);

        // Model id=200
        int mdl = w.beginNode("Model", { w.propL(200), w.propS("Cube\0\1Model"), w.propS("Mesh") });
        int props = w.beginNode("Properties70", {});
        w.leafNode("P", { w.propS("Lcl Translation"), w.propS("Lcl Translation"), w.propS(""), w.propS("A"),
                          w.propD(0.0), w.propD(0.0), w.propD(0.0) });
        w.endNode(props, true);
        w.endNode(mdl, true);

        // AnimationCurveNode id=300
        int cn = w.beginNode("AnimationCurveNode", { w.propL(300), w.propS("T\0\1AnimCurveNode"), w.propS("") });
        w.endNode(cn, false);

        // AnimationCurve id=400 (0.0s -> 0.0, 1.0s -> 10.0)
        constexpr qint64 kSec = 46186158000LL;
        int cv = w.beginNode("AnimationCurve", { w.propL(400), w.propS("\0\1AnimCurve"), w.propS("") });
        w.leafNode("KeyTime", { w.propArrL({ 0LL, kSec }) });
        w.leafNode("KeyValueFloat", { w.propArrD({ 0.0, 10.0 }) });
        w.endNode(cv, true);
    }
    w.endNode(objs, true);

    // Connections
    int conns = w.beginNode("Connections", {});
    w.leafNode("C", { w.propS("OO"), w.propL(100), w.propL(200) });
    w.leafNode("C", { w.propS("OP"), w.propL(300), w.propL(200), w.propS("Lcl Translation") });
    w.leafNode("C", { w.propS("OP"), w.propL(400), w.propL(300), w.propS("d|X") });
    w.endNode(conns, true);

    w.out.append(QByteArray(13, '\0'));
    return w.out;
}

// Minimal Ogawa Alembic writer with extra unrecognized property (.scheme) + 3 frames of P samples.
QByteArray buildAnimatedOgawaAbc()
{
    QByteArray out;
    out.append("Ogawa", 5);
    out.append(char(0));
    out.append(char(0));
    out.append(char(1));
    out.append(QByteArray(8, '\0')); // root offset placeholder at [8..15]

    auto writeData = [&](const QByteArray& payload) -> quint64 {
        const quint64 off = quint64(out.size());
        char lenBuf[8];
        qToLittleEndian<quint64>(quint64(payload.size()), reinterpret_cast<uchar*>(lenBuf));
        out.append(lenBuf, 8);
        out.append(payload);
        return off | (quint64(1) << 63);
    };

    auto writeGroup = [&](const QVector<quint64>& children) -> quint64 {
        const quint64 off = quint64(out.size());
        char buf[8];
        qToLittleEndian<quint64>(quint64(children.size()), reinterpret_cast<uchar*>(buf));
        out.append(buf, 8);
        for (quint64 ch : children) {
            qToLittleEndian<quint64>(ch, reinterpret_cast<uchar*>(buf));
            out.append(buf, 8);
        }
        return off;
    };

    auto packFloat3WithHash = [](const QVector<QVector3D>& pts) {
        QByteArray b(16, '\0');
        for (const QVector3D& p : pts) {
            float xyz[3] = { p.x(), p.y(), p.z() };
            b.append(reinterpret_cast<const char*>(xyz), 12);
        }
        return b;
    };
    auto packInt32WithHash = [](const QVector<qint32>& vals) {
        QByteArray b(16, '\0');
        for (qint32 v : vals) {
            char buf[4];
            qToLittleEndian(v, reinterpret_cast<uchar*>(buf));
            b.append(buf, 4);
        }
        return b;
    };

    // P property group with 3 frames + Ogawa 8-byte dimension blobs interleaved
    QByteArray dims(8, '\0');
    const quint64 p0 = writeData(packFloat3WithHash({ {0,0,0}, {1,0,0}, {0,1,0} }));
    const quint64 d0 = writeData(dims);
    const quint64 p1 = writeData(packFloat3WithHash({ {0,2,0}, {1,2,0}, {0,3,0} }));
    const quint64 d1 = writeData(dims);
    const quint64 p2 = writeData(packFloat3WithHash({ {0,5,0}, {1,5,0}, {0,6,0} }));
    const quint64 d2 = writeData(dims);
    const quint64 pGroup = writeGroup({ p0, d0, p1, d1, p2, d2 });

    const quint64 idxGroup = writeGroup({ writeData(packInt32WithHash({ 0, 1, 2 })) });
    const quint64 cntGroup = writeGroup({ writeData(packInt32WithHash({ 3 })) });
    // Extra unrecognized property (.scheme) that previously broke orderedNames.size() == numPropChildren!
    const quint64 extraScheme = writeData(QByteArray("catmull-clark"));

    const quint64 geomHeader = writeData(QByteArray("P\0.faceIndices\0.faceCounts\0.scheme", 35));
    const quint64 geomGroup = writeGroup({ pGroup, idxGroup, cntGroup, extraScheme, geomHeader });

    char rootBuf[8];
    qToLittleEndian<quint64>(geomGroup, reinterpret_cast<uchar*>(rootBuf));
    std::memcpy(out.data() + 8, rootBuf, 8);
    return out;
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());

    // 1) Animated FBX Binary
    {
        const QString p = tmp.filePath(QStringLiteral("anim_bin.fbx"));
        CHECK(writeTemp(p, buildAnimatedBinaryFbx()));
        Mesh3D m;
        QString err;
        CHECK(Mesh3D::loadFromFile(p, m, &err));
        CHECK(m.isAnimated());
        CHECK(m.animationFrameCount() >= 20);
        const float x0 = m.vertices[0].x();
        CHECK(std::abs(x0 - 0.0f) < 1e-3f);
        CHECK(m.setAnimationFrame(m.animationFrameCount() - 1));
        const float xEnd = m.vertices[0].x();
        CHECK(std::abs(xEnd - 10.0f) < 1e-2f);
    }

    // 2) Animated FBX ASCII with UVs
    {
        const QByteArray asciiFbx = R"(
Objects:  {
    Geometry: 10, "Geometry::Tri", "Mesh" {
        Vertices: *9 { a: 0,0,0, 1,0,0, 0,1,0 }
        PolygonVertexIndex: *3 { a: 0,1,-3 }
        LayerElementUV: 0 {
            MappingInformationType: "ByPolygonVertex"
            ReferenceInformationType: "IndexToDirect"
            UV: *6 { a: 0,0, 1,0, 0,1 }
            UVIndex: *3 { a: 0,1,2 }
        }
    }
    Model: 20, "Model::Tri", "Mesh" {
        Properties70:  {
            P: "Lcl Translation", "Lcl Translation", "", "A", 0, 0, 0
        }
    }
    AnimationCurveNode: 30, "AnimCurveNode::T", "" { }
    AnimationCurve: 40, "AnimCurve::", "" {
        KeyTime: *2 { a: 0, 46186158000 }
        KeyValueFloat: *2 { a: 0.0, 6.0 }
    }
}
Connections:  {
    C: "OO",10,20
    C: "OP",30,20,"Lcl Translation"
    C: "OP",40,30,"d|Y"
}
)";
        const QString p = tmp.filePath(QStringLiteral("anim_ascii.fbx"));
        CHECK(writeTemp(p, asciiFbx));
        Mesh3D m;
        QString err;
        CHECK(Mesh3D::loadFromFile(p, m, &err));
        CHECK(m.isAnimated());
        CHECK(m.animationFrameCount() >= 20);
        CHECK(std::abs(m.vertices[0].y() - 0.0f) < 1e-3f);
        CHECK(m.setAnimationFrame(m.animationFrameCount() - 1));
        CHECK(std::abs(m.vertices[0].y() - 6.0f) < 1e-2f);
    }

    // 3) Animated USDA with faceVarying UVs + points.timeSamples
    {
        const QByteArray usda = R"(
#usda 1.0
(
    framesPerSecond = 30
)
def Mesh "TriUV" {
    int[] faceVertexCounts = [3]
    int[] faceVertexIndices = [0, 1, 2]
    point3f[] points.timeSamples = {
        0: [(0, 0, 0), (1, 0, 0), (0, 1, 0)],
        1: [(0, 2, 0), (1, 2, 0), (0, 3, 0)],
        2: [(0, 4, 0), (1, 4, 0), (0, 5, 0)],
    }
    texCoord2f[] primvars:st = [(0, 0), (1, 0), (0, 1)]
}
)";
        const QString p = tmp.filePath(QStringLiteral("anim_uv.usda"));
        CHECK(writeTemp(p, usda));
        Mesh3D m;
        QString err;
        CHECK(Mesh3D::loadFromFile(p, m, &err));
        CHECK(m.isAnimated());
        CHECK(m.animationFrameCount() == 3);
        CHECK(std::abs(m.animationFps - 30.0) < 1e-3);
        CHECK(std::abs(m.vertices[0].y() - 0.0f) < 1e-3f);
        CHECK(m.setAnimationFrame(2));
        CHECK(std::abs(m.vertices[0].y() - 4.0f) < 1e-3f);
    }

    // 4) Animated USDA with xformOp:translate.timeSamples
    {
        const QByteArray usdaXf = R"(
#usda 1.0
def Mesh "RigidTri" {
    int[] faceVertexCounts = [3]
    int[] faceVertexIndices = [0, 1, 2]
    point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]
    double3 xformOp:translate.timeSamples = {
        0: (0, 0, 0),
        1: (5, 0, 0),
    }
}
)";
        const QString p = tmp.filePath(QStringLiteral("anim_xform.usda"));
        CHECK(writeTemp(p, usdaXf));
        Mesh3D m;
        QString err;
        CHECK(Mesh3D::loadFromFile(p, m, &err));
        CHECK(m.isAnimated());
        CHECK(m.animationFrameCount() == 2);
        CHECK(m.setAnimationFrame(1));
        CHECK(std::abs(m.vertices[0].x() - 5.0f) < 1e-3f);
    }

    // 5) Animated Ogawa Alembic (.abc) with extra property (.scheme)
    {
        const QString p = tmp.filePath(QStringLiteral("anim_ogawa.abc"));
        CHECK(writeTemp(p, buildAnimatedOgawaAbc()));
        Mesh3D m;
        QString err;
        CHECK(Mesh3D::loadFromFile(p, m, &err));
        CHECK(m.isAnimated());
        CHECK(m.animationFrameCount() == 3);
        CHECK(std::abs(m.vertices[0].y() - 0.0f) < 1e-3f);
        CHECK(m.setAnimationFrame(2));
        CHECK(std::abs(m.vertices[0].y() - 5.0f) < 1e-3f);
    }

    // 6) Maya USD export (tests/maya_usd_scene.py through charonos_usd_export.py): every mesh, skinned
    //    joint and controller against the world positions Maya itself reported for frames 1/12/24.
#ifdef CHARONOS_TEST_FIXTURES
    {
        const QDir dir(QStringLiteral(CHARONOS_TEST_FIXTURES "/maya_usd"));
        Mesh3D m;
        QString err;
        CHECK(Mesh3D::loadFromFile(dir.filePath(QStringLiteral("charonos_usd_test.usda")), m, &err));
        CHECK(m.format == QStringLiteral("USD (ASCII)"));
        CHECK(m.animator != nullptr);
        CHECK(m.isAnimated());
        CHECK(m.animationFrameCount() == 24);
        CHECK(std::abs(m.animationFps - 24.0) < 1e-6);
        CHECK(m.hasRig());
        CHECK(m.textureCount() == 2);
        int textured = 0;
        for (const SubMesh3D& sm : m.subMeshes)
            if (sm.materialIndex >= 0 && m.materials[sm.materialIndex].hasTexture()) ++textured;
        CHECK(textured == 2);  // cube and ball each draw with their own texture
        QFile refFile(dir.filePath(QStringLiteral("maya_reference.json")));
        CHECK(refFile.open(QIODevice::ReadOnly));
        const QJsonObject frames = QJsonDocument::fromJson(refFile.readAll()).object().value(QStringLiteral("frames")).toObject();
        CHECK(frames.size() == 3);
        if (m.animator) {
            SceneAnimator3D& a = *m.animator;
            CHECK(a.pieces.size() == 4);
            CHECK(a.skeletons.size() == 1);
            CHECK(a.controllers.size() == 1);
            const float tol = 2e-3f;
            for (auto it = frames.constBegin(); it != frames.constEnd(); ++it) {
                const int frame = it.key().toInt() - 1;
                m.setAnimationFrame(frame);
                const QJsonObject meshes = it.value().toObject().value(QStringLiteral("meshes")).toObject();
                for (const ScenePiece3D& p : a.pieces) {
                    const QJsonArray b = meshes.value(p.name).toArray();
                    CHECK(b.size() == 6);
                    if (b.size() != 6) continue;
                    QVector3D mn(1e9f, 1e9f, 1e9f), mx(-1e9f, -1e9f, -1e9f);
                    for (qsizetype v = 0; v < p.ctrl.size(); ++v) {
                        const QVector3D& q = m.vertices[qsizetype(p.vertexStart) + v];
                        for (int k = 0; k < 3; ++k) {
                            mn[k] = std::min(mn[k], q[k]);
                            mx[k] = std::max(mx[k], q[k]);
                        }
                    }
                    bool ok = true;
                    for (int k = 0; k < 3; ++k)
                        ok = ok && std::abs(mn[k] - float(b[k].toDouble())) < tol && std::abs(mx[k] - float(b[3 + k].toDouble())) < tol;
                    if (!ok)
                        std::fprintf(stderr, "  frame %d %s: (%g %g %g)-(%g %g %g)\n", frame + 1, qPrintable(p.name), mn.x(), mn.y(),
                                     mn.z(), mx.x(), mx.y(), mx.z());
                    CHECK(ok);
                }
                const QJsonObject joints = it.value().toObject().value(QStringLiteral("joints")).toObject();
                const QVector<QMatrix4x4> jw = a.jointWorld(0, frame);
                for (qsizetype j = 0; j < a.skeletons[0].joints.size(); ++j) {
                    const QJsonArray r = joints.value(a.skeletons[0].joints[j].name).toArray();
                    CHECK(r.size() == 3);
                    if (r.size() != 3) continue;
                    const QVector3D pos = jw[j].map(QVector3D());
                    const bool ok = (pos - QVector3D(float(r[0].toDouble()), float(r[1].toDouble()), float(r[2].toDouble()))).length() < tol;
                    if (!ok) std::fprintf(stderr, "  frame %d joint %s: %g %g %g\n", frame + 1, qPrintable(a.skeletons[0].joints[j].name), pos.x(), pos.y(), pos.z());
                    CHECK(ok);
                }
            }
            // The controller circle sits around j_mid and follows it.
            const Controller3D& c = a.controllers[0];
            CHECK(c.name == QStringLiteral("ctrl_mid"));
            CHECK(a.skeletons[0].joints[c.joint].name == QStringLiteral("j_mid"));
            for (int frame : { 0, 23 }) {
                const QVector<QVector3D> pts = a.controllerWorld(0, frame);
                QVector3D centre;
                for (const QVector3D& q : pts) centre += q;
                centre /= float(std::max<qsizetype>(1, pts.size()));
                const QVector3D jmid = a.jointWorld(0, frame)[c.joint].map(QVector3D());
                CHECK(!pts.isEmpty() && (centre - jmid).length() < 0.05f);
            }
            // Bone pose: bending j_mid moves j_tip and the arm's skin; resetting restores them.
            m.setAnimationFrame(0);
            const QVector3D tip0 = a.jointWorld(0, 0)[2].map(QVector3D());
            const QVector<QVector3D> verts0 = m.vertices;
            a.setPose(0, 1, QQuaternion::fromAxisAndAngle(0, 0, 1, 90));
            CHECK(a.hasPose());
            CHECK(m.refreshPose());
            const QVector3D tip1 = a.jointWorld(0, 0)[2].map(QVector3D());
            CHECK((tip1 - tip0).length() > 1.0f);
            CHECK((a.jointWorld(0, 0)[1].map(QVector3D()) - QVector3D(0, 2, 0)).length() < tol);  // the joint itself stays
            CHECK(m.vertices != verts0);
            a.resetPose();
            CHECK(!a.hasPose());
            CHECK(m.refreshPose());
            bool same = m.vertices.size() == verts0.size();
            for (qsizetype i = 0; same && i < verts0.size(); ++i) same = (m.vertices[i] - verts0[i]).length() < 1e-5f;
            CHECK(same);
        }
    }
#endif

    if (g_failures == 0) {
        std::printf("[PASS] mesh3d_anim_test (FBX Binary, FBX ASCII, USDA UV, USDA Xform, Alembic Ogawa, Maya USD scene)\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] mesh3d_anim_test: %d failure(s)\n", g_failures);
    return 1;
}
