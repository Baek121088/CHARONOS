#pragma once

// Per-frame evaluation of a loaded 3D scene (USD): transform hierarchy with animated xform ops,
// point samples (blend shapes / caches) and linear blend skinning, plus a simple bone pose that the
// viewport can edit on top of the animation. Mesh3D keeps one of these when a scene needs more than
// a static vertex buffer; setAnimationFrame() asks it for the vertices of a frame.

#include <QMap>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QString>
#include <QVector>
#include <QVector3D>

#include <array>

namespace anim3d {

struct XformOp {
    enum Kind { Translate, Scale, RotateX, RotateY, RotateZ, RotateEuler, Orient, Transform };
    Kind kind = Translate;
    std::array<int, 3> axes{ 0, 1, 2 };  // RotateEuler: application order (first applied first)
    bool invert = false;
    QVector<double> value;
    QMap<double, QVector<double>> samples;
    QMatrix4x4 at(double t) const;
};

struct XformNode {
    QString path;
    int parent = -1;
    bool resetsStack = false;
    QVector<XformOp> ops;
    bool animated() const;
    QMatrix4x4 local(double t) const;
};

template <typename T>
struct Channel {
    QVector<T> value;
    QMap<double, QVector<T>> samples;
    bool animated() const { return samples.size() > 1; }
};

}  // namespace anim3d

struct Joint3D {
    QString name;  // leaf name (j_mid)
    QString path;  // joint token (j_root/j_mid)
    int parent = -1;
    QMatrix4x4 restLocal;
    QMatrix4x4 inverseBind;  // inverse of the bind transform (skeleton space)
};

struct Skeleton3D {
    QString primPath;
    int xformNode = -1;  // the Skeleton prim's own transform (skeleton space -> world)
    QVector<Joint3D> joints;
    // SkelAnimation, mapped to skeleton joint order (missing joints keep restLocal).
    QVector<int> animJoint;  // animation joint i -> skeleton joint index (-1 if unknown)
    anim3d::Channel<QVector3D> translations, scales;
    anim3d::Channel<QQuaternion> rotations;
    bool animated() const { return translations.animated() || scales.animated() || rotations.animated(); }
};

struct Controller3D {
    QString name;
    int skeleton = -1;
    int joint = -1;
    QVector<QVector3D> points;  // in the joint's space
    bool closed = true;
    QVector3D color{ 1.f, 1.f, 0.f };
};

struct ScenePiece3D {
    QString name;
    QString primPath;
    uint32_t vertexStart = 0;
    QVector<int> ctrl;          // per output vertex: control point index
    int xformNode = -1;         // mesh -> world (unskinned meshes)
    QVector<QVector3D> points;  // control points (mesh space)
    QMap<double, QVector<QVector3D>> pointSamples;
    bool flipWinding = false;
    // Skinning (UsdSkel): result is in skeleton space, then the skeleton's world transform.
    int skeleton = -1;
    QMatrix4x4 geomBind;
    QVector<std::array<int, 4>> jointIndex;    // per control point, skeleton joint indices
    QVector<std::array<float, 4>> jointWeight;  // normalized
};

class SceneAnimator3D {
public:
    QVector<anim3d::XformNode> nodes;
    QVector<ScenePiece3D> pieces;
    QVector<Skeleton3D> skeletons;
    QVector<Controller3D> controllers;
    QMatrix4x4 rootTransform;  // up-axis correction
    double startTime = 0;
    double timeStep = 1;
    int frames = 1;
    int vertexCount = 0;

    double timeAt(int frame) const { return startTime + timeStep * frame; }
    bool hasMotion() const { return frames > 1; }
    bool hasRig() const { return !skeletons.isEmpty(); }

    QMatrix4x4 nodeWorld(int node, double t) const;
    // Joint transforms of a skeleton in world space at `frame` (pose included when asked).
    QVector<QMatrix4x4> jointWorld(int skeleton, int frame, bool withPose = true) const;
    // Every vertex of the merged mesh at `frame`.
    void evaluate(int frame, QVector<QVector3D>& vertices) const;
    // Controller curve in world space at `frame`.
    QVector<QVector3D> controllerWorld(int controller, int frame) const;

    // Bone pose: an extra local rotation per joint, applied after the animation.
    QQuaternion pose(int skeleton, int joint) const;
    void setPose(int skeleton, int joint, const QQuaternion& q);
    bool hasPose() const;
    void resetPose(int skeleton = -1, int joint = -1);
    QVector<QVector<QQuaternion>> poseSnapshot() const { return m_pose; }
    void restorePose(const QVector<QVector<QQuaternion>>& snap) { m_pose = snap; }
    void initPose();

private:
    QVector<QMatrix4x4> jointSkel(int skeleton, double t, bool withPose) const;
    QVector<QVector<QQuaternion>> m_pose;  // [skeleton][joint]
};
