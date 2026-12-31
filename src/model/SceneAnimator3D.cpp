#include "model/SceneAnimator3D.h"

#include <algorithm>
#include <cmath>

namespace anim3d {

namespace {

// Value of a sampled channel at t: linear between the two surrounding samples, held outside.
QVector<double> sampleAt(const QMap<double, QVector<double>>& samples, double t)
{
    auto it = samples.lowerBound(t);
    if (it == samples.begin()) return it.value();
    if (it == samples.end()) return std::prev(it).value();
    if (std::abs(it.key() - t) < 1e-9) return it.value();
    auto prev = std::prev(it);
    const double span = it.key() - prev.key();
    const double a = span > 1e-12 ? (t - prev.key()) / span : 1.0;
    const QVector<double>& x = prev.value();
    const QVector<double>& y = it.value();
    if (x.size() != y.size()) return a < 0.5 ? x : y;
    QVector<double> out(x.size());
    for (qsizetype i = 0; i < x.size(); ++i) out[i] = x[i] + (y[i] - x[i]) * a;
    return out;
}

QMatrix4x4 axisRotation(int axis, double deg)
{
    QMatrix4x4 m;
    m.rotate(float(deg), axis == 0 ? 1.f : 0.f, axis == 1 ? 1.f : 0.f, axis == 2 ? 1.f : 0.f);
    return m;
}

}  // namespace

QMatrix4x4 XformOp::at(double t) const
{
    QVector<double> v = samples.isEmpty() ? value : sampleAt(samples, t);
    if (kind == Orient && !samples.isEmpty()) {  // quaternions: slerp, not lerp
        auto it = samples.lowerBound(t);
        if (it != samples.begin() && it != samples.end() && it.value().size() >= 4 && std::prev(it).value().size() >= 4) {
            auto prev = std::prev(it);
            const auto& a = prev.value();
            const auto& b = it.value();
            const double span = it.key() - prev.key();
            const float f = span > 1e-12 ? float((t - prev.key()) / span) : 1.f;
            const QQuaternion q = QQuaternion::slerp(QQuaternion(float(a[0]), float(a[1]), float(a[2]), float(a[3])),
                                                     QQuaternion(float(b[0]), float(b[1]), float(b[2]), float(b[3])), f);
            v = { q.scalar(), q.x(), q.y(), q.z() };
        }
    }
    QMatrix4x4 m;
    auto c = [&](int i, double d) { return i < v.size() ? v[i] : d; };
    switch (kind) {
    case Translate: m.translate(float(c(0, 0)), float(c(1, 0)), float(c(2, 0))); break;
    case Scale: m.scale(float(c(0, 1)), float(c(1, 1)), float(c(2, 1))); break;
    case RotateX: m = axisRotation(0, c(0, 0)); break;
    case RotateY: m = axisRotation(1, c(0, 0)); break;
    case RotateZ: m = axisRotation(2, c(0, 0)); break;
    case RotateEuler:
        // The first axis is applied first: M = R(third) * R(second) * R(first).
        m = axisRotation(axes[2], c(axes[2], 0)) * axisRotation(axes[1], c(axes[1], 0)) * axisRotation(axes[0], c(axes[0], 0));
        break;
    case Orient: m.rotate(QQuaternion(float(c(0, 1)), float(c(1, 0)), float(c(2, 0)), float(c(3, 0))).normalized()); break;
    case Transform:
        if (v.size() >= 16) {
            float f[16];
            for (int i = 0; i < 16; ++i) f[i] = float(v[i]);
            m = QMatrix4x4(f).transposed();  // USD writes row-vector matrices
        }
        break;
    }
    return invert ? m.inverted() : m;
}

bool XformNode::animated() const
{
    for (const XformOp& op : ops)
        if (op.samples.size() > 1) return true;
    return false;
}

QMatrix4x4 XformNode::local(double t) const
{
    QMatrix4x4 m;
    for (const XformOp& op : ops) m *= op.at(t);
    return m;
}

}  // namespace anim3d

namespace {

template <typename T>
QVector<T> channelAt(const anim3d::Channel<T>& ch, double t)
{
    if (ch.samples.isEmpty()) return ch.value;
    auto it = ch.samples.lowerBound(t);
    if (it == ch.samples.begin()) return it.value();
    if (it == ch.samples.end()) return std::prev(it).value();
    if (std::abs(it.key() - t) < 1e-9) return it.value();
    auto prev = std::prev(it);
    const double span = it.key() - prev.key();
    const float a = span > 1e-12 ? float((t - prev.key()) / span) : 1.f;
    const QVector<T>& x = prev.value();
    const QVector<T>& y = it.value();
    if (x.size() != y.size()) return a < 0.5f ? x : y;
    QVector<T> out(x.size());
    for (qsizetype i = 0; i < x.size(); ++i) {
        if constexpr (std::is_same_v<T, QQuaternion>) out[i] = QQuaternion::slerp(x[i], y[i], a);
        else out[i] = x[i] + (y[i] - x[i]) * a;
    }
    return out;
}

QVector<QVector3D> pointsAt(const ScenePiece3D& p, double t)
{
    if (p.pointSamples.isEmpty()) return p.points;
    auto it = p.pointSamples.lowerBound(t);
    if (it == p.pointSamples.begin()) return it.value();
    if (it == p.pointSamples.end()) return std::prev(it).value();
    if (std::abs(it.key() - t) < 1e-9) return it.value();
    auto prev = std::prev(it);
    const double span = it.key() - prev.key();
    const float a = span > 1e-12 ? float((t - prev.key()) / span) : 1.f;
    const QVector<QVector3D>& x = prev.value();
    const QVector<QVector3D>& y = it.value();
    if (x.size() != y.size()) return a < 0.5f ? x : y;
    QVector<QVector3D> out(x.size());
    for (qsizetype i = 0; i < x.size(); ++i) out[i] = x[i] + (y[i] - x[i]) * a;
    return out;
}

}  // namespace

QMatrix4x4 SceneAnimator3D::nodeWorld(int node, double t) const
{
    QMatrix4x4 m;
    int guard = 0;
    while (node >= 0 && node < nodes.size() && guard++ < 1024) {
        const anim3d::XformNode& n = nodes[node];
        m = n.local(t) * m;
        if (n.resetsStack) break;
        node = n.parent;
    }
    return rootTransform * m;
}

QVector<QMatrix4x4> SceneAnimator3D::jointSkel(int skeleton, double t, bool withPose) const
{
    const Skeleton3D& sk = skeletons[skeleton];
    const qsizetype n = sk.joints.size();
    QVector<QMatrix4x4> local(n);
    for (qsizetype j = 0; j < n; ++j) local[j] = sk.joints[j].restLocal;
    if (!sk.animJoint.isEmpty()) {
        const QVector<QVector3D> tr = channelAt(sk.translations, t);
        const QVector<QQuaternion> rot = channelAt(sk.rotations, t);
        const QVector<QVector3D> sc = channelAt(sk.scales, t);
        for (qsizetype a = 0; a < sk.animJoint.size(); ++a) {
            const int j = sk.animJoint[a];
            if (j < 0 || j >= n) continue;
            // Missing channels fall back to the rest pose's own component.
            QMatrix4x4 m;
            const QMatrix4x4& rest = sk.joints[j].restLocal;
            m.translate(a < tr.size() ? tr[a] : rest.column(3).toVector3D());
            if (a < rot.size()) m.rotate(rot[a].normalized());
            else {
                QMatrix4x4 rr = rest;
                rr.setColumn(3, QVector4D(0, 0, 0, 1));
                m *= rr;
            }
            if (a < sc.size()) m.scale(sc[a]);
            local[j] = m;
        }
    }
    if (withPose && skeleton < m_pose.size()) {
        const QVector<QQuaternion>& pose = m_pose[skeleton];
        for (qsizetype j = 0; j < n && j < pose.size(); ++j)
            if (!pose[j].isIdentity()) {
                QMatrix4x4 r;
                r.rotate(pose[j]);
                local[j] = local[j] * r;
            }
    }
    QVector<QMatrix4x4> skel(n);
    for (qsizetype j = 0; j < n; ++j) {
        const int p = sk.joints[j].parent;
        skel[j] = (p >= 0 && p < j) ? skel[p] * local[j] : local[j];
    }
    return skel;
}

QVector<QMatrix4x4> SceneAnimator3D::jointWorld(int skeleton, int frame, bool withPose) const
{
    if (skeleton < 0 || skeleton >= skeletons.size()) return {};
    const double t = timeAt(frame);
    QVector<QMatrix4x4> m = jointSkel(skeleton, t, withPose);
    const QMatrix4x4 w = nodeWorld(skeletons[skeleton].xformNode, t);
    for (QMatrix4x4& j : m) j = w * j;
    return m;
}

void SceneAnimator3D::evaluate(int frame, QVector<QVector3D>& vertices) const
{
    vertices.resize(vertexCount);
    const double t = timeAt(std::clamp(frame, 0, std::max(0, frames - 1)));
    QVector<QVector<QMatrix4x4>> skin(skeletons.size());  // per skeleton: world * joint * inverse bind
    for (const ScenePiece3D& p : pieces) {
        const QVector<QVector3D> pts = pointsAt(p, t);
        QVector<QVector3D> world(pts.size());
        if (p.skeleton >= 0 && p.skeleton < skeletons.size()) {
            QVector<QMatrix4x4>& sm = skin[p.skeleton];
            if (sm.isEmpty()) {
                const Skeleton3D& sk = skeletons[p.skeleton];
                sm = jointSkel(p.skeleton, t, true);
                const QMatrix4x4 w = nodeWorld(sk.xformNode, t);
                for (qsizetype j = 0; j < sm.size(); ++j) sm[j] = w * sm[j] * sk.joints[j].inverseBind;
            }
            for (qsizetype i = 0; i < pts.size(); ++i) {
                const QVector3D g = p.geomBind.map(pts[i]);
                if (i >= p.jointIndex.size()) { world[i] = g; continue; }
                QVector3D acc(0, 0, 0);
                float wsum = 0.f;
                for (int k = 0; k < 4; ++k) {
                    const float w = p.jointWeight[i][k];
                    const int j = p.jointIndex[i][k];
                    if (w <= 0.f || j < 0 || j >= sm.size()) continue;
                    acc += sm[j].map(g) * w;
                    wsum += w;
                }
                world[i] = wsum > 1e-6f ? acc / wsum : g;
            }
        } else {
            const QMatrix4x4 m = nodeWorld(p.xformNode, t);
            for (qsizetype i = 0; i < pts.size(); ++i) world[i] = m.map(pts[i]);
        }
        for (qsizetype v = 0; v < p.ctrl.size(); ++v) {
            const qsizetype dst = qsizetype(p.vertexStart) + v;
            if (dst >= vertices.size()) break;
            const int c = p.ctrl[v];
            if (c >= 0 && c < world.size()) vertices[dst] = world[c];
        }
    }
}

QVector<QVector3D> SceneAnimator3D::controllerWorld(int controller, int frame) const
{
    if (controller < 0 || controller >= controllers.size()) return {};
    const Controller3D& c = controllers[controller];
    const QVector<QMatrix4x4> jw = jointWorld(c.skeleton, frame, true);
    if (c.joint < 0 || c.joint >= jw.size()) return {};
    QVector<QVector3D> out(c.points.size());
    for (qsizetype i = 0; i < c.points.size(); ++i) out[i] = jw[c.joint].map(c.points[i]);
    return out;
}

void SceneAnimator3D::initPose()
{
    m_pose.resize(skeletons.size());
    for (qsizetype s = 0; s < skeletons.size(); ++s) m_pose[s].fill(QQuaternion(), skeletons[s].joints.size());
}

QQuaternion SceneAnimator3D::pose(int skeleton, int joint) const
{
    if (skeleton < 0 || skeleton >= m_pose.size() || joint < 0 || joint >= m_pose[skeleton].size()) return {};
    return m_pose[skeleton][joint];
}

void SceneAnimator3D::setPose(int skeleton, int joint, const QQuaternion& q)
{
    if (m_pose.size() != skeletons.size()) initPose();
    if (skeleton < 0 || skeleton >= m_pose.size() || joint < 0 || joint >= m_pose[skeleton].size()) return;
    m_pose[skeleton][joint] = q.normalized();
}

bool SceneAnimator3D::hasPose() const
{
    for (const auto& s : m_pose)
        for (const QQuaternion& q : s)
            if (!q.isIdentity() && !qFuzzyCompare(std::abs(q.scalar()), 1.f)) return true;
    return false;
}

void SceneAnimator3D::resetPose(int skeleton, int joint)
{
    if (m_pose.size() != skeletons.size()) initPose();
    for (qsizetype s = 0; s < m_pose.size(); ++s) {
        if (skeleton >= 0 && s != skeleton) continue;
        for (qsizetype j = 0; j < m_pose[s].size(); ++j)
            if (joint < 0 || j == joint) m_pose[s][j] = QQuaternion();
    }
}
