#pragma once

#include <QImage>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVector2D>
#include <QVector3D>

#include <cstdint>
#include <memory>

class SceneAnimator3D;

struct Material3D {
    QString name;
    QVector3D diffuseColor{ 0.76f, 0.75f, 0.73f };
    QString diffuseTexturePath;
    QImage diffuseImage;

    bool hasTexture() const { return !diffuseImage.isNull(); }
};

struct SubMesh3D {
    uint32_t indexOffset = 0;
    uint32_t indexCount = 0;
    int materialIndex = -1;
};

struct Mesh3D {
    QVector<QVector3D> vertices;
    QVector<QVector3D> normals;
    QVector<QVector2D> uvs;
    QVector<uint32_t> indices;  // triangle list (size is a multiple of 3)
    QVector<Material3D> materials;
    QVector<SubMesh3D> subMeshes;
    QVector<QVector<QVector3D>> animatedFrames;  // per-frame vertex cache (Alembic P samples / USD points.timeSamples)
    double animationFps = 24.0;
    // Optional (Alembic): vertex -> smoothing group. Vertices split only for UV seams share one normal;
    // hard edges use different groups. Empty = per-vertex normals.
    QVector<uint32_t> smoothGroups;
    // USD scenes: transform / point-sample / skinning evaluation per frame and the bone pose.
    // Shared between copies of the mesh (the viewport's copy and the one it was loaded into).
    std::shared_ptr<SceneAnimator3D> animator;
    int currentFrame = 0;

    QVector3D boundsMin{ -1.f, -1.f, -1.f };
    QVector3D boundsMax{ 1.f, 1.f, 1.f };

    QString name;
    QString format;
    QString sourcePath;
    QString warning;

    bool isEmpty() const { return vertices.isEmpty() || indices.size() < 3; }
    int vertexCount() const { return static_cast<int>(vertices.size()); }
    int triangleCount() const { return static_cast<int>(indices.size() / 3); }
    bool isAnimated() const;
    int animationFrameCount() const;
    bool setAnimationFrame(int frameIndex);
    bool hasRig() const;
    // Re-evaluates the current frame (after the bone pose changed).
    bool refreshPose();
    bool hasTexture() const;
    int textureCount() const;
    QVector3D center() const { return (boundsMin + boundsMax) * 0.5f; }
    float boundingRadius() const;

    void clear();
    void computeBounds();
    void computeNormals(bool force = false);
    void ensureUvs();
    void ensureDefaultSubMesh();
    bool setOverrideTexture(const QString& imagePath, QString* error = nullptr);

    static Mesh3D makeSampleCube(float size = 2.0f);
    static Mesh3D makeSampleSphere(float radius = 1.15f, int stacks = 20, int slices = 32);
    static Mesh3D makeSampleTorus(float majorR = 1.0f, float minorR = 0.36f, int segU = 36, int segV = 20);

    // Built-in loaders for OBJ (+MTL/textures), FBX (ASCII + Binary + UVs/textures),
    // USD/USDA/USDZ (+primvars:st/UsdUVTexture + USDC detection), Alembic (.abc Ogawa), and STL.
    static bool loadFromFile(const QString& path, Mesh3D& out, QString* error = nullptr);
    static bool isSupportedExtension(const QString& path);
    static bool isSupportedTextureExtension(const QString& path);
    static QString fileDialogFilter();
    static QString textureDialogFilter();
};
