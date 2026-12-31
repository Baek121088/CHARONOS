#pragma once

// Builds a Mesh3D from a text USD scene: every visible Mesh with its world transform, per-mesh
// UsdPreviewSurface materials and textures, faceVarying UVs and normals, point samples, transform
// animation and UsdSkel skinning. Whatever moves over time is evaluated per frame by a
// SceneAnimator3D attached to the mesh, which also carries the skeleton for bone posing.

#include "model/Mesh3D.h"

#include <QByteArray>
#include <QImage>
#include <QString>

#include <functional>

using UsdTextureLoader = std::function<QImage(const QString& asset, QString* resolvedPath)>;

bool buildUsdScene(const QByteArray& usdaText, const UsdTextureLoader& loadTexture, Mesh3D& out, QString* error);

// Reads a <scene>.charonos_rig.json written by the Maya exporter and attaches its controller
// curves to the mesh's skeletons. Returns false when the file is missing or names no known joint.
bool loadCharonosRig(const QString& jsonPath, Mesh3D& mesh, QString* error = nullptr);
