#include "Mesh3D.h"

#include "model/SceneAnimator3D.h"
#include "model/UsdScene.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QMatrix4x4>
#include <QRegularExpression>
#include <QtEndian>
#include <private/qzipreader_p.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <tuple>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr int kMaxVertices = 2'500'000;
constexpr int kMaxIndices = 7'500'000;
constexpr int kMaxTexDim = 4096;

QImage prepareTextureImage(QImage img)
{
    if (img.isNull()) return {};
    if (img.width() > kMaxTexDim || img.height() > kMaxTexDim)
        img = img.scaled(kMaxTexDim, kMaxTexDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return img.convertToFormat(QImage::Format_RGBA8888);
}

QImage loadTextureFromPath(const QString& texRef, const QString& baseDir, QString* resolvedPath = nullptr)
{
    QString cleaned = texRef.trimmed();
    if (cleaned.startsWith(QLatin1Char('"')) && cleaned.endsWith(QLatin1Char('"')) && cleaned.size() >= 2)
        cleaned = cleaned.mid(1, cleaned.size() - 2);
    cleaned.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (cleaned.isEmpty()) return {};

    QStringList candidates;
    if (QFileInfo(cleaned).isAbsolute()) candidates << cleaned;
    if (!baseDir.isEmpty()) {
        const QDir dir(baseDir);
        candidates << dir.filePath(cleaned);
        const QString fileName = QFileInfo(cleaned).fileName();
        if (!fileName.isEmpty()) {
            candidates << dir.filePath(fileName);
            candidates << dir.filePath(QStringLiteral("textures/") + fileName);
            candidates << dir.filePath(QStringLiteral("Textures/") + fileName);
            candidates << dir.filePath(QStringLiteral("maps/") + fileName);
            candidates << dir.filePath(QStringLiteral("Maps/") + fileName);
            // FBX .fbm extracted texture folders next to the model
            for (const QFileInfo& sub : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                if (sub.fileName().endsWith(QLatin1String(".fbm"), Qt::CaseInsensitive))
                    candidates << QDir(sub.absoluteFilePath()).filePath(fileName);
            }
        }
    }
    for (const QString& cand : candidates) {
        const QFileInfo fi(cand);
        if (fi.exists() && fi.isFile()) {
            QImage img(fi.absoluteFilePath());
            if (!img.isNull()) {
                if (resolvedPath) *resolvedPath = fi.absoluteFilePath();
                return prepareTextureImage(std::move(img));
            }
        }
    }
    return {};
}

// Try finding a sibling diffuse/albedo image matching the model basename when no explicit texture was found.
void tryAttachSiblingTexture(Mesh3D& out, const QString& modelPath)
{
    if (out.hasTexture() || modelPath.isEmpty()) return;
    const QFileInfo fi(modelPath);
    const QDir dir(fi.absolutePath());
    const QString stem = fi.completeBaseName();
    static const QStringList kSuffixes = {
        QString(), QStringLiteral("_diffuse"), QStringLiteral("_albedo"),
        QStringLiteral("_basecolor"), QStringLiteral("_color"), QStringLiteral("_diff"), QStringLiteral("_col")
    };
    static const QStringList kExts = {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("webp"), QStringLiteral("bmp"), QStringLiteral("tga")
    };
    for (const QString& suf : kSuffixes) {
        for (const QString& ext : kExts) {
            const QString fname = stem + suf + QLatin1Char('.') + ext;
            QString resolved;
            QImage img = loadTextureFromPath(fname, dir.absolutePath(), &resolved);
            if (!img.isNull()) {
                Material3D mat;
                mat.name = QStringLiteral("Default");
                mat.diffuseColor = QVector3D(1.f, 1.f, 1.f);
                mat.diffuseTexturePath = resolved;
                mat.diffuseImage = std::move(img);
                if (out.materials.isEmpty()) {
                    out.materials.append(std::move(mat));
                    out.subMeshes.clear();
                    out.subMeshes.append({ 0u, static_cast<uint32_t>(out.indices.size()), 0 });
                } else {
                    out.materials[0].diffuseImage = std::move(mat.diffuseImage);
                    out.materials[0].diffuseTexturePath = resolved;
                    out.materials[0].diffuseColor = QVector3D(1.f, 1.f, 1.f);
                }
                return;
            }
        }
    }
}

void appendFanTriangles(const QVector<uint32_t>& poly, QVector<uint32_t>& indices, uint32_t vertCount)
{
    if (poly.size() < 3) return;
    const uint32_t v0 = poly[0];
    if (v0 >= vertCount) return;
    for (qsizetype i = 1; i + 1 < poly.size(); ++i) {
        if (indices.size() + 3 > kMaxIndices) return;
        const uint32_t v1 = poly[i];
        const uint32_t v2 = poly[i + 1];
        if (v1 < vertCount && v2 < vertCount && v0 != v1 && v1 != v2 && v0 != v2) {
            indices.append(v0);
            indices.append(v1);
            indices.append(v2);
        }
    }
}

void mergeMesh(Mesh3D& dst, const QVector<QVector3D>& verts, const QVector<uint32_t>& tris,
               const QVector<QVector2D>& uvs = {})
{
    if (verts.isEmpty() || tris.size() < 3) return;
    if (dst.vertices.size() + verts.size() > kMaxVertices) return;
    const uint32_t base = static_cast<uint32_t>(dst.vertices.size());
    dst.vertices.reserve(dst.vertices.size() + verts.size());
    for (const QVector3D& v : verts) dst.vertices.append(v);

    if (!uvs.isEmpty() && uvs.size() == verts.size()) {
        if (dst.uvs.size() < int(base)) dst.uvs.resize(int(base), QVector2D(0.f, 0.f));
        dst.uvs.reserve(dst.uvs.size() + uvs.size());
        for (const QVector2D& uv : uvs) dst.uvs.append(uv);
    } else if (!dst.uvs.isEmpty()) {
        dst.uvs.resize(dst.vertices.size(), QVector2D(0.f, 0.f));
    }

    dst.indices.reserve(std::min<qsizetype>(kMaxIndices, dst.indices.size() + tris.size()));
    for (uint32_t idx : tris) {
        if (dst.indices.size() >= kMaxIndices) break;
        if (idx < static_cast<uint32_t>(verts.size())) dst.indices.append(base + idx);
    }
}

void mergeAnimatedFrames(Mesh3D& dst, qsizetype prevVertCount,
                         const QVector<QVector3D>& staticNewVerts,
                         const QVector<QVector<QVector3D>>& meshFrames)
{
    const qsizetype newVertCount = staticNewVerts.size();
    if (newVertCount == 0) return;

    const qsizetype existingFrames = dst.animatedFrames.size();
    const qsizetype incomingFrames = meshFrames.size();
    if (existingFrames <= 1 && incomingFrames <= 1) return;

    const qsizetype targetFrames = std::max(existingFrames, incomingFrames);
    if (existingFrames == 0) {
        // Previous sub-meshes were static: replicate their vertices across targetFrames.
        dst.animatedFrames.resize(targetFrames);
        for (qsizetype f = 0; f < targetFrames; ++f) {
            dst.animatedFrames[f].reserve(prevVertCount + newVertCount);
            for (qsizetype i = 0; i < prevVertCount; ++i)
                dst.animatedFrames[f].append(dst.vertices[i]);
        }
    } else if (existingFrames < targetFrames) {
        dst.animatedFrames.resize(targetFrames);
        for (qsizetype f = existingFrames; f < targetFrames; ++f)
            dst.animatedFrames[f] = dst.animatedFrames[existingFrames - 1];
    }

    for (qsizetype f = 0; f < targetFrames; ++f) {
        const QVector<QVector3D>& srcFrame =
            (incomingFrames > 0)
                ? meshFrames[std::min(f, incomingFrames - 1)]
                : staticNewVerts;
        if (srcFrame.size() == newVertCount) {
            dst.animatedFrames[f].append(srcFrame);
        } else {
            dst.animatedFrames[f].append(staticNewVerts);
        }
    }
}

QMatrix4x4 fbxEulerMatrix(const QVector3D& deg, int rotOrder = 0)
{
    QMatrix4x4 rx, ry, rz;
    rx.rotate(deg.x(), 1.f, 0.f, 0.f);
    ry.rotate(deg.y(), 0.f, 1.f, 0.f);
    rz.rotate(deg.z(), 0.f, 0.f, 1.f);
    // FBX RotationOrder: 0=XYZ, 1=XZY, 2=YZX, 3=YXZ, 4=ZXY, 5=ZYX
    switch (rotOrder) {
    case 1: return ry * rz * rx;
    case 2: return rx * rz * ry;
    case 3: return rz * rx * ry;
    case 4: return ry * rx * rz;
    case 5: return rx * ry * rz;
    case 0:
    default: return rz * ry * rx;
    }
}

// ============================================================================ OBJ + MTL
QString extractMtlMapPath(const QString& rest)
{
    // Strip standard MTL texture options (-s u v w, -o u v w, -bm val, -clamp on/off, -blendu, etc.)
    const QString trimmed = rest.trimmed();
    if (trimmed.isEmpty()) return {};
    if (trimmed.startsWith(QLatin1Char('"')) && trimmed.endsWith(QLatin1Char('"')))
        return trimmed.mid(1, trimmed.size() - 2);
    const QStringList tokens = trimmed.split(QRegularExpression(QStringLiteral(R"(\s+)")), Qt::SkipEmptyParts);
    int i = 0;
    while (i < tokens.size() && tokens[i].startsWith(QLatin1Char('-'))) {
        const QString opt = tokens[i].toLower();
        ++i;
        if (opt == QLatin1String("-s") || opt == QLatin1String("-o") || opt == QLatin1String("-t")) {
            int skip = 0;
            while (i < tokens.size() && skip < 3) {
                bool ok = false;
                tokens[i].toFloat(&ok);
                if (!ok) break;
                ++i; ++skip;
            }
        } else if (opt == QLatin1String("-mm")) {
            for (int k = 0; k < 2 && i < tokens.size(); ++k) {
                bool ok = false;
                tokens[i].toFloat(&ok);
                if (!ok) break;
                ++i;
            }
        } else if (i < tokens.size()) {
            ++i;
        }
    }
    if (i >= tokens.size()) return tokens.last();
    return tokens.mid(i).join(QLatin1Char(' '));
}

void parseMtlFile(const QString& mtlFilePath, QMap<QString, Material3D>& matMap)
{
    QFile f(mtlFilePath);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QString baseDir = QFileInfo(mtlFilePath).absolutePath();
    const QString text = QString::fromUtf8(f.readAll());
    QString current;
    for (const QString& rawLine : text.split(QLatin1Char('\n'))) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        if (line.startsWith(QLatin1String("newmtl "), Qt::CaseInsensitive) ||
            line.startsWith(QLatin1String("newmtl\t"), Qt::CaseInsensitive)) {
            current = line.mid(7).trimmed();
            if (!current.isEmpty() && !matMap.contains(current)) {
                Material3D m;
                m.name = current;
                matMap.insert(current, m);
            }
        } else if (!current.isEmpty()) {
            auto& mat = matMap[current];
            if (line.startsWith(QLatin1String("Kd "), Qt::CaseInsensitive) ||
                line.startsWith(QLatin1String("Kd\t"), Qt::CaseInsensitive)) {
                const QStringList p = line.mid(3).trimmed().split(QRegularExpression(QStringLiteral(R"(\s+)")), Qt::SkipEmptyParts);
                if (p.size() >= 3) {
                    mat.diffuseColor = QVector3D(
                        std::clamp(p[0].toFloat(), 0.f, 1.f),
                        std::clamp(p[1].toFloat(), 0.f, 1.f),
                        std::clamp(p[2].toFloat(), 0.f, 1.f));
                }
            } else if (line.startsWith(QLatin1String("map_Kd "), Qt::CaseInsensitive) ||
                       line.startsWith(QLatin1String("map_Kd\t"), Qt::CaseInsensitive) ||
                       line.startsWith(QLatin1String("map_Ka "), Qt::CaseInsensitive)) {
                if (mat.diffuseImage.isNull() || line.startsWith(QLatin1String("map_Kd"), Qt::CaseInsensitive)) {
                    const QString texRef = extractMtlMapPath(line.mid(7));
                    QString resolved;
                    QImage img = loadTextureFromPath(texRef, baseDir, &resolved);
                    if (!img.isNull()) {
                        mat.diffuseImage = std::move(img);
                        mat.diffuseTexturePath = resolved;
                        // Avoid black diffuse multiplier hiding a valid diffuse map
                        if (mat.diffuseColor.lengthSquared() < 0.01f)
                            mat.diffuseColor = QVector3D(1.f, 1.f, 1.f);
                    }
                }
            }
        }
    }
}

struct ObjVertKey {
    int p = -1, t = -1, n = -1;
    bool operator==(const ObjVertKey& o) const { return p == o.p && t == o.t && n == o.n; }
};

inline size_t qHash(const ObjVertKey& k, size_t seed = 0) noexcept
{
    seed ^= static_cast<size_t>(k.p) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
    seed ^= static_cast<size_t>(k.t) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
    seed ^= static_cast<size_t>(k.n) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
    return seed;
}

bool loadObjBytes(const QByteArray& data, const QString& baseDir, Mesh3D& out, QString* error)
{
    out.clear();
    out.format = QStringLiteral("OBJ");
    QVector<QVector3D> rawPos;
    QVector<QVector2D> rawUv;
    QVector<QVector3D> rawNorm;
    QMap<QString, Material3D> mtlLibrary;

    // Group triangles by material name so each material draws cleanly in one SubMesh3D.
    QHash<QString, QVector<uint32_t>> matIndices;
    QStringList matOrder;
    QString currentMat;
    auto ensureMatBucket = [&](const QString& mName) -> QVector<uint32_t>& {
        if (!matIndices.contains(mName)) {
            matIndices.insert(mName, {});
            matOrder.append(mName);
        }
        return matIndices[mName];
    };

    QHash<ObjVertKey, uint32_t> vertDedup;
    QVector<QVector3D> outPos;
    QVector<QVector2D> outUv;
    QVector<QVector3D> outNorm;
    bool hasAnyNorm = false;
    bool hasAnyUv = false;

    const char* p = data.constData();
    const char* end = p + data.size();
    QVector<uint32_t> face;
    face.reserve(8);

    while (p < end) {
        const char* lineStart = p;
        while (p < end && *p != '\n' && *p != '\r') ++p;
        const char* lineEnd = p;
        while (p < end && (*p == '\n' || *p == '\r')) ++p;

        while (lineStart < lineEnd && (*lineStart == ' ' || *lineStart == '\t')) ++lineStart;
        if (lineStart >= lineEnd || *lineStart == '#') continue;

        const qsizetype len = lineEnd - lineStart;
        if (len > 2 && lineStart[0] == 'v' && (lineStart[1] == ' ' || lineStart[1] == '\t')) {
            if (rawPos.size() >= kMaxVertices) continue;
            const char* cur = lineStart + 2;
            char* next = nullptr;
            const float x = std::strtof(cur, &next);
            if (next == cur) continue;
            cur = next;
            const float y = std::strtof(cur, &next);
            if (next == cur) continue;
            cur = next;
            const float z = std::strtof(cur, &next);
            if (next == cur) continue;
            rawPos.append(QVector3D(x, y, z));
        } else if (len > 3 && lineStart[0] == 'v' && lineStart[1] == 't' && (lineStart[2] == ' ' || lineStart[2] == '\t')) {
            const char* cur = lineStart + 3;
            char* next = nullptr;
            const float u = std::strtof(cur, &next);
            if (next == cur) continue;
            cur = next;
            const float v = std::strtof(cur, &next);
            if (next == cur) continue;
            rawUv.append(QVector2D(u, v));
        } else if (len > 3 && lineStart[0] == 'v' && lineStart[1] == 'n' && (lineStart[2] == ' ' || lineStart[2] == '\t')) {
            const char* cur = lineStart + 3;
            char* next = nullptr;
            const float x = std::strtof(cur, &next);
            if (next == cur) continue;
            cur = next;
            const float y = std::strtof(cur, &next);
            if (next == cur) continue;
            cur = next;
            const float z = std::strtof(cur, &next);
            if (next == cur) continue;
            rawNorm.append(QVector3D(x, y, z).normalized());
        } else if (len > 7 && std::strncmp(lineStart, "mtllib ", 7) == 0 && !baseDir.isEmpty()) {
            const QString mtlName = QString::fromUtf8(lineStart + 7, int(len - 7)).trimmed();
            const QDir dir(baseDir);
            const QString exactPath = dir.filePath(mtlName);
            if (QFileInfo::exists(exactPath)) {
                parseMtlFile(exactPath, mtlLibrary);
            } else {
                // Handle multiple mtl filenames separated by spaces
                for (const QString& part : mtlName.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
                    const QString pth = dir.filePath(part);
                    if (QFileInfo::exists(pth)) parseMtlFile(pth, mtlLibrary);
                }
            }
        } else if (len > 7 && std::strncmp(lineStart, "usemtl ", 7) == 0) {
            currentMat = QString::fromUtf8(lineStart + 7, int(len - 7)).trimmed();
        } else if (len > 2 && lineStart[0] == 'f' && (lineStart[1] == ' ' || lineStart[1] == '\t')) {
            face.clear();
            const char* cur = lineStart + 2;
            while (cur < lineEnd) {
                while (cur < lineEnd && (*cur == ' ' || *cur == '\t')) ++cur;
                if (cur >= lineEnd) break;
                const char* tokStart = cur;
                while (cur < lineEnd && *cur != ' ' && *cur != '\t') ++cur;
                const char* tokEnd = cur;

                // Parse v[/vt[/vn]]
                char* next = nullptr;
                const long rp = std::strtol(tokStart, &next, 10);
                if (next == tokStart) continue;
                const int pi = rp > 0 ? int(rp - 1) : int(rawPos.size() + rp);
                if (pi < 0 || pi >= rawPos.size()) continue;

                int ti = -1, ni = -1;
                if (next < tokEnd && *next == '/') {
                    ++next;
                    if (next < tokEnd && *next != '/') {
                        char* next2 = nullptr;
                        const long rt = std::strtol(next, &next2, 10);
                        if (next2 != next) {
                            const int tIdx = rt > 0 ? int(rt - 1) : int(rawUv.size() + rt);
                            if (tIdx >= 0 && tIdx < rawUv.size()) ti = tIdx;
                        }
                        next = next2;
                    }
                    if (next < tokEnd && *next == '/') {
                        ++next;
                        char* next3 = nullptr;
                        const long rn = std::strtol(next, &next3, 10);
                        if (next3 != next) {
                            const int nIdx = rn > 0 ? int(rn - 1) : int(rawNorm.size() + rn);
                            if (nIdx >= 0 && nIdx < rawNorm.size()) ni = nIdx;
                        }
                    }
                }

                const ObjVertKey key{ pi, ti, ni };
                auto it = vertDedup.constFind(key);
                uint32_t vIdx = 0;
                if (it != vertDedup.constEnd()) {
                    vIdx = *it;
                } else {
                    if (outPos.size() >= kMaxVertices) continue;
                    vIdx = static_cast<uint32_t>(outPos.size());
                    vertDedup.insert(key, vIdx);
                    outPos.append(rawPos[pi]);
                    if (ti >= 0) { outUv.append(rawUv[ti]); hasAnyUv = true; }
                    else outUv.append(QVector2D(0.f, 0.f));
                    if (ni >= 0) { outNorm.append(rawNorm[ni]); hasAnyNorm = true; }
                    else outNorm.append(QVector3D(0.f, 0.f, 0.f));
                }
                face.append(vIdx);
            }
            auto& bucket = ensureMatBucket(currentMat);
            appendFanTriangles(face, bucket, static_cast<uint32_t>(outPos.size()));
        }
    }

    if (outPos.isEmpty()) {
        if (error) *error = QStringLiteral("OBJ file contains no renderable mesh geometry.");
        return false;
    }

    out.vertices = std::move(outPos);
    if (hasAnyUv) out.uvs = std::move(outUv);
    if (hasAnyNorm) out.normals = std::move(outNorm);

    // Flatten per-material index buckets into out.indices + out.materials + out.subMeshes
    for (const QString& mName : matOrder) {
        const auto& idx = matIndices[mName];
        if (idx.size() < 3) continue;
        Material3D mat;
        if (mtlLibrary.contains(mName)) {
            mat = mtlLibrary[mName];
        } else {
            mat.name = mName.isEmpty() ? QStringLiteral("Default") : mName;
        }
        const int matIdx = int(out.materials.size());
        out.materials.append(std::move(mat));
        const uint32_t offset = static_cast<uint32_t>(out.indices.size());
        out.indices += idx;
        out.subMeshes.append({ offset, static_cast<uint32_t>(idx.size()), matIdx });
    }

    if (out.indices.size() < 3) {
        if (error) *error = QStringLiteral("OBJ file contains no faces.");
        return false;
    }

    out.computeNormals(!hasAnyNorm);
    out.computeBounds();
    out.ensureUvs();
    out.ensureDefaultSubMesh();
    return true;
}

// ============================================================================ STL
bool loadStlBytes(const QByteArray& data, Mesh3D& out, QString* error)
{
    out.clear();
    out.format = QStringLiteral("STL");
    if (data.size() >= 84) {
        uint32_t triCount = 0;
        std::memcpy(&triCount, data.constData() + 80, 4);
        triCount = qFromLittleEndian(triCount);
        const qint64 expectedSize = 84 + qint64(triCount) * 50;
        if (triCount > 0 && expectedSize == data.size() && triCount * 3 <= kMaxVertices) {
            out.vertices.reserve(int(triCount * 3));
            out.normals.reserve(int(triCount * 3));
            out.indices.reserve(int(triCount * 3));
            const char* ptr = data.constData() + 84;
            for (uint32_t i = 0; i < triCount; ++i) {
                float vals[12];
                std::memcpy(vals, ptr, 48);
                ptr += 50;
                const QVector3D n(vals[0], vals[1], vals[2]);
                const uint32_t base = static_cast<uint32_t>(out.vertices.size());
                out.vertices.append(QVector3D(vals[3], vals[4], vals[5]));
                out.vertices.append(QVector3D(vals[6], vals[7], vals[8]));
                out.vertices.append(QVector3D(vals[9], vals[10], vals[11]));
                const QVector3D computed = n.lengthSquared() > 1e-8f
                    ? n.normalized()
                    : QVector3D::crossProduct(out.vertices[base + 1] - out.vertices[base],
                                              out.vertices[base + 2] - out.vertices[base]).normalized();
                out.normals.append(computed);
                out.normals.append(computed);
                out.normals.append(computed);
                out.indices.append(base);
                out.indices.append(base + 1);
                out.indices.append(base + 2);
            }
            out.computeBounds();
            out.ensureUvs();
            out.ensureDefaultSubMesh();
            return !out.isEmpty();
        }
    }

    // ASCII STL fallback
    const QString text = QString::fromUtf8(data);
    static const QRegularExpression kVertexRe(
        QStringLiteral(R"(vertex\s+([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s+([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s+([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?))"));
    auto it = kVertexRe.globalMatch(text);
    while (it.hasNext() && out.vertices.size() < kMaxVertices) {
        const auto m = it.next();
        out.vertices.append(QVector3D(m.captured(1).toFloat(), m.captured(2).toFloat(), m.captured(3).toFloat()));
    }
    const qsizetype usable = (out.vertices.size() / 3) * 3;
    out.vertices.resize(usable);
    out.indices.reserve(usable);
    for (qsizetype i = 0; i < usable; ++i) out.indices.append(static_cast<uint32_t>(i));
    if (out.isEmpty()) {
        if (error) *error = QStringLiteral("STL file contains no triangle geometry.");
        return false;
    }
    out.computeNormals(true);
    out.computeBounds();
    out.ensureUvs();
    out.ensureDefaultSubMesh();
    return true;
}

// ============================================================================ FBX (Binary + ASCII + UVs + Textures)
QByteArray inflateZlib(const char* src, int compressedLen, uint32_t uncompressedLen)
{
    if (compressedLen <= 0 || uncompressedLen == 0 || uncompressedLen > 256u * 1024u * 1024u) return {};
    QByteArray wrapped;
    wrapped.resize(4 + compressedLen);
    qToBigEndian<quint32>(uncompressedLen, reinterpret_cast<uchar*>(wrapped.data()));
    std::memcpy(wrapped.data() + 4, src, size_t(compressedLen));
    return qUncompress(wrapped);
}

struct FbxGeomData {
    qint64 id = 0;
    QVector<QVector3D> verts;
    QVector<qint32> polyIdx;
    QVector<QVector2D> uvs;
    QVector<qint32> uvIdx;
    QString uvMapping;
    QString uvRef;
};

struct FbxModelData {
    qint64 id = 0;
    QString name;
    QVector3D lclT{ 0.f, 0.f, 0.f };
    QVector3D lclR{ 0.f, 0.f, 0.f };
    QVector3D lclS{ 1.f, 1.f, 1.f };
    QVector3D preR{ 0.f, 0.f, 0.f };
    QVector3D postR{ 0.f, 0.f, 0.f };
    QVector3D rotOff{ 0.f, 0.f, 0.f };
    QVector3D rotPiv{ 0.f, 0.f, 0.f };
    QVector3D scaleOff{ 0.f, 0.f, 0.f };
    QVector3D scalePiv{ 0.f, 0.f, 0.f };
    QVector3D geomT{ 0.f, 0.f, 0.f };
    QVector3D geomR{ 0.f, 0.f, 0.f };
    QVector3D geomS{ 1.f, 1.f, 1.f };
    int rotOrder = 0;
};

struct FbxClusterData {
    qint64 id = 0;
    qint64 boneModelId = 0;
    QVector<qint32> indexes;
    QVector<double> weights;
    QMatrix4x4 transform;      // mesh bind transform
    QMatrix4x4 transformLink;  // bone bind transform
    bool hasTransform = false;
    bool hasTransformLink = false;
};

struct FbxAnimCurve {
    qint64 id = 0;
    QVector<double> timesSec;
    QVector<float> values;

    float evaluate(double tSec, float fallback) const {
        if (timesSec.isEmpty() || values.isEmpty()) return fallback;
        const qsizetype n = std::min(timesSec.size(), values.size());
        if (n == 1 || tSec <= timesSec.first()) return values.first();
        if (tSec >= timesSec[n - 1]) return values[n - 1];
        auto it = std::lower_bound(timesSec.constBegin(), timesSec.constBegin() + n, tSec);
        const qsizetype hi = std::clamp<qsizetype>(it - timesSec.constBegin(), 1, n - 1);
        const qsizetype lo = hi - 1;
        const double span = timesSec[hi] - timesSec[lo];
        if (span <= 1e-9) return values[hi];
        const float alpha = float((tSec - timesSec[lo]) / span);
        return values[lo] + (values[hi] - values[lo]) * alpha;
    }
};

struct FbxAnimCurveNode {
    qint64 id = 0;
    QVector3D defaultVal{ 0.f, 0.f, 0.f };
    qint64 curveX = 0;
    qint64 curveY = 0;
    qint64 curveZ = 0;
};

struct FbxScene {
    QVector<FbxGeomData> geoms;
    QHash<qint64, FbxModelData> models;
    QHash<qint64, FbxClusterData> clusters;
    QHash<qint64, qint64> skinToGeom;       // skinId -> geomId
    QHash<qint64, QVector<qint64>> geomToClusters;
    QHash<qint64, qint64> geomToModel;      // geomId -> modelId
    QHash<qint64, qint64> modelParent;      // childModelId -> parentModelId
    QHash<qint64, FbxAnimCurve> curves;
    QHash<qint64, FbxAnimCurveNode> curveNodes;

    // modelId -> curveNodeId for T, R, S
    QHash<qint64, qint64> modelAnimT;
    QHash<qint64, qint64> modelAnimR;
    QHash<qint64, qint64> modelAnimS;

    QStringList texturePaths;
    QVector<QImage> embeddedTextures;
    double fps = 24.0;

    QVector3D evalNode(qint64 nodeId, double tSec, const QVector3D& fallback) const {
        if (nodeId == 0) return fallback;
        auto it = curveNodes.constFind(nodeId);
        if (it == curveNodes.constEnd()) return fallback;
        const FbxAnimCurveNode& cn = it.value();
        QVector3D v = fallback;
        if (cn.curveX != 0) {
            if (auto c = curves.constFind(cn.curveX); c != curves.constEnd()) v.setX(c->evaluate(tSec, v.x()));
        }
        if (cn.curveY != 0) {
            if (auto c = curves.constFind(cn.curveY); c != curves.constEnd()) v.setY(c->evaluate(tSec, v.y()));
        }
        if (cn.curveZ != 0) {
            if (auto c = curves.constFind(cn.curveZ); c != curves.constEnd()) v.setZ(c->evaluate(tSec, v.z()));
        }
        return v;
    }

    QMatrix4x4 modelLocalMatrix(qint64 modelId, double tSec, bool animated) const {
        auto it = models.constFind(modelId);
        if (it == models.constEnd()) return QMatrix4x4();
        const FbxModelData& m = it.value();
        const QVector3D t = animated ? evalNode(modelAnimT.value(modelId, 0), tSec, m.lclT) : m.lclT;
        const QVector3D r = animated ? evalNode(modelAnimR.value(modelId, 0), tSec, m.lclR) : m.lclR;
        const QVector3D s = animated ? evalNode(modelAnimS.value(modelId, 0), tSec, m.lclS) : m.lclS;

        QMatrix4x4 mat;
        mat.translate(t);
        if (!m.rotOff.isNull()) mat.translate(m.rotOff);
        if (!m.rotPiv.isNull()) mat.translate(m.rotPiv);
        if (!m.preR.isNull()) mat *= fbxEulerMatrix(m.preR, 0);
        if (!r.isNull()) mat *= fbxEulerMatrix(r, m.rotOrder);
        if (!m.postR.isNull()) mat *= fbxEulerMatrix(m.postR, 0);
        if (!m.rotPiv.isNull()) mat.translate(-m.rotPiv);
        if (!m.scaleOff.isNull()) mat.translate(m.scaleOff);
        if (!m.scalePiv.isNull()) mat.translate(m.scalePiv);
        mat.scale(s);
        if (!m.scalePiv.isNull()) mat.translate(-m.scalePiv);
        return mat;
    }

    QMatrix4x4 modelWorldMatrix(qint64 modelId, double tSec, bool animated,
                                QHash<qint64, QMatrix4x4>& cache, int depth = 0) const {
        if (modelId == 0 || depth > 64) return QMatrix4x4();
        if (auto it = cache.constFind(modelId); it != cache.constEnd()) return it.value();
        const qint64 parentId = modelParent.value(modelId, 0);
        QMatrix4x4 world = (parentId != 0 && parentId != modelId)
            ? (modelWorldMatrix(parentId, tSec, animated, cache, depth + 1) * modelLocalMatrix(modelId, tSec, animated))
            : modelLocalMatrix(modelId, tSec, animated);
        cache.insert(modelId, world);
        return world;
    }

    QMatrix4x4 modelGeomMatrix(qint64 modelId) const {
        auto it = models.constFind(modelId);
        if (it == models.constEnd()) return QMatrix4x4();
        const FbxModelData& m = it.value();
        QMatrix4x4 g;
        if (!m.geomT.isNull()) g.translate(m.geomT);
        if (!m.geomR.isNull()) g *= fbxEulerMatrix(m.geomR, 0);
        if (m.geomS != QVector3D(1.f, 1.f, 1.f)) g.scale(m.geomS);
        return g;
    }
};

void emitFbxGeomWithFrames(const FbxGeomData& g,
                           const QVector<QVector<QVector3D>>& controlPointFrames,
                           Mesh3D& out)
{
    if (g.verts.isEmpty() || g.polyIdx.isEmpty()) return;
    const bool haveUvs = !g.uvs.isEmpty();
    const bool byPolygonVertex = g.uvMapping.isEmpty() || g.uvMapping.contains(QLatin1String("PolygonVertex"), Qt::CaseInsensitive);
    const bool indexToDirect = !g.uvIdx.isEmpty() || g.uvRef.contains(QLatin1String("IndexToDirect"), Qt::CaseInsensitive);

    const QVector<QVector3D>& baseVerts =
        (!controlPointFrames.isEmpty() && controlPointFrames.first().size() == g.verts.size())
            ? controlPointFrames.first()
            : g.verts;

    const qsizetype prevVertCount = out.vertices.size();

    if (!haveUvs) {
        QVector<uint32_t> finalTris;
        QVector<uint32_t> poly;
        poly.reserve(8);
        for (qint32 raw : g.polyIdx) {
            const bool endPoly = raw < 0;
            const int idx = endPoly ? (~raw) : raw;
            if (idx >= 0 && idx < baseVerts.size()) poly.append(uint32_t(idx));
            if (endPoly) {
                appendFanTriangles(poly, finalTris, uint32_t(baseVerts.size()));
                poly.clear();
            }
        }
        if (poly.size() >= 3) appendFanTriangles(poly, finalTris, uint32_t(baseVerts.size()));
        mergeMesh(out, baseVerts, finalTris);
        if (out.vertices.size() > prevVertCount)
            mergeAnimatedFrames(out, prevVertCount, baseVerts, controlPointFrames);
        return;
    }

    // Expand per-polygon-vertex so UV seams stay crisp without smearing across shared control points.
    QVector<QVector3D> finalVerts;
    QVector<QVector2D> finalUvs;
    QVector<int> sourceCtrlIdx;
    QVector<uint32_t> finalTris;
    finalVerts.reserve(g.polyIdx.size());
    finalUvs.reserve(g.polyIdx.size());
    sourceCtrlIdx.reserve(g.polyIdx.size());
    QVector<uint32_t> poly;
    poly.reserve(8);
    for (qsizetype pv = 0; pv < g.polyIdx.size(); ++pv) {
        const qint32 raw = g.polyIdx[pv];
        const bool endPoly = raw < 0;
        const int vIdx = endPoly ? (~raw) : raw;
        if (vIdx >= 0 && vIdx < baseVerts.size()) {
            QVector2D uv(0.f, 0.f);
            int uIdx = -1;
            if (byPolygonVertex) {
                if (indexToDirect && pv < g.uvIdx.size()) uIdx = g.uvIdx[pv];
                else if (!indexToDirect) uIdx = int(pv);
            } else {
                if (indexToDirect && vIdx < g.uvIdx.size()) uIdx = g.uvIdx[vIdx];
                else uIdx = vIdx;
            }
            if (uIdx >= 0 && uIdx < g.uvs.size()) uv = g.uvs[uIdx];

            const uint32_t outIdx = static_cast<uint32_t>(finalVerts.size());
            finalVerts.append(baseVerts[vIdx]);
            finalUvs.append(uv);
            sourceCtrlIdx.append(vIdx);
            poly.append(outIdx);
        }
        if (endPoly) {
            appendFanTriangles(poly, finalTris, static_cast<uint32_t>(finalVerts.size()));
            poly.clear();
        }
    }
    if (poly.size() >= 3) appendFanTriangles(poly, finalTris, static_cast<uint32_t>(finalVerts.size()));
    mergeMesh(out, finalVerts, finalTris, finalUvs);

    if (out.vertices.size() > prevVertCount) {
        QVector<QVector<QVector3D>> expandedFrames;
        if (controlPointFrames.size() > 1) {
            expandedFrames.resize(controlPointFrames.size());
            for (qsizetype f = 0; f < controlPointFrames.size(); ++f) {
                const QVector<QVector3D>& cp = controlPointFrames[f];
                if (cp.size() != g.verts.size()) {
                    expandedFrames[f] = finalVerts;
                    continue;
                }
                expandedFrames[f].resize(sourceCtrlIdx.size());
                for (qsizetype i = 0; i < sourceCtrlIdx.size(); ++i)
                    expandedFrames[f][i] = cp[sourceCtrlIdx[i]];
            }
        }
        mergeAnimatedFrames(out, prevVertCount, finalVerts, expandedFrames);
    }
}

void bakeFbxScene(const FbxScene& scene, Mesh3D& out)
{
    // Determine animation time range across all connected curves.
    bool hasAnim = false;
    double minT = std::numeric_limits<double>::max();
    double maxT = -std::numeric_limits<double>::max();
    for (auto it = scene.curves.constBegin(); it != scene.curves.constEnd(); ++it) {
        const FbxAnimCurve& c = it.value();
        if (c.timesSec.isEmpty() || c.values.isEmpty()) continue;
        minT = std::min(minT, c.timesSec.first());
        maxT = std::max(maxT, c.timesSec.last());
        if (c.timesSec.size() > 1 && (c.timesSec.last() - c.timesSec.first()) > 1e-4)
            hasAnim = true;
    }

    const double fps = (scene.fps > 1.0 && scene.fps <= 240.0) ? scene.fps : 24.0;
    out.animationFps = fps;

    // Count total vertices to bound memory usage for baked vertex cache.
    qsizetype approxTotalVerts = 0;
    for (const FbxGeomData& g : scene.geoms)
        approxTotalVerts += g.uvs.isEmpty() ? g.verts.size() : g.polyIdx.size();

    QVector<double> sampleTimes;
    if (hasAnim && maxT > minT + 1e-4) {
        const double duration = maxT - minT;
        int rawFrames = std::max(2, int(std::round(duration * fps)) + 1);
        const int memCap = approxTotalVerts > 0
            ? std::max(2, int(30'000'000 / std::max<qsizetype>(1, approxTotalVerts)))
            : 1200;
        const int numFrames = std::clamp(rawFrames, 2, std::min(1200, memCap));
        sampleTimes.reserve(numFrames);
        for (int f = 0; f < numFrames; ++f) {
            const double alpha = (numFrames > 1) ? (double(f) / double(numFrames - 1)) : 0.0;
            sampleTimes.append(minT + duration * alpha);
        }
    } else {
        sampleTimes.append(0.0);
    }

    const bool hasAnyTransform = !scene.models.isEmpty();

    for (const FbxGeomData& g : scene.geoms) {
        const qint64 modelId = scene.geomToModel.value(g.id, 0);
        const QVector<qint64> clusterIds = scene.geomToClusters.value(g.id);
        const bool isSkinned = !clusterIds.isEmpty();

        if (!hasAnyTransform && !isSkinned) {
            emitFbxGeomWithFrames(g, {}, out);
            continue;
        }

        // Precompute skinning weights per control point if skinned.
        struct SkinEntry { int clusterIdx; float weight; };
        QVector<QVector<SkinEntry>> vertWeights;
        QVector<const FbxClusterData*> activeClusters;
        QVector<QMatrix4x4> clusterBindMats;
        if (isSkinned) {
            vertWeights.resize(g.verts.size());
            for (qint64 cid : clusterIds) {
                auto cit = scene.clusters.constFind(cid);
                if (cit == scene.clusters.constEnd() || cit->boneModelId == 0) continue;
                const int cIdx = int(activeClusters.size());
                activeClusters.append(&cit.value());
                QMatrix4x4 invLink;
                if (cit->hasTransformLink) {
                    bool invOk = false;
                    invLink = cit->transformLink.inverted(&invOk);
                    if (!invOk) invLink.setToIdentity();
                }
                QMatrix4x4 bind = cit->hasTransform ? (invLink * cit->transform) : invLink;
                clusterBindMats.append(bind);

                const qsizetype n = std::min(cit->indexes.size(), cit->weights.size());
                for (qsizetype k = 0; k < n; ++k) {
                    const int vIdx = cit->indexes[k];
                    const float w = float(cit->weights[k]);
                    if (vIdx >= 0 && vIdx < g.verts.size() && w > 1e-5f)
                        vertWeights[vIdx].append({ cIdx, w });
                }
            }
        }

        const QMatrix4x4 geomMat = (modelId != 0) ? scene.modelGeomMatrix(modelId) : QMatrix4x4();
        QVector<QVector<QVector3D>> cpFrames;
        cpFrames.resize(sampleTimes.size());

        for (qsizetype f = 0; f < sampleTimes.size(); ++f) {
            const double tSec = sampleTimes[f];
            QHash<qint64, QMatrix4x4> worldCache;
            const QMatrix4x4 meshWorld = (modelId != 0)
                ? (scene.modelWorldMatrix(modelId, tSec, hasAnim, worldCache) * geomMat)
                : QMatrix4x4();

            QVector<QMatrix4x4> skinMats;
            if (!activeClusters.isEmpty()) {
                skinMats.resize(activeClusters.size());
                for (qsizetype c = 0; c < activeClusters.size(); ++c) {
                    const QMatrix4x4 boneWorld = scene.modelWorldMatrix(activeClusters[c]->boneModelId, tSec, hasAnim, worldCache);
                    skinMats[c] = boneWorld * clusterBindMats[c];
                }
            }

            QVector<QVector3D>& dstVerts = cpFrames[f];
            dstVerts.resize(g.verts.size());
            for (qsizetype vi = 0; vi < g.verts.size(); ++vi) {
                const QVector3D& v = g.verts[vi];
                if (!activeClusters.isEmpty() && !vertWeights[vi].isEmpty()) {
                    QVector3D accum(0.f, 0.f, 0.f);
                    float wSum = 0.f;
                    for (const SkinEntry& se : vertWeights[vi]) {
                        accum += skinMats[se.clusterIdx].map(v) * se.weight;
                        wSum += se.weight;
                    }
                    if (wSum > 1e-5f) {
                        dstVerts[vi] = accum / wSum;
                    } else {
                        dstVerts[vi] = meshWorld.map(v);
                    }
                } else {
                    dstVerts[vi] = meshWorld.map(v);
                }
            }
        }

        emitFbxGeomWithFrames(g, cpFrames, out);
    }
}

struct FbxBinReader {
    static constexpr double kFbxTicksPerSecond = 46186158000.0;

    const uchar* base = nullptr;
    qint64 size = 0;
    quint32 version = 7400;
    QString baseDir;
    FbxScene scene;

    bool readU8(qint64& pos, quint8& v) const {
        if (pos + 1 > size) return false;
        v = base[pos++];
        return true;
    }
    bool readU16(qint64& pos, quint16& v) const {
        if (pos + 2 > size) return false;
        v = qFromLittleEndian<quint16>(base + pos);
        pos += 2;
        return true;
    }
    bool readU32(qint64& pos, quint32& v) const {
        if (pos + 4 > size) return false;
        v = qFromLittleEndian<quint32>(base + pos);
        pos += 4;
        return true;
    }
    bool readU64(qint64& pos, quint64& v) const {
        if (pos + 8 > size) return false;
        v = qFromLittleEndian<quint64>(base + pos);
        pos += 8;
        return true;
    }

    struct ScalarProp {
        quint8 type = 0;
        qint64 i64 = 0;
        double f64 = 0.0;
        QByteArray str;
    };

    bool readNextProp(qint64& pos, ScalarProp& out) const {
        quint8 type = 0;
        if (!readU8(pos, type)) return false;
        out = ScalarProp{};
        out.type = type;
        switch (type) {
        case 'C': {
            quint8 v = 0;
            if (!readU8(pos, v)) return false;
            out.i64 = v; out.f64 = double(v);
            return true;
        }
        case 'Y': {
            quint16 v = 0;
            if (!readU16(pos, v)) return false;
            out.i64 = qint16(v); out.f64 = double(qint16(v));
            return true;
        }
        case 'I': {
            quint32 v = 0;
            if (!readU32(pos, v)) return false;
            out.i64 = qint32(v); out.f64 = double(qint32(v));
            return true;
        }
        case 'L': {
            quint64 v = 0;
            if (!readU64(pos, v)) return false;
            out.i64 = qint64(v); out.f64 = double(qint64(v));
            return true;
        }
        case 'F': {
            if (pos + 4 > size) return false;
            float v = 0.f;
            std::memcpy(&v, base + pos, 4);
            pos += 4;
            out.f64 = double(v); out.i64 = qint64(v);
            return true;
        }
        case 'D': {
            if (pos + 8 > size) return false;
            double v = 0.0;
            std::memcpy(&v, base + pos, 8);
            pos += 8;
            out.f64 = v; out.i64 = qint64(v);
            return true;
        }
        case 'S':
        case 'R': {
            quint32 len = 0;
            if (!readU32(pos, len) || pos + qint64(len) > size || len > 64u * 1024u * 1024u) return false;
            out.str = QByteArray(reinterpret_cast<const char*>(base + pos), int(len));
            pos += qint64(len);
            return true;
        }
        case 'f':
        case 'd':
        case 'l':
        case 'i':
        case 'b': {
            quint32 count = 0, enc = 0, compLen = 0;
            if (!readU32(pos, count) || !readU32(pos, enc) || !readU32(pos, compLen)) return false;
            if (pos + qint64(compLen) > size) return false;
            pos += qint64(compLen);
            return true;
        }
        default:
            return false;
        }
    }

    QVector<ScalarProp> readAllScalarProps(qint64 propsStart, qint64 propsEnd, quint64 numProps) const {
        QVector<ScalarProp> props;
        qint64 p = propsStart;
        const quint64 cap = std::min<quint64>(numProps, 16);
        props.reserve(int(cap));
        for (quint64 i = 0; i < cap && p < propsEnd; ++i) {
            ScalarProp sp;
            if (!readNextProp(p, sp)) break;
            props.append(std::move(sp));
        }
        return props;
    }

    bool readStringOrRawProp(qint64& pos, QByteArray& out, quint8* outType = nullptr) const {
        quint8 type = 0;
        if (!readU8(pos, type)) return false;
        if (outType) *outType = type;
        if (type != 'S' && type != 'R') return false;
        quint32 len = 0;
        if (!readU32(pos, len) || pos + qint64(len) > size || len > 64u * 1024u * 1024u) return false;
        out = QByteArray(reinterpret_cast<const char*>(base + pos), int(len));
        pos += qint64(len);
        return true;
    }

    bool readDoubleArrayProp(qint64& pos, QVector<double>& out) const {
        quint8 type = 0;
        if (!readU8(pos, type)) return false;
        if (type != 'd' && type != 'f') return false;
        quint32 count = 0, encoding = 0, compLen = 0;
        if (!readU32(pos, count) || !readU32(pos, encoding) || !readU32(pos, compLen)) return false;
        if (pos + qint64(compLen) > size || count > quint32(kMaxVertices * 3)) return false;
        const quint32 elemSize = (type == 'd') ? 8u : 4u;
        QByteArray raw;
        const uchar* bytes = nullptr;
        if (encoding == 0) {
            if (qint64(count) * elemSize > qint64(compLen)) return false;
            bytes = base + pos;
        } else if (encoding == 1) {
            raw = inflateZlib(reinterpret_cast<const char*>(base + pos), int(compLen), count * elemSize);
            if (raw.size() < qint64(count) * elemSize) return false;
            bytes = reinterpret_cast<const uchar*>(raw.constData());
        } else {
            return false;
        }
        pos += qint64(compLen);
        out.resize(int(count));
        if (type == 'd') {
            for (quint32 i = 0; i < count; ++i) {
                double val = 0.0;
                std::memcpy(&val, bytes + i * 8, 8);
                out[int(i)] = val;
            }
        } else {
            for (quint32 i = 0; i < count; ++i) {
                float val = 0.0f;
                std::memcpy(&val, bytes + i * 4, 4);
                out[int(i)] = double(val);
            }
        }
        return true;
    }

    bool readIntArrayProp(qint64& pos, QVector<qint32>& out) const {
        quint8 type = 0;
        if (!readU8(pos, type)) return false;
        if (type != 'i' && type != 'l') return false;
        quint32 count = 0, encoding = 0, compLen = 0;
        if (!readU32(pos, count) || !readU32(pos, encoding) || !readU32(pos, compLen)) return false;
        if (pos + qint64(compLen) > size || count > quint32(kMaxIndices * 2)) return false;
        const quint32 elemSize = (type == 'l') ? 8u : 4u;
        QByteArray raw;
        const uchar* bytes = nullptr;
        if (encoding == 0) {
            if (qint64(count) * elemSize > qint64(compLen)) return false;
            bytes = base + pos;
        } else if (encoding == 1) {
            raw = inflateZlib(reinterpret_cast<const char*>(base + pos), int(compLen), count * elemSize);
            if (raw.size() < qint64(count) * elemSize) return false;
            bytes = reinterpret_cast<const uchar*>(raw.constData());
        } else {
            return false;
        }
        pos += qint64(compLen);
        out.resize(int(count));
        if (type == 'i') {
            for (quint32 i = 0; i < count; ++i)
                out[int(i)] = qFromLittleEndian<qint32>(bytes + i * 4);
        } else {
            for (quint32 i = 0; i < count; ++i)
                out[int(i)] = qint32(qFromLittleEndian<qint64>(bytes + i * 8));
        }
        return true;
    }

    bool readInt64ArrayProp(qint64& pos, QVector<qint64>& out) const {
        quint8 type = 0;
        if (!readU8(pos, type)) return false;
        if (type != 'l' && type != 'i') return false;
        quint32 count = 0, encoding = 0, compLen = 0;
        if (!readU32(pos, count) || !readU32(pos, encoding) || !readU32(pos, compLen)) return false;
        if (pos + qint64(compLen) > size || count > 2'000'000u) return false;
        const quint32 elemSize = (type == 'l') ? 8u : 4u;
        QByteArray raw;
        const uchar* bytes = nullptr;
        if (encoding == 0) {
            if (qint64(count) * elemSize > qint64(compLen)) return false;
            bytes = base + pos;
        } else if (encoding == 1) {
            raw = inflateZlib(reinterpret_cast<const char*>(base + pos), int(compLen), count * elemSize);
            if (raw.size() < qint64(count) * elemSize) return false;
            bytes = reinterpret_cast<const uchar*>(raw.constData());
        } else {
            return false;
        }
        pos += qint64(compLen);
        out.resize(int(count));
        if (type == 'l') {
            for (quint32 i = 0; i < count; ++i)
                out[int(i)] = qFromLittleEndian<qint64>(bytes + i * 8);
        } else {
            for (quint32 i = 0; i < count; ++i)
                out[int(i)] = qint64(qFromLittleEndian<qint32>(bytes + i * 4));
        }
        return true;
    }

    static QMatrix4x4 matrixFromDoubles(const QVector<double>& vals) {
        QMatrix4x4 m;
        if (vals.size() < 16) return m;
        float* dst = m.data();
        for (int i = 0; i < 16; ++i) dst[i] = float(vals[i]);
        return m;
    }

    static double fpsFromTimeMode(int mode) {
        switch (mode) {
        case 1: return 120.0;
        case 2: return 100.0;
        case 3: return 60.0;
        case 4: return 50.0;
        case 5: return 48.0;
        case 6:
        case 7: return 30.0;
        case 8:
        case 9: return 29.97;
        case 10: return 25.0;
        case 11: return 24.0;
        case 13: return 23.976;
        default: return 24.0;
        }
    }

    struct WalkCtx {
        bool inObjects = false;
        bool inConnections = false;
        bool inGlobalSettings = false;
        bool inUvLayer = false;
        bool inTexOrVideo = false;
        FbxGeomData* curGeom = nullptr;
        FbxModelData* curModel = nullptr;
        FbxClusterData* curCluster = nullptr;
        FbxAnimCurve* curCurve = nullptr;
        FbxAnimCurveNode* curCurveNode = nullptr;
    };

    struct ConnRecord {
        QByteArray kind;
        qint64 child = 0;
        qint64 parent = 0;
        QByteArray prop;
    };
    QVector<ConnRecord> rawConnections;

    void applyConnections() {
        for (const ConnRecord& c : rawConnections) {
            if (c.kind == "OO") {
                if (scene.models.contains(c.child) && scene.models.contains(c.parent)) {
                    scene.modelParent.insert(c.child, c.parent);
                } else if (scene.models.contains(c.parent)) {
                    // Check if child is a Geometry
                    for (const FbxGeomData& g : scene.geoms) {
                        if (g.id == c.child) {
                            scene.geomToModel.insert(c.child, c.parent);
                            break;
                        }
                    }
                }
                if (scene.clusters.contains(c.parent) && scene.models.contains(c.child)) {
                    scene.clusters[c.parent].boneModelId = c.child;
                }
                // Skin -> Geometry or Cluster -> Skin
                bool parentIsGeom = false;
                for (const FbxGeomData& g : scene.geoms) {
                    if (g.id == c.parent) { parentIsGeom = true; break; }
                }
                if (parentIsGeom && !scene.clusters.contains(c.child) && !scene.models.contains(c.child)) {
                    scene.skinToGeom.insert(c.child, c.parent);
                }
            } else if (c.kind == "OP") {
                if (scene.curveNodes.contains(c.child) && scene.models.contains(c.parent)) {
                    if (c.prop == "Lcl Translation") scene.modelAnimT.insert(c.parent, c.child);
                    else if (c.prop == "Lcl Rotation") scene.modelAnimR.insert(c.parent, c.child);
                    else if (c.prop == "Lcl Scaling") scene.modelAnimS.insert(c.parent, c.child);
                } else if (scene.curves.contains(c.child) && scene.curveNodes.contains(c.parent)) {
                    auto& cn = scene.curveNodes[c.parent];
                    if (c.prop == "d|X" || c.prop == "X") cn.curveX = c.child;
                    else if (c.prop == "d|Y" || c.prop == "Y") cn.curveY = c.child;
                    else if (c.prop == "d|Z" || c.prop == "Z") cn.curveZ = c.child;
                }
            }
        }
        // Second pass for Cluster -> Skin -> Geometry now that skinToGeom is complete.
        for (const ConnRecord& c : rawConnections) {
            if (c.kind == "OO" && scene.clusters.contains(c.child)) {
                const qint64 geomId = scene.skinToGeom.value(c.parent, 0);
                if (geomId != 0)
                    scene.geomToClusters[geomId].append(c.child);
            }
        }
    }

    void walkNodes(qint64& pos, qint64 limit, const WalkCtx& ctx, int depth) {
        if (depth > 24) return;
        const qint64 sentinelSize = (version >= 7500) ? 25 : 13;
        while (pos + sentinelSize <= limit) {
            quint64 endOffset = 0, numProps = 0, propListLen = 0;
            quint8 nameLen = 0;
            if (version >= 7500) {
                if (!readU64(pos, endOffset) || !readU64(pos, numProps) || !readU64(pos, propListLen) || !readU8(pos, nameLen))
                    return;
            } else {
                quint32 eo = 0, np = 0, pl = 0;
                if (!readU32(pos, eo) || !readU32(pos, np) || !readU32(pos, pl) || !readU8(pos, nameLen))
                    return;
                endOffset = eo; numProps = np; propListLen = pl;
            }
            if (endOffset == 0 && numProps == 0 && propListLen == 0 && nameLen == 0)
                return;
            if (qint64(endOffset) > limit || pos + nameLen + qint64(propListLen) > qint64(endOffset))
                return;

            const QByteArray name(reinterpret_cast<const char*>(base + pos), nameLen);
            pos += nameLen;
            const qint64 propsStart = pos;
            const qint64 propsEnd = pos + qint64(propListLen);

            if (ctx.inGlobalSettings && name == "P" && numProps >= 5) {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                if (sp.size() >= 5) {
                    if (sp[0].str == "TimeMode") {
                        const int tm = int(sp[4].i64);
                        if (tm != 14) scene.fps = fpsFromTimeMode(tm);
                    } else if (sp[0].str == "CustomFrameRate" && sp[4].f64 > 1.0 && sp[4].f64 <= 240.0) {
                        scene.fps = sp[4].f64;
                    }
                }
            } else if (ctx.inConnections && name == "C" && numProps >= 3) {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                if (sp.size() >= 3) {
                    ConnRecord rec;
                    rec.kind = sp[0].str;
                    rec.child = sp[1].i64;
                    rec.parent = sp[2].i64;
                    if (sp.size() >= 4) rec.prop = sp[3].str;
                    rawConnections.append(std::move(rec));
                }
            } else if (ctx.curGeom) {
                if (name == "Vertices" && numProps >= 1) {
                    qint64 p = propsStart;
                    QVector<double> rawV;
                    if (readDoubleArrayProp(p, rawV) && rawV.size() >= 3) {
                        ctx.curGeom->verts.reserve(rawV.size() / 3);
                        for (qsizetype i = 0; i + 2 < rawV.size(); i += 3)
                            ctx.curGeom->verts.append(QVector3D(float(rawV[i]), float(rawV[i + 1]), float(rawV[i + 2])));
                    }
                } else if (name == "PolygonVertexIndex" && numProps >= 1) {
                    qint64 p = propsStart;
                    readIntArrayProp(p, ctx.curGeom->polyIdx);
                } else if (ctx.inUvLayer && ctx.curGeom->uvs.isEmpty() && name == "UV" && numProps >= 1) {
                    qint64 p = propsStart;
                    QVector<double> rawU;
                    if (readDoubleArrayProp(p, rawU) && rawU.size() >= 2) {
                        ctx.curGeom->uvs.reserve(rawU.size() / 2);
                        for (qsizetype i = 0; i + 1 < rawU.size(); i += 2)
                            ctx.curGeom->uvs.append(QVector2D(float(rawU[i]), float(rawU[i + 1])));
                    }
                } else if (ctx.inUvLayer && ctx.curGeom->uvIdx.isEmpty() && name == "UVIndex" && numProps >= 1) {
                    qint64 p = propsStart;
                    readIntArrayProp(p, ctx.curGeom->uvIdx);
                } else if (ctx.inUvLayer && name == "MappingInformationType" && numProps >= 1) {
                    qint64 p = propsStart;
                    QByteArray s;
                    if (readStringOrRawProp(p, s)) ctx.curGeom->uvMapping = QString::fromUtf8(s);
                } else if (ctx.inUvLayer && name == "ReferenceInformationType" && numProps >= 1) {
                    qint64 p = propsStart;
                    QByteArray s;
                    if (readStringOrRawProp(p, s)) ctx.curGeom->uvRef = QString::fromUtf8(s);
                }
            } else if (ctx.curModel && name == "P" && numProps >= 5) {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                if (sp.size() >= 7) {
                    const QVector3D v3(float(sp[4].f64), float(sp[5].f64), float(sp[6].f64));
                    if (sp[0].str == "Lcl Translation") ctx.curModel->lclT = v3;
                    else if (sp[0].str == "Lcl Rotation") ctx.curModel->lclR = v3;
                    else if (sp[0].str == "Lcl Scaling") ctx.curModel->lclS = v3;
                    else if (sp[0].str == "PreRotation") ctx.curModel->preR = v3;
                    else if (sp[0].str == "PostRotation") ctx.curModel->postR = v3;
                    else if (sp[0].str == "RotationOffset") ctx.curModel->rotOff = v3;
                    else if (sp[0].str == "RotationPivot") ctx.curModel->rotPiv = v3;
                    else if (sp[0].str == "ScalingOffset") ctx.curModel->scaleOff = v3;
                    else if (sp[0].str == "ScalingPivot") ctx.curModel->scalePiv = v3;
                    else if (sp[0].str == "GeometricTranslation") ctx.curModel->geomT = v3;
                    else if (sp[0].str == "GeometricRotation") ctx.curModel->geomR = v3;
                    else if (sp[0].str == "GeometricScaling") ctx.curModel->geomS = v3;
                } else if (sp.size() >= 5 && sp[0].str == "RotationOrder") {
                    ctx.curModel->rotOrder = int(sp[4].i64);
                }
            } else if (ctx.curCluster) {
                if (name == "Indexes" && numProps >= 1) {
                    qint64 p = propsStart;
                    readIntArrayProp(p, ctx.curCluster->indexes);
                } else if (name == "Weights" && numProps >= 1) {
                    qint64 p = propsStart;
                    readDoubleArrayProp(p, ctx.curCluster->weights);
                } else if (name == "Transform" && numProps >= 1) {
                    qint64 p = propsStart;
                    QVector<double> m;
                    if (readDoubleArrayProp(p, m) && m.size() >= 16) {
                        ctx.curCluster->transform = matrixFromDoubles(m);
                        ctx.curCluster->hasTransform = true;
                    }
                } else if (name == "TransformLink" && numProps >= 1) {
                    qint64 p = propsStart;
                    QVector<double> m;
                    if (readDoubleArrayProp(p, m) && m.size() >= 16) {
                        ctx.curCluster->transformLink = matrixFromDoubles(m);
                        ctx.curCluster->hasTransformLink = true;
                    }
                }
            } else if (ctx.curCurve) {
                if (name == "KeyTime" && numProps >= 1) {
                    qint64 p = propsStart;
                    QVector<qint64> ticks;
                    if (readInt64ArrayProp(p, ticks)) {
                        ctx.curCurve->timesSec.resize(ticks.size());
                        for (qsizetype i = 0; i < ticks.size(); ++i)
                            ctx.curCurve->timesSec[i] = double(ticks[i]) / kFbxTicksPerSecond;
                    }
                } else if (name == "KeyValueFloat" && numProps >= 1) {
                    qint64 p = propsStart;
                    QVector<double> vals;
                    if (readDoubleArrayProp(p, vals)) {
                        ctx.curCurve->values.resize(vals.size());
                        for (qsizetype i = 0; i < vals.size(); ++i)
                            ctx.curCurve->values[i] = float(vals[i]);
                    }
                }
            } else if (ctx.curCurveNode && name == "P" && numProps >= 5) {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                if (sp.size() >= 5) {
                    if (sp[0].str == "d|X") ctx.curCurveNode->defaultVal.setX(float(sp[4].f64));
                    else if (sp[0].str == "d|Y") ctx.curCurveNode->defaultVal.setY(float(sp[4].f64));
                    else if (sp[0].str == "d|Z") ctx.curCurveNode->defaultVal.setZ(float(sp[4].f64));
                }
            } else if (ctx.inTexOrVideo) {
                if ((name == "RelativeFilename" || name == "FileName") && numProps >= 1) {
                    qint64 p = propsStart;
                    QByteArray s;
                    if (readStringOrRawProp(p, s) && !s.isEmpty())
                        scene.texturePaths.append(QString::fromUtf8(s));
                } else if (name == "Content" && numProps >= 1) {
                    qint64 p = propsStart;
                    QByteArray rawImg;
                    quint8 pt = 0;
                    if (readStringOrRawProp(p, rawImg, &pt) && !rawImg.isEmpty()) {
                        QImage img;
                        if (img.loadFromData(rawImg))
                            scene.embeddedTextures.append(prepareTextureImage(std::move(img)));
                    }
                }
            }

            pos = propsEnd;
            const bool hasChildBytes = (pos < qint64(endOffset));
            WalkCtx childCtx = ctx;
            if (depth == 0) {
                if (name == "Objects") childCtx.inObjects = true;
                else if (name == "Connections") childCtx.inConnections = true;
                else if (name == "GlobalSettings") childCtx.inGlobalSettings = true;
            }

            if (ctx.inObjects && depth == 1 && name == "Geometry") {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                FbxGeomData geom;
                if (!sp.isEmpty()) geom.id = sp[0].i64;
                childCtx.curGeom = &geom;
                if (hasChildBytes) walkNodes(pos, qint64(endOffset), childCtx, depth + 1);
                if (!geom.verts.isEmpty() && !geom.polyIdx.isEmpty())
                    scene.geoms.append(std::move(geom));
            } else if (ctx.inObjects && depth == 1 && name == "Model") {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                FbxModelData mdl;
                if (!sp.isEmpty()) mdl.id = sp[0].i64;
                if (sp.size() >= 2) mdl.name = QString::fromUtf8(sp[1].str);
                childCtx.curModel = &mdl;
                if (hasChildBytes) walkNodes(pos, qint64(endOffset), childCtx, depth + 1);
                if (mdl.id != 0) scene.models.insert(mdl.id, std::move(mdl));
            } else if (ctx.inObjects && depth == 1 && name == "Deformer") {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                const bool isCluster = (sp.size() >= 3 && sp[2].str == "Cluster");
                if (isCluster && !sp.isEmpty()) {
                    FbxClusterData cl;
                    cl.id = sp[0].i64;
                    childCtx.curCluster = &cl;
                    if (hasChildBytes) walkNodes(pos, qint64(endOffset), childCtx, depth + 1);
                    scene.clusters.insert(cl.id, std::move(cl));
                } else if (hasChildBytes) {
                    walkNodes(pos, qint64(endOffset), childCtx, depth + 1);
                }
            } else if (ctx.inObjects && depth == 1 && name == "AnimationCurve") {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                if (!sp.isEmpty()) {
                    FbxAnimCurve cv;
                    cv.id = sp[0].i64;
                    childCtx.curCurve = &cv;
                    if (hasChildBytes) walkNodes(pos, qint64(endOffset), childCtx, depth + 1);
                    if (!cv.timesSec.isEmpty() && !cv.values.isEmpty())
                        scene.curves.insert(cv.id, std::move(cv));
                }
            } else if (ctx.inObjects && depth == 1 && name == "AnimationCurveNode") {
                const auto sp = readAllScalarProps(propsStart, propsEnd, numProps);
                if (!sp.isEmpty()) {
                    FbxAnimCurveNode cn;
                    cn.id = sp[0].i64;
                    childCtx.curCurveNode = &cn;
                    if (hasChildBytes) walkNodes(pos, qint64(endOffset), childCtx, depth + 1);
                    scene.curveNodes.insert(cn.id, std::move(cn));
                }
            } else if (hasChildBytes) {
                if (ctx.curGeom && name == "LayerElementUV") childCtx.inUvLayer = true;
                if (name == "Texture" || name == "Video") childCtx.inTexOrVideo = true;
                walkNodes(pos, qint64(endOffset), childCtx, depth + 1);
            }
            pos = qint64(endOffset);
        }
    }
};

void attachFbxTextures(Mesh3D& out, const QVector<QImage>& embedded, const QStringList& paths, const QString& baseDir)
{
    if (!embedded.isEmpty()) {
        Material3D mat;
        mat.name = QStringLiteral("FBX Embedded");
        mat.diffuseColor = QVector3D(1.f, 1.f, 1.f);
        mat.diffuseImage = embedded.first();
        out.materials.append(std::move(mat));
        out.subMeshes.append({ 0u, static_cast<uint32_t>(out.indices.size()), 0 });
        return;
    }
    for (const QString& ref : paths) {
        QString resolved;
        QImage img = loadTextureFromPath(ref, baseDir, &resolved);
        if (!img.isNull()) {
            Material3D mat;
            mat.name = QFileInfo(resolved).completeBaseName();
            mat.diffuseColor = QVector3D(1.f, 1.f, 1.f);
            mat.diffuseTexturePath = resolved;
            mat.diffuseImage = std::move(img);
            out.materials.append(std::move(mat));
            out.subMeshes.append({ 0u, static_cast<uint32_t>(out.indices.size()), 0 });
            return;
        }
    }
}

bool loadFbxBinary(const QByteArray& data, const QString& baseDir, Mesh3D& out, QString* error)
{
    if (data.size() < 27) return false;
    FbxBinReader reader;
    reader.base = reinterpret_cast<const uchar*>(data.constData());
    reader.size = data.size();
    reader.baseDir = baseDir;
    qint64 pos = 23;
    if (!reader.readU32(pos, reader.version)) return false;

    FbxBinReader::WalkCtx rootCtx;
    reader.walkNodes(pos, reader.size, rootCtx, 0);
    reader.applyConnections();
    bakeFbxScene(reader.scene, out);

    if (out.isEmpty()) {
        if (error) *error = QStringLiteral("FBX binary file contains no Polygon Geometry nodes.");
        return false;
    }
    attachFbxTextures(out, reader.scene.embeddedTextures, reader.scene.texturePaths, baseDir);
    out.format = QStringLiteral("FBX (Binary v%1)").arg(reader.version);
    out.computeNormals(true);
    out.computeBounds();
    out.ensureUvs();
    out.ensureDefaultSubMesh();
    return true;
}

bool loadFbxAscii(const QByteArray& data, const QString& baseDir, Mesh3D& out, QString* error)
{
    const QString text = QString::fromUtf8(data);
    static const QRegularExpression kGeomHdrRe(QStringLiteral(R"(Geometry:\s*(\d+)\s*,\s*"[^"]*"\s*,\s*"Mesh"\s*\{)"));
    static const QRegularExpression kModelHdrRe(QStringLiteral(R"RE(Model:\s*(\d+)\s*,\s*"([^"]*)"\s*,\s*"[^"]*"\s*\{)RE"));
    static const QRegularExpression kCurveHdrRe(QStringLiteral(R"(AnimationCurve:\s*(\d+)\s*,\s*"[^"]*"\s*,\s*""\s*\{)"));
    static const QRegularExpression kCurveNodeHdrRe(QStringLiteral(R"(AnimationCurveNode:\s*(\d+)\s*,\s*"[^"]*"\s*,\s*""\s*\{)"));
    static const QRegularExpression kConnRe(QStringLiteral(R"RE(C:\s*"(OO|OP)"\s*,\s*(\d+)\s*,\s*(\d+)(?:\s*,\s*"([^"]*)")?)RE"));
    static const QRegularExpression kPropVec3Re(
        QStringLiteral(R"RE(P:\s*"(Lcl Translation|Lcl Rotation|Lcl Scaling|PreRotation|PostRotation|GeometricTranslation|GeometricRotation|GeometricScaling)"\s*,\s*"[^"]*"\s*,\s*"[^"]*"\s*,\s*"[^"]*"\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?))RE"));
    static const QRegularExpression kVertBlockRe(QStringLiteral(R"(Vertices:\s*\*\d+\s*\{\s*a:\s*([^}]+)\})"));
    static const QRegularExpression kIdxBlockRe(QStringLiteral(R"(PolygonVertexIndex:\s*\*\d+\s*\{\s*a:\s*([^}]+)\})"));
    static const QRegularExpression kUvBlockRe(QStringLiteral(R"(\bUV:\s*\*\d+\s*\{\s*a:\s*([^}]+)\})"));
    static const QRegularExpression kUvIdxBlockRe(QStringLiteral(R"(\bUVIndex:\s*\*\d+\s*\{\s*a:\s*([^}]+)\})"));
    static const QRegularExpression kKeyTimeRe(QStringLiteral(R"(KeyTime:\s*\*\d+\s*\{\s*a:\s*([^}]+)\})"));
    static const QRegularExpression kKeyValRe(QStringLiteral(R"(KeyValueFloat:\s*\*\d+\s*\{\s*a:\s*([^}]+)\})"));
    static const QRegularExpression kTexFileRe(QStringLiteral(R"RE((?:RelativeFilename|FileName):\s*"([^"]+)")RE"));

    auto extractBraceBlock = [&](qsizetype openEnd) -> QString {
        int depth = 1;
        qsizetype i = openEnd;
        while (i < text.size() && depth > 0) {
            if (text[i] == QLatin1Char('{')) ++depth;
            else if (text[i] == QLatin1Char('}')) --depth;
            ++i;
        }
        return text.mid(openEnd, std::max<qsizetype>(0, i - openEnd - 1));
    };

    FbxScene scene;
    auto git = kGeomHdrRe.globalMatch(text);
    while (git.hasNext()) {
        const auto m = git.next();
        const QString body = extractBraceBlock(m.capturedEnd());
        FbxGeomData g;
        g.id = m.captured(1).toLongLong();
        if (const auto vm = kVertBlockRe.match(body); vm.hasMatch()) {
            const QStringList parts = vm.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
            g.verts.reserve(parts.size() / 3);
            for (qsizetype i = 0; i + 2 < parts.size(); i += 3)
                g.verts.append(QVector3D(parts[i].toFloat(), parts[i + 1].toFloat(), parts[i + 2].toFloat()));
        }
        if (const auto im = kIdxBlockRe.match(body); im.hasMatch()) {
            const QStringList parts = im.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
            g.polyIdx.reserve(parts.size());
            for (const QString& s : parts) {
                bool ok = false;
                const int v = s.toInt(&ok);
                if (ok) g.polyIdx.append(v);
            }
        }
        if (const auto um = kUvBlockRe.match(body); um.hasMatch()) {
            const QStringList parts = um.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
            g.uvs.reserve(parts.size() / 2);
            for (qsizetype i = 0; i + 1 < parts.size(); i += 2)
                g.uvs.append(QVector2D(parts[i].toFloat(), parts[i + 1].toFloat()));
        }
        if (const auto uim = kUvIdxBlockRe.match(body); uim.hasMatch()) {
            const QStringList parts = uim.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
            g.uvIdx.reserve(parts.size());
            for (const QString& s : parts) {
                bool ok = false;
                const int v = s.toInt(&ok);
                if (ok) g.uvIdx.append(v);
            }
        }
        if (!g.verts.isEmpty() && !g.polyIdx.isEmpty())
            scene.geoms.append(std::move(g));
    }

    // Fallback for simplified ASCII FBX without numeric Geometry IDs.
    if (scene.geoms.isEmpty()) {
        auto vit = kVertBlockRe.globalMatch(text);
        while (vit.hasNext()) {
            const QString nums = vit.next().captured(1);
            const QStringList parts = nums.split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
            FbxGeomData g;
            g.verts.reserve(parts.size() / 3);
            for (qsizetype i = 0; i + 2 < parts.size(); i += 3)
                g.verts.append(QVector3D(parts[i].toFloat(), parts[i + 1].toFloat(), parts[i + 2].toFloat()));
            scene.geoms.append(std::move(g));
        }
        int idxCursor = 0;
        auto iit = kIdxBlockRe.globalMatch(text);
        while (iit.hasNext() && idxCursor < scene.geoms.size()) {
            const QStringList parts = iit.next().captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
            auto& g = scene.geoms[idxCursor++];
            for (const QString& s : parts) {
                bool ok = false;
                const int v = s.toInt(&ok);
                if (ok) g.polyIdx.append(v);
            }
        }
    }

    auto mit = kModelHdrRe.globalMatch(text);
    while (mit.hasNext()) {
        const auto m = mit.next();
        FbxModelData mdl;
        mdl.id = m.captured(1).toLongLong();
        mdl.name = m.captured(2);
        const QString body = extractBraceBlock(m.capturedEnd());
        auto pit = kPropVec3Re.globalMatch(body);
        while (pit.hasNext()) {
            const auto pm = pit.next();
            const QString prop = pm.captured(1);
            const QVector3D v3(pm.captured(2).toFloat(), pm.captured(3).toFloat(), pm.captured(4).toFloat());
            if (prop == QLatin1String("Lcl Translation")) mdl.lclT = v3;
            else if (prop == QLatin1String("Lcl Rotation")) mdl.lclR = v3;
            else if (prop == QLatin1String("Lcl Scaling")) mdl.lclS = v3;
            else if (prop == QLatin1String("PreRotation")) mdl.preR = v3;
            else if (prop == QLatin1String("PostRotation")) mdl.postR = v3;
            else if (prop == QLatin1String("GeometricTranslation")) mdl.geomT = v3;
            else if (prop == QLatin1String("GeometricRotation")) mdl.geomR = v3;
            else if (prop == QLatin1String("GeometricScaling")) mdl.geomS = v3;
        }
        if (mdl.id != 0) scene.models.insert(mdl.id, std::move(mdl));
    }

    auto cnit = kCurveNodeHdrRe.globalMatch(text);
    while (cnit.hasNext()) {
        FbxAnimCurveNode cn;
        cn.id = cnit.next().captured(1).toLongLong();
        if (cn.id != 0) scene.curveNodes.insert(cn.id, cn);
    }

    auto cit = kCurveHdrRe.globalMatch(text);
    while (cit.hasNext()) {
        const auto m = cit.next();
        FbxAnimCurve cv;
        cv.id = m.captured(1).toLongLong();
        const QString body = extractBraceBlock(m.capturedEnd());
        if (const auto tm = kKeyTimeRe.match(body); tm.hasMatch()) {
            for (const QString& s : tm.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts)) {
                bool ok = false;
                const qint64 ticks = s.toLongLong(&ok);
                if (ok) cv.timesSec.append(double(ticks) / FbxBinReader::kFbxTicksPerSecond);
            }
        }
        if (const auto vm = kKeyValRe.match(body); vm.hasMatch()) {
            for (const QString& s : vm.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts)) {
                bool ok = false;
                const float v = s.toFloat(&ok);
                if (ok) cv.values.append(v);
            }
        }
        if (cv.id != 0 && !cv.timesSec.isEmpty() && !cv.values.isEmpty())
            scene.curves.insert(cv.id, std::move(cv));
    }

    auto coit = kConnRe.globalMatch(text);
    while (coit.hasNext()) {
        const auto m = coit.next();
        const QString kind = m.captured(1);
        const qint64 child = m.captured(2).toLongLong();
        const qint64 parent = m.captured(3).toLongLong();
        const QString prop = m.captured(4);
        if (kind == QLatin1String("OO")) {
            if (scene.models.contains(child) && scene.models.contains(parent)) {
                scene.modelParent.insert(child, parent);
            } else if (scene.models.contains(parent)) {
                for (const FbxGeomData& g : scene.geoms) {
                    if (g.id == child) { scene.geomToModel.insert(child, parent); break; }
                }
            }
        } else if (kind == QLatin1String("OP")) {
            if (scene.curveNodes.contains(child) && scene.models.contains(parent)) {
                if (prop == QLatin1String("Lcl Translation")) scene.modelAnimT.insert(parent, child);
                else if (prop == QLatin1String("Lcl Rotation")) scene.modelAnimR.insert(parent, child);
                else if (prop == QLatin1String("Lcl Scaling")) scene.modelAnimS.insert(parent, child);
            } else if (scene.curves.contains(child) && scene.curveNodes.contains(parent)) {
                auto& cn = scene.curveNodes[parent];
                if (prop == QLatin1String("d|X") || prop == QLatin1String("X")) cn.curveX = child;
                else if (prop == QLatin1String("d|Y") || prop == QLatin1String("Y")) cn.curveY = child;
                else if (prop == QLatin1String("d|Z") || prop == QLatin1String("Z")) cn.curveZ = child;
            }
        }
    }

    bakeFbxScene(scene, out);

    QStringList texPaths;
    auto tit = kTexFileRe.globalMatch(text);
    while (tit.hasNext()) texPaths.append(tit.next().captured(1));
    attachFbxTextures(out, {}, texPaths, baseDir);

    if (out.isEmpty()) {
        if (error) *error = QStringLiteral("FBX ASCII file contains no mesh geometry.");
        return false;
    }
    out.format = QStringLiteral("FBX (ASCII)");
    out.computeNormals(true);
    out.computeBounds();
    out.ensureUvs();
    out.ensureDefaultSubMesh();
    return true;
}

bool loadFbxBytes(const QByteArray& data, const QString& baseDir, Mesh3D& out, QString* error)
{
    out.clear();
    static constexpr char kMagic[] = "Kaydara FBX Binary  ";
    if (data.size() >= 27 && std::memcmp(data.constData(), kMagic, 20) == 0)
        return loadFbxBinary(data, baseDir, out, error);
    return loadFbxAscii(data, baseDir, out, error);
}

// ============================================================================ USD / USDA / USDZ (+ UVs & UsdUVTexture)
// The regex reader that came before the scene reader; kept as a fallback for files the scene
// reader cannot parse.
bool loadUsdaBytesLegacy(const QByteArray& data, const QString& baseDir, QZipReader* usdzZip, Mesh3D& out, QString* error)
{
    out.clear();
    if (data.startsWith("PXR-USDC")) {
        if (error) {
            *error = QStringLiteral(
                "Binary USD Crate (.usdc) requires external OpenUSD (pxr). "
                "Please export as ASCII USD (.usda), .fbx, or .obj for direct built-in loading.");
        }
        return false;
    }

    const QString text = QString::fromUtf8(data);
    static const QRegularExpression kFpsRe(QStringLiteral(R"((?:framesPerSecond|timeCodesPerSecond)\s*=\s*([0-9]*\.?[0-9]+))"));
    if (const auto fm = kFpsRe.match(text); fm.hasMatch()) {
        const double f = fm.captured(1).toDouble();
        if (f > 1.0 && f <= 240.0) out.animationFps = f;
    }

    static const QRegularExpression kMeshDefRe(QStringLiteral(R"(def\s+Mesh\b[^{]*\{)"));
    static const QRegularExpression kPointsRe(QStringLiteral(R"(point3f\[\]\s+points\s*=\s*\[([^\]]+)\])"));
    static const QRegularExpression kTimeSamplesHeaderRe(QStringLiteral(R"(point3f\[\]\s+points\.timeSamples\s*=\s*\{)"));
    static const QRegularExpression kTimeSampleEntryRe(QStringLiteral(R"(([-+]?[0-9]*\.?[0-9]+)\s*:\s*\[([^\]]+)\])"));
    static const QRegularExpression kXformTsHeaderRe(
        QStringLiteral(R"(xformOp:(translate|rotateXYZ|scale)(?::\w+)?\.timeSamples\s*=\s*\{)"));
    static const QRegularExpression kXformTsEntryRe(
        QStringLiteral(R"(([-+]?[0-9]*\.?[0-9]+)\s*:\s*\(\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*\))"));
    static const QRegularExpression kCountsRe(QStringLiteral(R"(int\[\]\s+faceVertexCounts\s*=\s*\[([^\]]+)\])"));
    static const QRegularExpression kIndicesRe(QStringLiteral(R"(int\[\]\s+faceVertexIndices\s*=\s*\[([^\]]+)\])"));
    static const QRegularExpression kStRe(QStringLiteral(R"(texCoord2f\[\]\s+(?:primvars:)?(?:st|UVMap)\s*=\s*\[([^\]]+)\])"));
    static const QRegularExpression kStIdxRe(QStringLiteral(R"(int\[\]\s+(?:primvars:)?(?:st|UVMap):indices\s*=\s*\[([^\]]+)\])"));
    static const QRegularExpression kTuple3Re(
        QStringLiteral(R"(\(\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*\))"));
    static const QRegularExpression kTuple2Re(
        QStringLiteral(R"(\(\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*\))"));
    static const QRegularExpression kTranslateRe(
        QStringLiteral(R"(xformOp:translate(?::\w+)?\s*=\s*\(\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*\))"));
    static const QRegularExpression kRotateRe(
        QStringLiteral(R"(xformOp:rotateXYZ(?::\w+)?\s*=\s*\(\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*\))"));
    static const QRegularExpression kScaleRe(
        QStringLiteral(R"(xformOp:scale(?::\w+)?\s*=\s*\(\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*,\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?)\s*\))"));
    static const QRegularExpression kTexAssetRe(QStringLiteral(R"(asset\s+inputs:file\s*=\s*@([^@]+)@)"));
    static const QRegularExpression kDiffColorRe(
        QStringLiteral(R"(color3f\s+inputs:diffuseColor\s*=\s*\(\s*([-+]?[0-9]*\.?[0-9]+)\s*,\s*([-+]?[0-9]*\.?[0-9]+)\s*,\s*([-+]?[0-9]*\.?[0-9]+)\s*\))"));

    auto parseBlock = [&](const QString& block) {
        const auto pm = kPointsRe.match(block);
        const auto cm = kCountsRe.match(block);
        const auto im = kIndicesRe.match(block);
        if (!cm.hasMatch() || !im.hasMatch()) return;

        // Parse USD `point3f[] points.timeSamples = { frame: [(x,y,z), ...], ... }`
        QVector<QPair<double, QVector<QVector3D>>> sampledFrames;
        if (const auto tsh = kTimeSamplesHeaderRe.match(block); tsh.hasMatch()) {
            qsizetype s = tsh.capturedEnd();
            int depth = 1;
            qsizetype i = s;
            while (i < block.size() && depth > 0) {
                if (block[i] == QLatin1Char('{')) ++depth;
                else if (block[i] == QLatin1Char('}')) --depth;
                ++i;
            }
            const QString tsBody = block.mid(s, std::max<qsizetype>(0, i - s - 1));
            auto eit = kTimeSampleEntryRe.globalMatch(tsBody);
            while (eit.hasNext() && sampledFrames.size() < 4096) {
                const auto em = eit.next();
                const double t = em.captured(1).toDouble();
                QVector<QVector3D> pts;
                auto tit = kTuple3Re.globalMatch(em.captured(2));
                while (tit.hasNext() && pts.size() < kMaxVertices) {
                    const auto m = tit.next();
                    pts.append(QVector3D(m.captured(1).toFloat(), m.captured(2).toFloat(), m.captured(3).toFloat()));
                }
                if (!pts.isEmpty()) sampledFrames.append({ t, std::move(pts) });
            }
            std::sort(sampledFrames.begin(), sampledFrames.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
        }
        if (!pm.hasMatch() && sampledFrames.isEmpty()) return;

        QVector3D translate(0, 0, 0);
        QVector3D rotateDeg(0, 0, 0);
        QVector3D scale(1, 1, 1);
        if (const auto tm = kTranslateRe.match(block); tm.hasMatch())
            translate = QVector3D(tm.captured(1).toFloat(), tm.captured(2).toFloat(), tm.captured(3).toFloat());
        if (const auto rm = kRotateRe.match(block); rm.hasMatch())
            rotateDeg = QVector3D(rm.captured(1).toFloat(), rm.captured(2).toFloat(), rm.captured(3).toFloat());
        if (const auto sm = kScaleRe.match(block); sm.hasMatch())
            scale = QVector3D(sm.captured(1).toFloat(), sm.captured(2).toFloat(), sm.captured(3).toFloat());

        // Also parse xformOp:{translate,rotateXYZ,scale}.timeSamples
        QMap<double, QVector3D> tsTranslate, tsRotate, tsScale;
        QVector<double> xformTimes;
        auto xit = kXformTsHeaderRe.globalMatch(block);
        while (xit.hasNext()) {
            const auto xm = xit.next();
            const QString op = xm.captured(1);
            qsizetype s = xm.capturedEnd();
            int depth = 1;
            qsizetype i = s;
            while (i < block.size() && depth > 0) {
                if (block[i] == QLatin1Char('{')) ++depth;
                else if (block[i] == QLatin1Char('}')) --depth;
                ++i;
            }
            const QString body = block.mid(s, std::max<qsizetype>(0, i - s - 1));
            auto eit = kXformTsEntryRe.globalMatch(body);
            while (eit.hasNext()) {
                const auto em = eit.next();
                const double t = em.captured(1).toDouble();
                const QVector3D v(em.captured(2).toFloat(), em.captured(3).toFloat(), em.captured(4).toFloat());
                if (op == QLatin1String("translate")) tsTranslate.insert(t, v);
                else if (op == QLatin1String("rotateXYZ")) tsRotate.insert(t, v);
                else if (op == QLatin1String("scale")) tsScale.insert(t, v);
                xformTimes.append(t);
            }
        }
        std::sort(xformTimes.begin(), xformTimes.end());
        xformTimes.erase(std::unique(xformTimes.begin(), xformTimes.end(),
                                     [](double a, double b) { return std::abs(a - b) < 1e-6; }),
                         xformTimes.end());

        auto evalMapVec3 = [](const QMap<double, QVector3D>& m, double t, const QVector3D& fallback) -> QVector3D {
            if (m.isEmpty()) return fallback;
            auto it = m.lowerBound(t);
            if (it == m.begin()) return it.value();
            if (it == m.end()) return std::prev(it).value();
            auto prev = std::prev(it);
            const double span = it.key() - prev.key();
            if (span <= 1e-9) return it.value();
            const float a = float((t - prev.key()) / span);
            return prev.value() * (1.f - a) + it.value() * a;
        };

        auto makeXform = [&](const QVector3D& t, const QVector3D& r, const QVector3D& s) {
            QMatrix4x4 m;
            m.translate(t);
            if (!r.isNull()) m *= fbxEulerMatrix(r, 0);
            m.scale(s);
            return m;
        };

        QVector<QVector3D> baseLocalVerts;
        if (sampledFrames.isEmpty()) {
            auto tit = kTuple3Re.globalMatch(pm.captured(1));
            while (tit.hasNext() && baseLocalVerts.size() < kMaxVertices) {
                const auto m = tit.next();
                baseLocalVerts.append(QVector3D(m.captured(1).toFloat(), m.captured(2).toFloat(), m.captured(3).toFloat()));
            }
        }

        // Build unified per-frame vertex list (supports points.timeSamples, xformOp.timeSamples, or both).
        QVector<QVector<QVector3D>> rawFrames;
        if (!sampledFrames.isEmpty()) {
            rawFrames.reserve(sampledFrames.size());
            for (const auto& sf : sampledFrames) {
                const QMatrix4x4 xf = makeXform(evalMapVec3(tsTranslate, sf.first, translate),
                                                evalMapVec3(tsRotate, sf.first, rotateDeg),
                                                evalMapVec3(tsScale, sf.first, scale));
                QVector<QVector3D> pts;
                pts.reserve(sf.second.size());
                for (const QVector3D& p : sf.second) pts.append(xf.map(p));
                rawFrames.append(std::move(pts));
            }
        } else if (xformTimes.size() > 1) {
            rawFrames.reserve(xformTimes.size());
            for (double t : xformTimes) {
                const QMatrix4x4 xf = makeXform(evalMapVec3(tsTranslate, t, translate),
                                                evalMapVec3(tsRotate, t, rotateDeg),
                                                evalMapVec3(tsScale, t, scale));
                QVector<QVector3D> pts;
                pts.reserve(baseLocalVerts.size());
                for (const QVector3D& p : baseLocalVerts) pts.append(xf.map(p));
                rawFrames.append(std::move(pts));
            }
        }

        QVector<QVector3D> rawVerts;
        if (!rawFrames.isEmpty()) {
            rawVerts = rawFrames.first();
        } else {
            const QMatrix4x4 xf = makeXform(translate, rotateDeg, scale);
            rawVerts.reserve(baseLocalVerts.size());
            for (const QVector3D& p : baseLocalVerts) rawVerts.append(xf.map(p));
        }
        if (rawVerts.isEmpty()) return;

        QVector<QVector2D> rawSt;
        if (const auto stm = kStRe.match(block); stm.hasMatch()) {
            auto uvit = kTuple2Re.globalMatch(stm.captured(1));
            while (uvit.hasNext()) {
                const auto m = uvit.next();
                rawSt.append(QVector2D(m.captured(1).toFloat(), m.captured(2).toFloat()));
            }
        }
        QVector<int> stIndices;
        if (const auto stim = kStIdxRe.match(block); stim.hasMatch()) {
            for (const QString& s : stim.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts))
                stIndices.append(s.toInt());
        }

        const QStringList countStrs = cm.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
        const QStringList idxStrs = im.captured(1).split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
        const qsizetype prevVertCount = out.vertices.size();

        if (rawSt.isEmpty()) {
            QVector<uint32_t> tris;
            QVector<uint32_t> poly;
            qsizetype cursor = 0;
            for (const QString& cs : countStrs) {
                const int cnt = cs.toInt();
                if (cnt < 3 || cursor + cnt > idxStrs.size()) { cursor += std::max(0, cnt); continue; }
                poly.clear();
                for (int k = 0; k < cnt; ++k) {
                    const int idx = idxStrs[cursor + k].toInt();
                    if (idx >= 0 && idx < rawVerts.size()) poly.append(uint32_t(idx));
                }
                cursor += cnt;
                appendFanTriangles(poly, tris, uint32_t(rawVerts.size()));
            }
            mergeMesh(out, rawVerts, tris);
            if (out.vertices.size() > prevVertCount)
                mergeAnimatedFrames(out, prevVertCount, rawVerts, rawFrames);
        } else {
            // Support both faceVarying and vertex UVs cleanly by expanding face vertices,
            // preserving exact vertex-index mapping so animated frames expand identically.
            const bool faceVarying = (!stIndices.isEmpty()) || (rawSt.size() == idxStrs.size() && rawSt.size() != rawVerts.size());
            QVector<QVector3D> expVerts;
            QVector<QVector2D> expUvs;
            QVector<int> sourceCtrlIdx;
            QVector<uint32_t> tris;
            QVector<uint32_t> poly;
            qsizetype cursor = 0;
            for (const QString& cs : countStrs) {
                const int cnt = cs.toInt();
                if (cnt < 3 || cursor + cnt > idxStrs.size()) { cursor += std::max(0, cnt); continue; }
                poly.clear();
                for (int k = 0; k < cnt; ++k) {
                    const qsizetype fv = cursor + k;
                    const int vIdx = idxStrs[fv].toInt();
                    if (vIdx < 0 || vIdx >= rawVerts.size()) continue;
                    QVector2D uv(0.f, 0.f);
                    if (faceVarying) {
                        const int uIdx = (!stIndices.isEmpty() && fv < stIndices.size()) ? stIndices[fv] : int(fv);
                        if (uIdx >= 0 && uIdx < rawSt.size()) uv = rawSt[uIdx];
                    } else if (vIdx < rawSt.size()) {
                        uv = rawSt[vIdx];
                    }
                    const uint32_t outIdx = static_cast<uint32_t>(expVerts.size());
                    expVerts.append(rawVerts[vIdx]);
                    expUvs.append(uv);
                    sourceCtrlIdx.append(vIdx);
                    poly.append(outIdx);
                }
                cursor += cnt;
                appendFanTriangles(poly, tris, static_cast<uint32_t>(expVerts.size()));
            }
            mergeMesh(out, expVerts, tris, expUvs);
            if (out.vertices.size() > prevVertCount) {
                QVector<QVector<QVector3D>> expFrames;
                if (rawFrames.size() > 1) {
                    expFrames.resize(rawFrames.size());
                    for (qsizetype f = 0; f < rawFrames.size(); ++f) {
                        const QVector<QVector3D>& rf = rawFrames[f];
                        if (rf.size() != rawVerts.size()) {
                            expFrames[f] = expVerts;
                            continue;
                        }
                        expFrames[f].resize(sourceCtrlIdx.size());
                        for (qsizetype i = 0; i < sourceCtrlIdx.size(); ++i)
                            expFrames[f][i] = rf[sourceCtrlIdx[i]];
                    }
                }
                mergeAnimatedFrames(out, prevVertCount, expVerts, expFrames);
            }
        }
    };

    bool foundDef = false;
    auto mit = kMeshDefRe.globalMatch(text);
    while (mit.hasNext()) {
        foundDef = true;
        const auto m = mit.next();
        qsizetype start = m.capturedEnd();
        int depth = 1;
        qsizetype i = start;
        while (i < text.size() && depth > 0) {
            if (text[i] == QLatin1Char('{')) ++depth;
            else if (text[i] == QLatin1Char('}')) --depth;
            ++i;
        }
        parseBlock(text.mid(start, std::max<qsizetype>(0, i - start - 1)));
    }
    if (!foundDef) parseBlock(text);

    if (out.isEmpty()) {
        if (error) *error = QStringLiteral("USD file contains no readable Mesh primitives (points/faceVertexCounts/faceVertexIndices).");
        return false;
    }

    // Extract UsdUVTexture / UsdPreviewSurface material texture or diffuse color.
    Material3D mat;
    mat.name = QStringLiteral("USD Material");
    bool haveMat = false;
    if (const auto dm = kDiffColorRe.match(text); dm.hasMatch()) {
        mat.diffuseColor = QVector3D(
            std::clamp(dm.captured(1).toFloat(), 0.f, 1.f),
            std::clamp(dm.captured(2).toFloat(), 0.f, 1.f),
            std::clamp(dm.captured(3).toFloat(), 0.f, 1.f));
        haveMat = true;
    }
    auto taxIt = kTexAssetRe.globalMatch(text);
    while (taxIt.hasNext()) {
        QString assetRef = taxIt.next().captured(1).trimmed();
        assetRef.replace(QLatin1Char('\\'), QLatin1Char('/'));
        if (assetRef.startsWith(QLatin1String("./"))) assetRef = assetRef.mid(2);
        QImage img;
        QString resolved;
        if (usdzZip) {
            QByteArray zbytes = usdzZip->fileData(assetRef);
            if (zbytes.isEmpty()) {
                const QString fname = QFileInfo(assetRef).fileName();
                for (const auto& info : usdzZip->fileInfoList()) {
                    if (QFileInfo(info.filePath).fileName().compare(fname, Qt::CaseInsensitive) == 0) {
                        zbytes = usdzZip->fileData(info.filePath);
                        resolved = info.filePath;
                        break;
                    }
                }
            } else {
                resolved = assetRef;
            }
            if (!zbytes.isEmpty() && img.loadFromData(zbytes)) img = prepareTextureImage(std::move(img));
        }
        if (img.isNull()) img = loadTextureFromPath(assetRef, baseDir, &resolved);
        if (!img.isNull()) {
            mat.diffuseImage = std::move(img);
            mat.diffuseTexturePath = resolved;
            mat.diffuseColor = QVector3D(1.f, 1.f, 1.f);
            haveMat = true;
            break;
        }
    }
    if (haveMat) {
        out.materials.append(std::move(mat));
        out.subMeshes.append({ 0u, static_cast<uint32_t>(out.indices.size()), 0 });
    }

    out.format = QStringLiteral("USD (ASCII)");
    out.computeNormals(true);
    out.computeBounds();
    out.ensureUvs();
    out.ensureDefaultSubMesh();
    return true;
}

QImage loadUsdTexture(const QString& asset, const QString& baseDir, QZipReader* usdzZip, QString* resolved)
{
    QString ref = asset.trimmed();
    ref.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (ref.startsWith(QLatin1String("./"))) ref = ref.mid(2);
    QImage img;
    if (usdzZip) {
        QByteArray bytes = usdzZip->fileData(ref);
        QString found = ref;
        if (bytes.isEmpty()) {
            const QString fname = QFileInfo(ref).fileName();
            for (const auto& info : usdzZip->fileInfoList())
                if (QFileInfo(info.filePath).fileName().compare(fname, Qt::CaseInsensitive) == 0) {
                    bytes = usdzZip->fileData(info.filePath);
                    found = info.filePath;
                    break;
                }
        }
        if (!bytes.isEmpty() && img.loadFromData(bytes)) {
            if (resolved) *resolved = found;
            return prepareTextureImage(std::move(img));
        }
    }
    return loadTextureFromPath(ref, baseDir, resolved);
}

bool loadUsdaBytes(const QByteArray& data, const QString& baseDir, QZipReader* usdzZip, Mesh3D& out, QString* error)
{
    if (data.startsWith("#usda")) {
        QString sceneError;
        const UsdTextureLoader tex = [&](const QString& asset, QString* resolved) {
            return loadUsdTexture(asset, baseDir, usdzZip, resolved);
        };
        if (buildUsdScene(data, tex, out, &sceneError)) return true;
        out.clear();
    }
    return loadUsdaBytesLegacy(data, baseDir, usdzZip, out, error);
}

bool loadUsdzFile(const QString& path, Mesh3D& out, QString* error)
{
    QZipReader zip(path);
    if (!zip.isReadable()) {
        if (error) *error = QStringLiteral("Could not open USDZ archive.");
        return false;
    }
    const QString baseDir = QFileInfo(path).absolutePath();
    const auto infos = zip.fileInfoList();
    QString fallbackUsdc;
    for (const auto& info : infos) {
        const QString lower = info.filePath.toLower();
        if (lower.endsWith(QLatin1String(".usda")) || lower.endsWith(QLatin1String(".usd"))) {
            const QByteArray bytes = zip.fileData(info.filePath);
            if (bytes.startsWith("PXR-USDC")) {
                fallbackUsdc = info.filePath;
                continue;
            }
            if (loadUsdaBytes(bytes, baseDir, &zip, out, error)) {
                out.format = QStringLiteral("USDZ");
                return true;
            }
        } else if (lower.endsWith(QLatin1String(".usdc"))) {
            fallbackUsdc = info.filePath;
        }
    }
    if (!fallbackUsdc.isEmpty()) {
        if (error) {
            *error = QStringLiteral(
                "USDZ archive contains binary Crate (.usdc) payload (%1) which requires OpenUSD (pxr). "
                "Export as ASCII .usda, .fbx, or .obj for built-in viewing.").arg(fallbackUsdc);
        }
    } else if (error && error->isEmpty()) {
        *error = QStringLiteral("No USD scene found inside USDZ archive.");
    }
    return false;
}

// ============================================================================ Alembic (.abc Ogawa)
struct OgawaReader {
    const uchar* base = nullptr;
    qint64 size = 0;

    static constexpr quint64 kDataFlag = (quint64(1) << 63);
    static constexpr quint64 kOffsetMask = ~kDataFlag;

    bool readU64(qint64 off, quint64& out) const {
        if (off < 0 || off + 8 > size) return false;
        out = qFromLittleEndian<quint64>(base + off);
        return true;
    }

    QVector<quint64> groupChildren(quint64 rawOffset) const {
        QVector<quint64> children;
        if (rawOffset & kDataFlag) return children;
        const qint64 off = qint64(rawOffset);
        if (off == 0 || off + 8 > size) return children;
        quint64 count = 0;
        if (!readU64(off, count) || count > 65536) return children;
        if (off + 8 + qint64(count) * 8 > size) return children;
        children.resize(int(count));
        for (quint64 i = 0; i < count; ++i)
            children[int(i)] = qFromLittleEndian<quint64>(base + off + 8 + qint64(i) * 8);
        return children;
    }

    QByteArray readData(quint64 rawOffset) const {
        if (!(rawOffset & kDataFlag)) return {};
        const qint64 off = qint64(rawOffset & kOffsetMask);
        if (off == 0 || off + 8 > size) return {};
        quint64 len = 0;
        if (!readU64(off, len)) return {};
        if (len == 0 || len > 128u * 1024u * 1024u || off + 8 + qint64(len) > size) return {};
        return QByteArray(reinterpret_cast<const char*>(base + off + 8), int(len));
    }

    void extractFromGeomGroup(quint64 groupOff, Mesh3D& out, int depth) const {
        if (depth > 20) return;
        const auto children = groupChildren(groupOff);
        if (children.isEmpty()) return;

        QByteArray header;
        if (children.last() & kDataFlag) header = readData(children.last());

        const bool looksLikePolyGeom =
            header.contains(".faceIndices") && header.contains(".faceCounts") && header.contains("P");

        if (looksLikePolyGeom && children.size() >= 4) {
            QVector<QVector3D> bestPos;
            QVector<qint32> bestIndices;
            QVector<qint32> bestCounts;

            QStringList orderedNames;
            {
                struct Token { int pos; QString name; };
                QVector<Token> tokens;
                for (const char* key : { "P", ".faceIndices", ".faceCounts", ".selfBnds", "N", "uv", ".velocities", ".arbGeomParams" }) {
                    const QByteArray needle(key);
                    int idx = header.indexOf(needle);
                    while (idx >= 0) {
                        const bool prevOk = (idx == 0) || !std::isalpha(static_cast<unsigned char>(header[idx - 1]));
                        const int after = idx + needle.size();
                        const bool nextOk = (after >= header.size()) || !std::isalpha(static_cast<unsigned char>(header[after]));
                        if (prevOk && nextOk) {
                            tokens.append({ idx, QString::fromLatin1(key) });
                            break;
                        }
                        idx = header.indexOf(needle, idx + 1);
                    }
                }
                std::sort(tokens.begin(), tokens.end(), [](const Token& a, const Token& b) { return a.pos < b.pos; });
                for (const auto& t : tokens) orderedNames.append(t.name);
            }

            auto firstSampleBytes = [&](quint64 child) -> QByteArray {
                if (child & kDataFlag) return readData(child);
                const auto sub = groupChildren(child);
                for (quint64 s : sub) {
                    if (s & kDataFlag) {
                        QByteArray d = readData(s);
                        if (!d.isEmpty()) return d;
                    }
                }
                return {};
            };
            auto allSampleBytes = [&](quint64 child) -> QVector<QByteArray> {
                QVector<QByteArray> samples;
                if (child & kDataFlag) {
                    QByteArray d = readData(child);
                    if (!d.isEmpty()) samples.append(std::move(d));
                    return samples;
                }
                const auto sub = groupChildren(child);
                for (quint64 s : sub) {
                    if (s & kDataFlag) {
                        QByteArray d = readData(s);
                        if (!d.isEmpty()) samples.append(std::move(d));
                        if (samples.size() >= 4096) break;
                    }
                }
                return samples;
            };

            auto decodeFloat3 = [](const QByteArray& raw) -> QVector<QVector3D> {
                int start = 0;
                if (raw.size() >= 28 && (raw.size() - 16) % 12 == 0) start = 16;
                else if (raw.size() >= 12 && raw.size() % 12 == 0) start = 0;
                else return {};
                const int count = (raw.size() - start) / 12;
                if (count <= 0 || count > kMaxVertices) return {};
                QVector<QVector3D> pts;
                pts.reserve(count);
                const char* ptr = raw.constData() + start;
                for (int i = 0; i < count; ++i) {
                    float xyz[3];
                    std::memcpy(xyz, ptr + i * 12, 12);
                    if (!std::isfinite(xyz[0]) || !std::isfinite(xyz[1]) || !std::isfinite(xyz[2])) return {};
                    pts.append(QVector3D(xyz[0], xyz[1], xyz[2]));
                }
                return pts;
            };

            auto decodeInt32 = [](const QByteArray& raw) -> QVector<qint32> {
                int start = 0;
                if (raw.size() > 16 && (raw.size() - 16) % 4 == 0) start = 16;
                else if (raw.size() >= 4 && raw.size() % 4 == 0) start = 0;
                else return {};
                const int count = (raw.size() - start) / 4;
                if (count <= 0 || count > kMaxIndices) return {};
                QVector<qint32> vals;
                vals.reserve(count);
                const uchar* ptr = reinterpret_cast<const uchar*>(raw.constData() + start);
                for (int i = 0; i < count; ++i)
                    vals.append(qFromLittleEndian<qint32>(ptr + i * 4));
                return vals;
            };

            const qsizetype numPropChildren = children.size() - 1;
            QVector<QVector<QVector3D>> posFrames;
            qsizetype pChildIdx = -1;
            if (orderedNames.size() == numPropChildren) {
                for (qsizetype i = 0; i < numPropChildren; ++i) {
                    if (orderedNames[i] == QLatin1String("P")) {
                        pChildIdx = i;
                    } else {
                        const QByteArray raw = firstSampleBytes(children[i]);
                        if (orderedNames[i] == QLatin1String(".faceIndices")) bestIndices = decodeInt32(raw);
                        else if (orderedNames[i] == QLatin1String(".faceCounts")) bestCounts = decodeInt32(raw);
                    }
                }
            }

            auto collectPosFramesFromChild = [&](quint64 child) -> QVector<QVector<QVector3D>> {
                QVector<QVector<QVector3D>> frames;
                const auto allP = allSampleBytes(child);
                int expectedCount = 0;
                for (const QByteArray& rawP : allP) {
                    // Ogawa array properties store (data, dimensions) pairs; dimensions are 8 bytes
                    // (or 24 bytes with 16-byte key), whereas vertex arrays have >= 3 vertices (>= 36 bytes).
                    if (rawP.size() < 36) continue;
                    auto pts = decodeFloat3(rawP);
                    if (pts.size() < 3) continue;
                    if (expectedCount == 0) expectedCount = int(pts.size());
                    if (pts.size() == expectedCount)
                        frames.append(std::move(pts));
                }
                return frames;
            };

            if (pChildIdx >= 0) {
                posFrames = collectPosFramesFromChild(children[pChildIdx]);
                if (!posFrames.isEmpty()) bestPos = posFrames.first();
            }

            if (bestPos.isEmpty() || bestIndices.isEmpty() || bestCounts.isEmpty()) {
                QVector<QByteArray> samples;
                for (qsizetype i = 0; i < numPropChildren; ++i) {
                    QByteArray raw = firstSampleBytes(children[i]);
                    if (!raw.isEmpty()) samples.append(raw);
                }
                auto tryNoHashInt32 = [](const QByteArray& raw) -> QVector<qint32> {
                    if (raw.size() < 4 || raw.size() % 4 != 0) return {};
                    const int count = raw.size() / 4;
                    QVector<qint32> vals;
                    vals.reserve(count);
                    const uchar* ptr = reinterpret_cast<const uchar*>(raw.constData());
                    for (int i = 0; i < count; ++i)
                        vals.append(qFromLittleEndian<qint32>(ptr + i * 4));
                    return vals;
                };
                if (bestPos.isEmpty()) {
                    // Find the child group with float3 vertex arrays (prefer the one with multiple samples / largest vertex count).
                    for (qsizetype i = 0; i < numPropChildren; ++i) {
                        auto candFrames = collectPosFramesFromChild(children[i]);
                        if (candFrames.isEmpty()) continue;
                        if (posFrames.isEmpty() ||
                            candFrames.size() > posFrames.size() ||
                            (candFrames.size() == posFrames.size() && candFrames.first().size() > bestPos.size())) {
                            bestPos = candFrames.first();
                            posFrames = std::move(candFrames);
                        }
                    }
                }
                if (!bestPos.isEmpty()) {
                    const int nVerts = int(bestPos.size());
                    for (const QByteArray& raw : samples) {
                        for (int mode = 0; mode < 2; ++mode) {
                            QVector<qint32> ints = (mode == 0) ? decodeInt32(raw) : tryNoHashInt32(raw);
                            if (ints.isEmpty()) continue;
                            bool allValidCounts = true;
                            qint64 sumCounts = 0;
                            bool allValidIdx = true;
                            for (qint32 v : ints) {
                                if (v < 3 || v > 64) allValidCounts = false;
                                else sumCounts += v;
                                if (v < 0 || v >= nVerts) allValidIdx = false;
                            }
                            if (allValidCounts && bestCounts.isEmpty() && sumCounts >= 3) bestCounts = ints;
                            else if (allValidIdx && bestIndices.isEmpty() && ints.size() >= 3) bestIndices = ints;
                        }
                    }
                }
            }

            if (!bestPos.isEmpty() && !bestIndices.isEmpty() && !bestCounts.isEmpty()) {
                QVector<uint32_t> tris;
                QVector<uint32_t> poly;
                qsizetype cursor = 0;
                for (qint32 cnt : bestCounts) {
                    if (cnt < 3 || cursor + cnt > bestIndices.size()) {
                        cursor += std::max(0, cnt);
                        continue;
                    }
                    poly.clear();
                    for (int k = 0; k < cnt; ++k) {
                        const qint32 idx = bestIndices[cursor + k];
                        if (idx >= 0 && idx < bestPos.size()) poly.append(uint32_t(idx));
                    }
                    cursor += cnt;
                    appendFanTriangles(poly, tris, uint32_t(bestPos.size()));
                }
                const qsizetype prevVertCount = out.vertices.size();
                mergeMesh(out, bestPos, tris);
                if (out.vertices.size() > prevVertCount)
                    mergeAnimatedFrames(out, prevVertCount, bestPos, posFrames);
                return;
            }
        }

        for (quint64 ch : children) {
            if (!(ch & kDataFlag) && ch != 0)
                extractFromGeomGroup(ch, out, depth + 1);
        }
    }
};


// ---------------------------------------------------------------------------- Alembic (AbcCoreOgawa schema)
// Structured reader for real Alembic archives (Maya AbcExport, Houdini, Blender, ...):
// archive -> object hierarchy (object headers) -> compound properties (property headers)
// -> AbcGeom_Xform (.ops/.vals/.inherits) and AbcGeom_PolyMesh/SubD (P/.faceIndices/.faceCounts),
// with time samplings and first/last-changed sample indexing. Meshes are baked to world space
// per frame so transform and deformation animation both play back.
namespace abcs {

struct Mat4d {
    double m[4][4];  // row-major storage, column-vector convention (p' = M * p)
    static Mat4d identity()
    {
        Mat4d r{};
        for (int i = 0; i < 4; ++i) r.m[i][i] = 1.0;
        return r;
    }
    Mat4d operator*(const Mat4d& b) const
    {
        Mat4d r{};
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) {
                double s = 0.0;
                for (int k = 0; k < 4; ++k) s += m[i][k] * b.m[k][j];
                r.m[i][j] = s;
            }
        return r;
    }
    QVector3D apply(double x, double y, double z) const
    {
        return QVector3D(float(m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3]),
                         float(m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3]),
                         float(m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3]));
    }
};

Mat4d axisRotation(double ax, double ay, double az, double degrees)
{
    const double n = std::sqrt(ax * ax + ay * ay + az * az);
    Mat4d r = Mat4d::identity();
    if (n < 1e-300) return r;
    const double x = ax / n, y = ay / n, z = az / n;
    const double a = degrees * 3.14159265358979323846 / 180.0;
    const double c = std::cos(a), s = std::sin(a), t = 1.0 - c;
    r.m[0][0] = c + x * x * t;     r.m[0][1] = x * y * t - z * s; r.m[0][2] = x * z * t + y * s;
    r.m[1][0] = y * x * t + z * s; r.m[1][1] = c + y * y * t;     r.m[1][2] = y * z * t - x * s;
    r.m[2][0] = z * x * t - y * s; r.m[2][1] = z * y * t + x * s; r.m[2][2] = c + z * z * t;
    return r;
}

enum Pod { kBool = 0, kU8 = 1, kI8 = 2, kU16 = 3, kI16 = 4, kU32 = 5, kI32 = 6, kU64 = 7, kI64 = 8,
           kF16 = 9, kF32 = 10, kF64 = 11, kString = 12 };

struct TimeSampling {
    double tpc = 1.0;
    QVector<double> times{ 0.0 };
    bool acyclic() const { return tpc >= std::numeric_limits<double>::max() / 64.0; }
    double timeAt(qint64 i) const
    {
        if (times.isEmpty()) return 0.0;
        if (acyclic()) return times[int(std::clamp<qint64>(i, 0, times.size() - 1))];
        const qint64 n = times.size();
        return times[int(i % n)] + double(i / n) * tpc;
    }
    // Index of the sample nearest to time t among `count` samples (sample times are monotonic).
    qint64 nearestIndex(double t, qint64 count) const
    {
        if (count <= 1) return 0;
        qint64 lo = 0, hi = count - 1;
        while (lo < hi) {
            const qint64 mid = (lo + hi) / 2;
            if (timeAt(mid) < t) lo = mid + 1;
            else hi = mid;
        }
        if (lo > 0 && std::abs(timeAt(lo - 1) - t) <= std::abs(timeAt(lo) - t)) return lo - 1;
        return lo;
    }
};

struct Prop {
    int ptype = 0;  // 0 compound, 1 scalar, 2 array
    int pod = 0;
    int extent = 1;
    quint32 numSamples = 1;
    quint32 first = 0;
    quint32 last = 0;
    quint32 tsIndex = 0;
    QString name;
    QByteArray metaData;
    quint64 node = 0;  // compound group or sample group
    bool varies() const { return numSamples > 1 && !(first == 0 && last == 0); }
};

class Archive {
public:
    OgawaReader og;
    QVector<QByteArray> indexedMeta;
    QVector<TimeSampling> samplings;
    int budget = 200000;  // cap on visited nodes (defends against hostile offsets)

    bool open()
    {
        quint64 rootOff = 0;
        if (!og.readU64(8, rootOff)) return false;
        root = og.groupChildren(rootOff);
        // [0] library version, [1] file version, [2] top object, [3] archive metadata,
        // [4] time samplings, [5] indexed metadata.
        if (root.size() < 6 || (root[2] & OgawaReader::kDataFlag)) return false;
        parseIndexedMeta(og.readData(root[5]));
        parseTimeSamplings(og.readData(root[4]));
        return true;
    }
    quint64 topObject() const { return root.value(2); }

    QVector<Prop> props(quint64 compound)
    {
        QVector<Prop> out;
        if (--budget < 0) return out;
        const auto ch = og.groupChildren(compound);
        if (ch.isEmpty()) return out;
        const QByteArray b = og.readData(ch.last());
        const uchar* p = reinterpret_cast<const uchar*>(b.constData());
        const qint64 n = b.size();
        qint64 pos = 0;
        auto getUint = [&](int hint, quint32& v) -> bool {
            const int sz = hint == 0 ? 1 : hint == 1 ? 2 : 4;
            if (pos + sz > n) return false;
            v = hint == 0 ? quint32(p[pos])
                          : hint == 1 ? quint32(qFromLittleEndian<quint16>(p + pos)) : qFromLittleEndian<quint32>(p + pos);
            pos += sz;
            return true;
        };
        while (pos + 4 <= n && out.size() < ch.size() - 1) {
            const quint32 info = qFromLittleEndian<quint32>(p + pos);
            pos += 4;
            Prop pr;
            pr.ptype = int(info & 0x3);
            const int hint = int((info >> 2) & 0x3);
            if (pr.ptype != 0) {
                pr.pod = int((info >> 4) & 0xf);
                pr.extent = int((info >> 12) & 0xff);
                if (!getUint(hint, pr.numSamples)) return {};
                if (info & 0x200) {
                    if (!getUint(hint, pr.first) || !getUint(hint, pr.last)) return {};
                } else if (info & 0x800) {
                    pr.first = pr.last = 0;
                } else {
                    pr.first = 1;
                    pr.last = pr.numSamples > 0 ? pr.numSamples - 1 : 0;
                }
                if ((info & 0x100) && !getUint(hint, pr.tsIndex)) return {};
            }
            quint32 nameLen = 0;
            if (!getUint(hint, nameLen) || pos + qint64(nameLen) > n) return {};
            pr.name = QString::fromUtf8(b.constData() + pos, int(nameLen));
            pos += nameLen;
            const quint32 mdIndex = (info >> 20) & 0xff;
            if (mdIndex == 0xff) {
                quint32 mdLen = 0;
                if (!getUint(hint, mdLen) || pos + qint64(mdLen) > n) return {};
                pr.metaData = b.mid(int(pos), int(mdLen));
                pos += mdLen;
            } else {
                pr.metaData = indexedMeta.value(int(mdIndex));
            }
            pr.node = ch[out.size()];
            out.append(pr);
        }
        return out;
    }

    // Number of child objects described by the object's trailing header blob.
    int childCount(const QVector<quint64>& objChildren)
    {
        if (objChildren.size() < 2) return 0;
        const QByteArray b = og.readData(objChildren.last());
        const uchar* p = reinterpret_cast<const uchar*>(b.constData());
        const qint64 n = b.size() - 32;  // child headers followed by two 16-byte hashes
        qint64 pos = 0;
        int count = 0;
        while (pos + 5 <= n && count < objChildren.size() - 2) {
            const quint32 nameLen = qFromLittleEndian<quint32>(p + pos);
            pos += 4;
            if (pos + qint64(nameLen) + 1 > n) break;
            pos += nameLen;
            const quint8 mdIndex = p[pos++];
            if (mdIndex == 0xff) {
                if (pos + 4 > n) break;
                const quint32 mdLen = qFromLittleEndian<quint32>(p + pos);
                pos += 4;
                if (pos + qint64(mdLen) > n) break;
                pos += mdLen;
            }
            ++count;
        }
        return count;
    }

    // Raw POD bytes of sample `index` (the 16-byte content key is stripped).
    QByteArray sample(const Prop& pr, qint64 index)
    {
        const auto ch = og.groupChildren(pr.node);
        if (ch.isEmpty()) return {};
        qint64 k = 0;
        if (index < qint64(pr.first) || (pr.first == 0 && pr.last == 0)) k = 0;
        else if (index >= qint64(pr.last)) k = qint64(pr.last) - qint64(pr.first) + 1;
        else k = index - qint64(pr.first) + 1;
        const qint64 stride = pr.ptype == 2 ? 2 : 1;  // array samples are (data, dimensions) pairs
        const qint64 stored = ch.size() / stride;
        if (stored <= 0) return {};
        k = std::clamp<qint64>(k, 0, stored - 1);
        const QByteArray d = og.readData(ch[int(k * stride)]);
        return d.size() >= 16 ? d.mid(16) : QByteArray();
    }

    QVector<double> doubles(const Prop& pr, qint64 index)
    {
        const QByteArray b = sample(pr, index);
        QVector<double> v;
        const uchar* p = reinterpret_cast<const uchar*>(b.constData());
        if (pr.pod == kF64) {
            v.reserve(int(b.size() / 8));
            for (qsizetype i = 0; i + 8 <= b.size(); i += 8) {
                const quint64 bits = qFromLittleEndian<quint64>(p + i);
                double d;
                std::memcpy(&d, &bits, 8);
                v.append(d);
            }
        } else if (pr.pod == kF32) {
            v.reserve(int(b.size() / 4));
            for (qsizetype i = 0; i + 4 <= b.size(); i += 4) {
                const quint32 bits = qFromLittleEndian<quint32>(p + i);
                float f;
                std::memcpy(&f, &bits, 4);
                v.append(double(f));
            }
        }
        return v;
    }

    QVector<qint32> ints(const Prop& pr, qint64 index)
    {
        QVector<qint32> v;
        if (pr.pod != kI32 && pr.pod != kU32) return v;
        const QByteArray b = sample(pr, index);
        const uchar* p = reinterpret_cast<const uchar*>(b.constData());
        v.reserve(int(b.size() / 4));
        for (qsizetype i = 0; i + 4 <= b.size(); i += 4) v.append(qFromLittleEndian<qint32>(p + i));
        return v;
    }

private:
    QVector<quint64> root;

    void parseIndexedMeta(const QByteArray& b)
    {
        indexedMeta = { QByteArray() };  // index 0 is the empty metadata
        qsizetype pos = 0;
        while (pos < b.size()) {
            const int len = uchar(b[pos++]);
            if (pos + len > b.size()) break;
            indexedMeta.append(b.mid(pos, len));
            pos += len;
        }
    }

    void parseTimeSamplings(const QByteArray& b)
    {
        samplings.clear();
        const uchar* p = reinterpret_cast<const uchar*>(b.constData());
        qsizetype pos = 0;
        auto f64 = [&](qsizetype at) {
            const quint64 bits = qFromLittleEndian<quint64>(p + at);
            double d;
            std::memcpy(&d, &bits, 8);
            return d;
        };
        while (pos + 16 <= b.size()) {
            TimeSampling ts;
            pos += 4;  // max sample index
            ts.tpc = f64(pos);
            pos += 8;
            const quint32 count = qFromLittleEndian<quint32>(p + pos);
            pos += 4;
            if (count == 0 || count > 1'000'000 || pos + qsizetype(count) * 8 > b.size()) break;
            ts.times.clear();
            for (quint32 i = 0; i < count; ++i) ts.times.append(f64(pos + qsizetype(i) * 8));
            pos += qsizetype(count) * 8;
            samplings.append(ts);
        }
        if (samplings.isEmpty()) samplings.append(TimeSampling{});
    }
};

const Prop* findProp(const QVector<Prop>& ps, const char* name)
{
    for (const Prop& p : ps)
        if (p.name == QLatin1String(name)) return &p;
    return nullptr;
}

struct XformNode {
    Prop ops, vals, inherits;
    bool hasOps = false, hasVals = false, hasInherits = false;
};

struct MeshNode {
    QVector<int> xformChain;  // indices into xforms, root first
    Prop P;
    QVector<uint32_t> tris;          // over render vertices
    QVector<uint32_t> cornerPoint;   // render vertex -> P index
    QVector<uint32_t> smoothGroup;   // render vertex -> local normal-sharing group
    QVector<QVector2D> uvs;          // per render vertex (empty when the mesh has no uv)
    int vertexCount = 0;             // P count
};

// A geometry parameter (uv, N): plain array or indexed compound (.vals + .indices).
struct GeomParam {
    Prop vals;
    QVector<qint32> indices;
    bool valid = false;
    bool faceVarying = false;  // geoScope=fvr; otherwise per point (vtx/var)
    QVector<double> data;
    int extent = 0;
    // Value index for face-corner c (file order) whose point is p; -1 when out of range.
    qint64 valueIndex(qsizetype c, qint32 p) const
    {
        qint64 i = faceVarying ? qint64(c) : qint64(p);
        if (!indices.isEmpty()) i = (i >= 0 && i < indices.size()) ? indices[int(i)] : -1;
        return (i >= 0 && (i + 1) * extent <= data.size()) ? i : -1;
    }
};

struct CornerKey {
    quint32 point;
    quint64 uv;
    quint64 normal;
    bool operator==(const CornerKey& o) const { return point == o.point && uv == o.uv && normal == o.normal; }
};
size_t qHash(const CornerKey& k, size_t seed = 0) { return qHashMulti(seed, k.point, k.uv, k.normal); }

class Loader {
public:
    explicit Loader(Archive& a) : ar(a) {}

    bool load(Mesh3D& out, QString* warning)
    {
        walk(ar.topObject(), {}, 0);
        if (meshes.isEmpty()) return false;

        // Global frame clock: the time sampling with the most samples among animated properties.
        qint64 frames = 1;
        int tsGlobal = 0;
        auto consider = [&](const Prop& p) {
            if (p.varies() && qint64(p.numSamples) > frames) {
                frames = p.numSamples;
                tsGlobal = int(p.tsIndex);
            }
        };
        for (const XformNode& x : xforms) {
            if (x.hasVals) consider(x.vals);
            if (x.hasInherits) consider(x.inherits);
            if (x.hasOps) consider(x.ops);
        }
        for (const MeshNode& m : meshes) consider(m.P);
        const TimeSampling gts = ar.samplings.value(tsGlobal);
        if (!gts.acyclic() && gts.tpc > 0.0 && gts.tpc < 10.0 && gts.times.size() == 1) out.animationFps = 1.0 / gts.tpc;

        qint64 totalVerts = 0;
        for (const MeshNode& m : meshes) totalVerts += m.cornerPoint.size();
        const qint64 kSampleBudget = 40'000'000;  // animated vertex positions kept in memory (~480 MB)
        if (frames > 1 && frames * totalVerts > kSampleBudget) {
            frames = std::max<qint64>(1, kSampleBudget / std::max<qint64>(1, totalVerts));
            if (warning) *warning = QStringLiteral("Alembic animation truncated to %1 frames (memory budget).").arg(frames);
        }

        for (const MeshNode& m : meshes) {
            QVector<QVector3D> first;
            if (!evalMesh(m, gts.timeAt(0), first)) continue;
            QVector<QVector<QVector3D>> meshFrames;
            if (frames > 1 && (m.P.varies() || chainAnimated(m))) {
                meshFrames.reserve(int(frames));
                meshFrames.append(first);
                for (qint64 f = 1; f < frames; ++f) {
                    QVector<QVector3D> pts;
                    if (!evalMesh(m, gts.timeAt(f), pts)) pts = meshFrames.last();  // topology change: hold
                    meshFrames.append(std::move(pts));
                }
            }
            const qsizetype prev = out.vertices.size();
            mergeMesh(out, first, m.tris, m.uvs);
            if (out.vertices.size() > prev) {
                mergeAnimatedFrames(out, prev, first, meshFrames);
                uint32_t groups = 0;
                for (uint32_t g : m.smoothGroup) {
                    out.smoothGroups.append(groupBase + g);
                    groups = std::max(groups, g + 1);
                }
                groupBase += groups;
            }
        }
        return !out.isEmpty();
    }

private:
    Archive& ar;
    QVector<XformNode> xforms;
    QVector<MeshNode> meshes;
    uint32_t groupBase = 0;

    GeomParam geomParam(const QVector<Prop>& gps, const char* name, int extent)
    {
        GeomParam g;
        const Prop* p = findProp(gps, name);
        if (!p) return g;
        const QByteArray& md = p->metaData;
        if (md.contains("geoScope=fvr")) g.faceVarying = true;
        else if (!md.contains("geoScope=vtx") && !md.contains("geoScope=var")) return g;  // uniform/constant: ignore
        if (p->ptype == 2) {
            g.vals = *p;
        } else if (p->ptype == 0) {
            const QVector<Prop> sub = ar.props(p->node);
            const Prop* v = findProp(sub, ".vals");
            if (!v || v->ptype != 2) return g;
            g.vals = *v;
            if (const Prop* ix = findProp(sub, ".indices")) g.indices = ar.ints(*ix, 0);
        } else {
            return g;
        }
        if (g.vals.extent != extent || (g.vals.pod != kF32 && g.vals.pod != kF64)) return g;
        g.extent = extent;
        g.data = ar.doubles(g.vals, 0);
        g.valid = !g.data.isEmpty();
        return g;
    }

    qint64 sampleIndex(const Prop& p, double t) const
    {
        if (p.numSamples <= 1) return 0;
        return ar.samplings.value(int(p.tsIndex)).nearestIndex(t, p.numSamples);
    }

    bool chainAnimated(const MeshNode& m) const
    {
        for (int xi : m.xformChain) {
            const XformNode& x = xforms[xi];
            if ((x.hasVals && x.vals.varies()) || (x.hasInherits && x.inherits.varies()) || (x.hasOps && x.ops.varies()))
                return true;
        }
        return false;
    }

    bool evalMesh(const MeshNode& m, double t, QVector<QVector3D>& pts)
    {
        Mat4d world = Mat4d::identity();
        for (int xi : m.xformChain) {
            const XformNode& x = xforms[xi];
            bool inherits = true;
            if (x.hasInherits) {
                const QByteArray b = ar.sample(x.inherits, sampleIndex(x.inherits, t));
                inherits = b.isEmpty() || b[0] != 0;
            }
            const Mat4d local = xformMatrix(x, t);
            world = inherits ? world * local : local;
        }
        const QVector<double> P = ar.doubles(m.P, sampleIndex(m.P, t));
        if (P.size() != qsizetype(m.vertexCount) * 3) return false;
        pts.resize(m.cornerPoint.size());
        for (qsizetype i = 0; i < m.cornerPoint.size(); ++i) {
            const qsizetype p = qsizetype(m.cornerPoint[i]) * 3;
            pts[i] = world.apply(P[p], P[p + 1], P[p + 2]);
        }
        return true;
    }

    // Alembic XformSample::getMatrix: ops compose in order (first op outermost).
    Mat4d xformMatrix(const XformNode& x, double t)
    {
        Mat4d m = Mat4d::identity();
        if (!x.hasOps) return m;
        const QByteArray ops = ar.sample(x.ops, sampleIndex(x.ops, t));
        const QVector<double> v = x.hasVals ? ar.doubles(x.vals, sampleIndex(x.vals, t)) : QVector<double>{};
        qsizetype k = 0;
        auto val = [&](qsizetype i) { return i < v.size() ? v[i] : 0.0; };
        for (char c : ops) {
            const int type = (uchar(c) >> 4) & 0xf;
            Mat4d op = Mat4d::identity();
            switch (type) {
            case 0:  // scale
                op.m[0][0] = val(k); op.m[1][1] = val(k + 1); op.m[2][2] = val(k + 2);
                k += 3;
                break;
            case 1:  // translate
                op.m[0][3] = val(k); op.m[1][3] = val(k + 1); op.m[2][3] = val(k + 2);
                k += 3;
                break;
            case 2:  // rotate about axis (x, y, z, degrees)
                op = axisRotation(val(k), val(k + 1), val(k + 2), val(k + 3));
                k += 4;
                break;
            case 3:  // matrix: Imath row-vector M44d stored row by row -> transpose
                for (int r = 0; r < 4; ++r)
                    for (int cc = 0; cc < 4; ++cc) op.m[r][cc] = val(k + cc * 4 + r);
                k += 16;
                break;
            case 4: op = axisRotation(1, 0, 0, val(k)); k += 1; break;
            case 5: op = axisRotation(0, 1, 0, val(k)); k += 1; break;
            case 6: op = axisRotation(0, 0, 1, val(k)); k += 1; break;
            default: return m;  // unknown op type: stop composing
            }
            m = m * op;
        }
        return m;
    }

    void walk(quint64 objGroup, QVector<int> chain, int depth)
    {
        if (depth > 128 || --ar.budget < 0) return;
        const auto ch = ar.og.groupChildren(objGroup);
        if (ch.isEmpty() || (ch[0] & OgawaReader::kDataFlag)) return;
        const QVector<Prop> top = ar.props(ch[0]);
        if (const Prop* xp = findProp(top, ".xform"); xp && xp->ptype == 0) {
            XformNode x;
            const QVector<Prop> xps = ar.props(xp->node);
            if (const Prop* p = findProp(xps, ".ops")) { x.ops = *p; x.hasOps = true; }
            if (const Prop* p = findProp(xps, ".vals")) { x.vals = *p; x.hasVals = true; }
            if (const Prop* p = findProp(xps, ".inherits")) { x.inherits = *p; x.hasInherits = true; }
            xforms.append(x);
            chain.append(int(xforms.size() - 1));
        }
        if (const Prop* gp = findProp(top, ".geom"); gp && gp->ptype == 0 &&
            (gp->metaData.contains("AbcGeom_PolyMesh") || gp->metaData.contains("AbcGeom_SubD"))) {
            const QVector<Prop> gps = ar.props(gp->node);
            const Prop* P = findProp(gps, "P");
            const Prop* fi = findProp(gps, ".faceIndices");
            const Prop* fc = findProp(gps, ".faceCounts");
            if (P && fi && fc && P->ptype == 2 && (P->pod == kF32 || P->pod == kF64) && P->extent == 3) {
                const QVector<double> p0 = ar.doubles(*P, 0);
                const QVector<qint32> idx = ar.ints(*fi, 0);
                const QVector<qint32> cnt = ar.ints(*fc, 0);
                MeshNode m;
                m.xformChain = chain;
                m.P = *P;
                m.vertexCount = int(p0.size() / 3);
                if (m.vertexCount > 0 && m.vertexCount <= kMaxVertices) {
                    // Render vertices are unique (point, uv, normal) corners: UV seams and hard edges
                    // (Maya writes N only for meshes with hard edges) split; normals are shared per
                    // (point, normal) group so smooth surfaces stay smooth across UV seams.
                    const GeomParam uv = geomParam(gps, "uv", 2);
                    const GeomParam nrm = geomParam(gps, "N", 3);
                    auto uvKey = [&](qsizetype c, qint32 p) -> quint64 {
                        const qint64 i = uv.valid ? uv.valueIndex(c, p) : -1;
                        if (i < 0) return 0;
                        const float u = float(uv.data[i * 2]), v = float(uv.data[i * 2 + 1]);
                        quint32 bu, bv;
                        std::memcpy(&bu, &u, 4);
                        std::memcpy(&bv, &v, 4);
                        return (quint64(bu) << 32 | bv) ^ 0x8000000000000000ull;  // never 0 for a real uv
                    };
                    auto normalKey = [&](qsizetype c, qint32 p) -> quint64 {
                        const qint64 i = nrm.valid ? nrm.valueIndex(c, p) : -1;
                        if (i < 0) return 0;
                        QVector3D n(float(nrm.data[i * 3]), float(nrm.data[i * 3 + 1]), float(nrm.data[i * 3 + 2]));
                        if (n.lengthSquared() < 1e-12f) return 0;
                        n.normalize();
                        auto q = [](float x) { return quint64(std::lround(std::clamp(x, -1.f, 1.f) * 1000.f) + 1024); };
                        return 1 + (q(n.x()) << 22 | q(n.y()) << 11 | q(n.z()));
                    };
                    QHash<CornerKey, uint32_t> corners;
                    QHash<QPair<quint32, quint64>, uint32_t> groups;
                    // Alembic stores polygons clockwise; reverse to counter-clockwise (as Maya's
                    // AbcImport does) so computed normals face outward.
                    QVector<uint32_t> poly;
                    qsizetype cursor = 0;
                    for (qint32 n : cnt) {
                        if (n < 0 || cursor + n > idx.size()) break;
                        poly.clear();
                        for (qint32 k = n - 1; k >= 0; --k) {
                            const qsizetype c = cursor + k;
                            const qint32 vi = idx[c];
                            if (vi < 0 || vi >= m.vertexCount) continue;
                            const CornerKey key{ quint32(vi), uvKey(c, vi), normalKey(c, vi) };
                            auto it = corners.constFind(key);
                            if (it == corners.constEnd()) {
                                if (m.cornerPoint.size() >= kMaxVertices) break;
                                it = corners.insert(key, uint32_t(m.cornerPoint.size()));
                                m.cornerPoint.append(quint32(vi));
                                const QPair<quint32, quint64> gk(quint32(vi), key.normal);
                                auto g = groups.constFind(gk);
                                if (g == groups.constEnd()) g = groups.insert(gk, uint32_t(groups.size()));
                                m.smoothGroup.append(g.value());
                                if (uv.valid) {
                                    const qint64 ui = uv.valueIndex(c, vi);
                                    m.uvs.append(ui < 0 ? QVector2D(0.f, 0.f)
                                                        : QVector2D(float(uv.data[ui * 2]), float(uv.data[ui * 2 + 1])));
                                }
                            }
                            poly.append(it.value());
                        }
                        cursor += n;
                        if (poly.size() >= 3) appendFanTriangles(poly, m.tris, uint32_t(m.cornerPoint.size()));
                    }
                    if (!m.tris.isEmpty()) meshes.append(m);
                }
            }
        }
        const int kids = ar.childCount(ch);
        for (int i = 0; i < kids && i + 1 < ch.size() - 1; ++i) walk(ch[i + 1], chain, depth + 1);
    }
};

}  // namespace abcs

bool loadAbcBytes(const QByteArray& data, Mesh3D& out, QString* error)
{
    out.clear();
    if (data.size() < 16) {
        if (error) *error = QStringLiteral("Invalid or truncated Alembic (.abc) file.");
        return false;
    }
    if (data.startsWith("\x89HDF")) {
        if (error) {
            *error = QStringLiteral(
                "Legacy HDF5 Alembic (.abc) format detected. Please re-export as Ogawa Alembic (.abc), .fbx, .obj, or .usda.");
        }
        return false;
    }
    if (!data.startsWith("Ogawa")) {
        if (error) *error = QStringLiteral("Unrecognized Alembic (.abc) header (expected Ogawa backend).");
        return false;
    }

    OgawaReader reader;
    reader.base = reinterpret_cast<const uchar*>(data.constData());
    reader.size = data.size();

    // 1) Structured AbcCoreOgawa reading (object/property headers, Xform hierarchy, time samplings).
    {
        abcs::Archive archive;
        archive.og = reader;
        if (archive.open()) {
            QString warning;
            abcs::Loader loader(archive);
            if (loader.load(out, &warning) && !out.isEmpty()) {
                out.format = QStringLiteral("Alembic (Ogawa)");
                out.warning = warning;
                out.computeNormals(true);
                out.computeBounds();
                out.ensureUvs();
                out.ensureDefaultSubMesh();
                return true;
            }
        }
        out.clear();
    }

    // 2) Legacy heuristic scan for minimal / non-standard Ogawa files.
    quint64 rootOff = 0;
    if (!reader.readU64(8, rootOff) || rootOff == 0) {
        if (error) *error = QStringLiteral("Empty Alembic Ogawa root group.");
        return false;
    }
    reader.extractFromGeomGroup(rootOff, out, 0);
    if (out.isEmpty()) {
        if (error) {
            *error = QStringLiteral(
                "Alembic (.abc) Ogawa archive loaded, but no uncompressed PolyMesh geometry was found. "
                "Try exporting triangulated meshes or .fbx / .obj / .usda.");
        }
        return false;
    }
    out.format = QStringLiteral("Alembic (Ogawa)");
    out.computeNormals(true);
    out.computeBounds();
    out.ensureUvs();
    out.ensureDefaultSubMesh();
    return true;
}

} // namespace

bool Mesh3D::isAnimated() const
{
    return animatedFrames.size() > 1 || (animator && animator->hasMotion());
}

int Mesh3D::animationFrameCount() const
{
    if (animator && animator->hasMotion()) return animator->frames;
    return std::max(1, static_cast<int>(animatedFrames.size()));
}

bool Mesh3D::hasRig() const
{
    return animator && animator->hasRig();
}

bool Mesh3D::refreshPose()
{
    if (!animator) return false;
    animator->evaluate(currentFrame, vertices);
    computeNormals(true);
    return true;
}

bool Mesh3D::setAnimationFrame(int frameIndex)
{
    if (animator) {
        if (!animator->hasMotion() && !animator->hasPose()) return false;
        currentFrame = std::clamp(frameIndex, 0, animator->frames - 1);
        return refreshPose();
    }
    if (animatedFrames.size() <= 1) return false;
    const int idx = std::clamp(frameIndex, 0, int(animatedFrames.size()) - 1);
    if (animatedFrames[idx].size() != vertices.size()) return false;
    vertices = animatedFrames[idx];
    computeNormals(true);
    return true;
}

bool Mesh3D::hasTexture() const
{
    for (const Material3D& m : materials)
        if (m.hasTexture()) return true;
    return false;
}

int Mesh3D::textureCount() const
{
    int n = 0;
    for (const Material3D& m : materials)
        if (m.hasTexture()) ++n;
    return n;
}

float Mesh3D::boundingRadius() const
{
    const QVector3D ext = (boundsMax - boundsMin) * 0.5f;
    return std::max(0.1f, ext.length());
}

void Mesh3D::clear()
{
    vertices.clear();
    normals.clear();
    uvs.clear();
    indices.clear();
    materials.clear();
    subMeshes.clear();
    animatedFrames.clear();
    smoothGroups.clear();
    animator.reset();
    currentFrame = 0;
    animationFps = 24.0;
    boundsMin = QVector3D(-1.f, -1.f, -1.f);
    boundsMax = QVector3D(1.f, 1.f, 1.f);
    name.clear();
    format.clear();
    sourcePath.clear();
    warning.clear();
}

void Mesh3D::computeBounds()
{
    if (vertices.isEmpty()) {
        boundsMin = QVector3D(-1.f, -1.f, -1.f);
        boundsMax = QVector3D(1.f, 1.f, 1.f);
        return;
    }
    QVector3D mn(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    QVector3D mx(-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max());
    for (const QVector3D& v : vertices) {
        mn.setX(std::min(mn.x(), v.x()));
        mn.setY(std::min(mn.y(), v.y()));
        mn.setZ(std::min(mn.z(), v.z()));
        mx.setX(std::max(mx.x(), v.x()));
        mx.setY(std::max(mx.y(), v.y()));
        mx.setZ(std::max(mx.z(), v.z()));
    }
    boundsMin = mn;
    boundsMax = mx;
}

void Mesh3D::computeNormals(bool force)
{
    if (!force && normals.size() == vertices.size() && !normals.isEmpty()) return;
    normals.fill(QVector3D(0.f, 0.f, 0.f), vertices.size());
    if (smoothGroups.size() == vertices.size() && !vertices.isEmpty()) {
        // Vertices split only for UVs share one normal per smoothing group.
        uint32_t groupCount = 0;
        for (uint32_t g : smoothGroups) groupCount = std::max(groupCount, g + 1);
        QVector<QVector3D> acc(qsizetype(groupCount), QVector3D(0.f, 0.f, 0.f));
        const uint32_t n = static_cast<uint32_t>(vertices.size());
        for (qsizetype i = 0; i + 2 < indices.size(); i += 3) {
            const uint32_t i0 = indices[i], i1 = indices[i + 1], i2 = indices[i + 2];
            if (i0 >= n || i1 >= n || i2 >= n) continue;
            const QVector3D fn = QVector3D::crossProduct(vertices[i1] - vertices[i0], vertices[i2] - vertices[i0]);
            acc[smoothGroups[i0]] += fn;
            acc[smoothGroups[i1]] += fn;
            acc[smoothGroups[i2]] += fn;
        }
        for (QVector3D& g : acc) {
            if (g.lengthSquared() > 1e-10f) g.normalize();
            else g = QVector3D(0.f, 1.f, 0.f);
        }
        for (qsizetype i = 0; i < vertices.size(); ++i) normals[i] = acc[smoothGroups[i]];
        return;
    }
    for (qsizetype i = 0; i + 2 < indices.size(); i += 3) {
        const uint32_t i0 = indices[i], i1 = indices[i + 1], i2 = indices[i + 2];
        if (i0 >= static_cast<uint32_t>(vertices.size()) ||
            i1 >= static_cast<uint32_t>(vertices.size()) ||
            i2 >= static_cast<uint32_t>(vertices.size())) continue;
        const QVector3D n = QVector3D::crossProduct(vertices[i1] - vertices[i0], vertices[i2] - vertices[i0]);
        normals[i0] += n;
        normals[i1] += n;
        normals[i2] += n;
    }
    for (QVector3D& n : normals) {
        if (n.lengthSquared() > 1e-10f) n.normalize();
        else n = QVector3D(0.f, 1.f, 0.f);
    }
}

void Mesh3D::ensureUvs()
{
    if (uvs.size() == vertices.size() && !uvs.isEmpty()) return;
    uvs.resize(vertices.size());
    const QVector3D span = boundsMax - boundsMin;
    const float sx = std::max(1e-4f, span.x());
    const float sy = std::max(1e-4f, span.y());
    for (qsizetype i = 0; i < vertices.size(); ++i) {
        const QVector3D& v = vertices[i];
        uvs[i] = QVector2D((v.x() - boundsMin.x()) / sx, (v.y() - boundsMin.y()) / sy);
    }
}

void Mesh3D::ensureDefaultSubMesh()
{
    if (materials.isEmpty()) {
        Material3D m;
        m.name = QStringLiteral("Default");
        materials.append(std::move(m));
    }
    if (subMeshes.isEmpty() && !indices.isEmpty()) {
        subMeshes.append({ 0u, static_cast<uint32_t>(indices.size()), 0 });
    }
}

bool Mesh3D::setOverrideTexture(const QString& imagePath, QString* error)
{
    QImage img(imagePath);
    if (img.isNull()) {
        if (error) *error = QStringLiteral("Could not load texture image: %1").arg(imagePath);
        return false;
    }
    const QImage rgba = prepareTextureImage(std::move(img));
    ensureUvs();
    ensureDefaultSubMesh();
    for (Material3D& m : materials) {
        m.diffuseImage = rgba;
        m.diffuseTexturePath = QFileInfo(imagePath).absoluteFilePath();
        m.diffuseColor = QVector3D(1.f, 1.f, 1.f);
    }
    return true;
}

Mesh3D Mesh3D::makeSampleCube(float size)
{
    Mesh3D m;
    m.name = QStringLiteral("Studio Cube");
    m.format = QStringLiteral("Primitive");
    const float h = size * 0.5f;
    struct Face { QVector3D n; QVector3D p[4]; };
    const Face faces[6] = {
        { { 0, 0, 1 },  { {-h,-h, h}, { h,-h, h}, { h, h, h}, {-h, h, h} } },
        { { 0, 0,-1 },  { { h,-h,-h}, {-h,-h,-h}, {-h, h,-h}, { h, h,-h} } },
        { { 1, 0, 0 },  { { h,-h, h}, { h,-h,-h}, { h, h,-h}, { h, h, h} } },
        { {-1, 0, 0 },  { {-h,-h,-h}, {-h,-h, h}, {-h, h, h}, {-h, h,-h} } },
        { { 0, 1, 0 },  { {-h, h, h}, { h, h, h}, { h, h,-h}, {-h, h,-h} } },
        { { 0,-1, 0 },  { {-h,-h,-h}, { h,-h,-h}, { h,-h, h}, {-h,-h, h} } },
    };
    const QVector2D faceUv[4] = { {0, 0}, {1, 0}, {1, 1}, {0, 1} };
    for (const Face& f : faces) {
        const uint32_t base = static_cast<uint32_t>(m.vertices.size());
        for (int k = 0; k < 4; ++k) {
            m.vertices.append(f.p[k] + QVector3D(0.f, h, 0.f));
            m.normals.append(f.n);
            m.uvs.append(faceUv[k]);
        }
        m.indices << base << base + 1 << base + 2 << base << base + 2 << base + 3;
    }
    m.computeBounds();
    m.ensureDefaultSubMesh();
    return m;
}

Mesh3D Mesh3D::makeSampleSphere(float radius, int stacks, int slices)
{
    Mesh3D m;
    m.name = QStringLiteral("Studio Sphere");
    m.format = QStringLiteral("Primitive");
    for (int i = 0; i <= stacks; ++i) {
        const float v = float(i) / float(stacks);
        const float phi = kPi * v;
        const float y = std::cos(phi);
        const float r = std::sin(phi);
        for (int j = 0; j <= slices; ++j) {
            const float u = float(j) / float(slices);
            const float theta = 2.f * kPi * u;
            const QVector3D n(r * std::cos(theta), y, r * std::sin(theta));
            m.vertices.append(n * radius + QVector3D(0.f, radius, 0.f));
            m.normals.append(n);
            m.uvs.append(QVector2D(u, 1.f - v));
        }
    }
    const int ring = slices + 1;
    for (int i = 0; i < stacks; ++i) {
        for (int j = 0; j < slices; ++j) {
            const uint32_t a = uint32_t(i * ring + j);
            const uint32_t b = uint32_t((i + 1) * ring + j);
            m.indices << a << b << a + 1 << a + 1 << b << b + 1;
        }
    }
    m.computeBounds();
    m.ensureDefaultSubMesh();
    return m;
}

Mesh3D Mesh3D::makeSampleTorus(float majorR, float minorR, int segU, int segV)
{
    Mesh3D m;
    m.name = QStringLiteral("Studio Torus");
    m.format = QStringLiteral("Primitive");
    for (int i = 0; i <= segU; ++i) {
        const float uf = float(i) / float(segU);
        const float u = 2.f * kPi * uf;
        const float cu = std::cos(u), su = std::sin(u);
        for (int j = 0; j <= segV; ++j) {
            const float vf = float(j) / float(segV);
            const float v = 2.f * kPi * vf;
            const float cv = std::cos(v), sv = std::sin(v);
            const float rr = majorR + minorR * cv;
            const QVector3D pos(rr * cu, minorR * sv + minorR + 0.4f, rr * su);
            const QVector3D n(cv * cu, sv, cv * su);
            m.vertices.append(pos);
            m.normals.append(n.normalized());
            m.uvs.append(QVector2D(uf * 2.f, vf));
        }
    }
    const int ring = segV + 1;
    for (int i = 0; i < segU; ++i) {
        for (int j = 0; j < segV; ++j) {
            const uint32_t a = uint32_t(i * ring + j);
            const uint32_t b = uint32_t((i + 1) * ring + j);
            m.indices << a << b << a + 1 << a + 1 << b << b + 1;
        }
    }
    m.computeBounds();
    m.ensureDefaultSubMesh();
    return m;
}

bool Mesh3D::isSupportedExtension(const QString& path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    return ext == QLatin1String("obj") || ext == QLatin1String("fbx") ||
           ext == QLatin1String("usd") || ext == QLatin1String("usda") ||
           ext == QLatin1String("usdc") || ext == QLatin1String("usdz") ||
           ext == QLatin1String("abc") || ext == QLatin1String("stl");
}

bool Mesh3D::isSupportedTextureExtension(const QString& path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    return ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
           ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
           ext == QLatin1String("webp") || ext == QLatin1String("tga") ||
           ext == QLatin1String("tif") || ext == QLatin1String("tiff");
}

QString Mesh3D::fileDialogFilter()
{
    return QStringLiteral(
        "3D Models (*.fbx *.obj *.usd *.usda *.usdc *.usdz *.abc *.stl);;"
        "Autodesk FBX (*.fbx);;"
        "Wavefront OBJ (*.obj);;"
        "Universal Scene Description (*.usd *.usda *.usdc *.usdz);;"
        "Alembic (*.abc);;"
        "STL (*.stl);;"
        "All Files (*.*)");
}

QString Mesh3D::textureDialogFilter()
{
    return QStringLiteral(
        "Textures (*.png *.jpg *.jpeg *.bmp *.webp *.tga *.tif *.tiff);;"
        "All Files (*.*)");
}

bool Mesh3D::loadFromFile(const QString& path, Mesh3D& out, QString* error)
{
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) {
        if (error) *error = QStringLiteral("3D file not found: %1").arg(path);
        return false;
    }
    const QString baseDir = fi.absolutePath();
    const QString ext = fi.suffix().toLower();
    bool ok = false;
    if (ext == QLatin1String("usdz")) {
        ok = loadUsdzFile(path, out, error);
    } else {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            if (error) *error = QStringLiteral("Could not open 3D file: %1").arg(file.errorString());
            return false;
        }
        const QByteArray bytes = file.readAll();
        if (ext == QLatin1String("obj")) ok = loadObjBytes(bytes, baseDir, out, error);
        else if (ext == QLatin1String("fbx")) ok = loadFbxBytes(bytes, baseDir, out, error);
        else if (ext == QLatin1String("usd") || ext == QLatin1String("usda") || ext == QLatin1String("usdc"))
            ok = loadUsdaBytes(bytes, baseDir, nullptr, out, error);
        else if (ext == QLatin1String("abc")) ok = loadAbcBytes(bytes, out, error);
        else if (ext == QLatin1String("stl")) ok = loadStlBytes(bytes, out, error);
        else {
            if (error) *error = QStringLiteral("Unsupported 3D format: .%1").arg(ext);
            return false;
        }
    }
    if (ok) {
        out.name = fi.fileName();
        out.sourcePath = fi.absoluteFilePath();
        tryAttachSiblingTexture(out, out.sourcePath);
        // Controllers exported next to the USD by the Maya plug-in.
        const QString rig = fi.absoluteDir().filePath(fi.completeBaseName() + QStringLiteral(".charonos_rig.json"));
        if (out.hasRig() && QFileInfo::exists(rig)) loadCharonosRig(rig, out);
    }
    return ok;
}
