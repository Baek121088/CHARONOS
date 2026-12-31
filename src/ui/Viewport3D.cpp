#include "Viewport3D.h"

#include "Icons.h"
#include "Lang.h"
#include "Palette.h"
#include "model/AnnotationPainter.h"
#include "model/SceneAnimator3D.h"
#include "platform/Platform.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QTextCursor>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {

constexpr float kDegToRad = 3.14159265358979323846f / 180.f;

const char* kMeshVert = R"(
attribute vec3 aPos;
attribute vec3 aNormal;
attribute vec2 aUv;
uniform mat4 uMvp;
uniform mat4 uModel;
varying vec3 vNormal;
varying vec3 vWorldPos;
varying vec2 vUv;
void main() {
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vNormal = normalize(mat3(uModel) * aNormal);
    vUv = aUv;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char* kMeshFrag = R"(
uniform vec3 uCamPos;
uniform vec3 uBaseColor;
uniform float uWireframe;
uniform float uHasTexture;
uniform sampler2D uDiffuseMap;
varying vec3 vNormal;
varying vec3 vWorldPos;
varying vec2 vUv;
void main() {
    if (uWireframe > 0.5) {
        gl_FragColor = vec4(uBaseColor, 1.0);
        return;
    }
    vec3 N = normalize(vNormal);
    vec3 V = normalize(uCamPos - vWorldPos);
    if (dot(N, V) < 0.0) N = -N;

    vec3 albedo = uBaseColor;
    if (uHasTexture > 0.5) {
        vec4 tex = texture2D(uDiffuseMap, vec2(vUv.x, 1.0 - vUv.y));
        albedo = tex.rgb * uBaseColor;
    }

    // 3-point Maya studio viewport rig (warm key, cool rim, soft ground fill)
    vec3 keyDir  = normalize(vec3(0.55, 0.85, 0.65));
    vec3 fillDir = normalize(vec3(-0.70, 0.30, -0.45));
    vec3 rimDir  = normalize(vec3(0.15, 0.45, -0.90));

    float keyDiff  = max(dot(N, keyDir), 0.0);
    float fillDiff = max(dot(N, fillDir), 0.0);
    float rimDiff  = max(dot(N, rimDir), 0.0);

    vec3 H = normalize(keyDir + V);
    float spec = pow(max(dot(N, H), 0.0), 36.0) * (uHasTexture > 0.5 ? 0.16 : 0.24);

    vec3 ambient = albedo * (uHasTexture > 0.5 ? 0.34 : 0.24);
    vec3 diffuse = albedo * (keyDiff * 0.68 + fillDiff * 0.22)
                 + vec3(0.75, 0.82, 0.94) * (rimDiff * 0.14);
    vec3 col = clamp(ambient + diffuse + vec3(spec), 0.0, 1.0);
    gl_FragColor = vec4(col, 1.0);
}
)";

const char* kLineVert = R"(
attribute vec3 aPos;
attribute vec3 aColor;
uniform mat4 uMvp;
varying vec3 vColor;
void main() {
    vColor = aColor;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char* kLineFrag = R"(
varying vec3 vColor;
void main() {
    gl_FragColor = vec4(vColor, 1.0);
}
)";

struct PackedVertex {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
};

struct LineVertex {
    float px, py, pz;
    float r, g, b;
};

} // namespace

class Viewport3DOverlay final : public QWidget {
public:
    explicit Viewport3DOverlay(Viewport3DCanvas* canvas)
        : QWidget(canvas), m_canvas(canvas)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAttribute(Qt::WA_TranslucentBackground, true);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (!m_canvas) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        m_canvas->paintOverlayHud(p, m_canvas->viewMatrix());
    }

private:
    Viewport3DCanvas* m_canvas = nullptr;
};

Viewport3DCanvas::Viewport3DCanvas(QWidget* parent)
    : QOpenGLWidget(parent)
{
    setObjectName(QStringLiteral("Viewport3DCanvas"));
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
    setMouseTracking(true);
    setMinimumSize(320, 220);

    m_overlay = new Viewport3DOverlay(this);
    m_overlay->setGeometry(rect());
    m_overlay->show();

    m_mesh = Mesh3D::makeSampleCube(2.0f);
    frameSelection();
}

Viewport3DCanvas::~Viewport3DCanvas()
{
    if (m_glReady) {
        makeCurrent();
        releaseMaterialTextures();
        m_vbo.destroy();
        m_ibo.destroy();
        m_gridVbo.destroy();
        m_meshProg.removeAllShaders();
        m_lineProg.removeAllShaders();
        doneCurrent();
    }
}

void Viewport3DCanvas::setMesh(const Mesh3D& mesh, bool autoFrame)
{
    m_mesh = mesh;
    m_animFrame = 0;
    m_poseSkel = m_poseJoint = -1;
    m_poseUndo.clear();
    m_poseRedo.clear();
    if (m_nav == NavMode::Pose) m_nav = NavMode::None;
    if (m_poseMode && !m_mesh.hasRig()) {
        m_poseMode = false;
        emit poseModeChanged(false);
    }
    emit poseSelectionChanged();
    if (m_mesh.normals.size() != m_mesh.vertices.size()) m_mesh.computeNormals();
    m_mesh.computeBounds();
    m_mesh.ensureUvs();
    m_mesh.ensureDefaultSubMesh();
    m_meshDirty = true;
    m_texturesDirty = true;
    m_bannerText = m_mesh.warning;
    m_bannerError = false;
    if (autoFrame) frameSelection();
    emit meshChanged(m_mesh);
    update();
}

bool Viewport3DCanvas::setAnimationFrame(int frameIndex)
{
    if (!m_mesh.isAnimated()) {
        m_animFrame = std::max(0, frameIndex);
        return false;
    }
    const int clamped = std::clamp(frameIndex, 0, m_mesh.animationFrameCount() - 1);
    if (clamped == m_animFrame && !m_meshDirty) return true;
    m_animFrame = clamped;
    if (m_mesh.setAnimationFrame(clamped)) {
        m_meshDirty = true;
        if (m_overlay) m_overlay->update();
        update();
        return true;
    }
    return false;
}

bool Viewport3DCanvas::applyTextureFile(const QString& imagePath, QString* error)
{
    if (!m_mesh.setOverrideTexture(imagePath, error)) return false;
    m_meshDirty = true;
    m_texturesDirty = true;
    m_showTextures = true;
    emit showTexturesChanged(true);
    emit meshChanged(m_mesh);
    update();
    return true;
}

void Viewport3DCanvas::setShadingMode(ShadingMode mode)
{
    if (m_shading == mode) return;
    m_shading = mode;
    emit shadingModeChanged(mode);
    update();
}

void Viewport3DCanvas::setShowTextures(bool on)
{
    if (m_showTextures == on) return;
    m_showTextures = on;
    emit showTexturesChanged(on);
    update();
}

void Viewport3DCanvas::setShowGrid(bool on)
{
    if (m_showGrid == on) return;
    m_showGrid = on;
    emit showGridChanged(on);
    update();
}

void Viewport3DCanvas::setTool(Tool tool)
{
    if (isEditingText()) finishTextEdit(true);
    m_tool = tool;
    if (tool != Tool::Select) m_selectedIds.clear();
    updateToolCursor();
    update();
}

void Viewport3DCanvas::setBrush(const QColor& color, double size, double opacity)
{
    m_color = color;
    m_brushSize = size;
    m_brushOpacity = opacity;
    update();
}

void Viewport3DCanvas::setShowAnnotations(bool on)
{
    if (m_showAnnotations == on) return;
    m_showAnnotations = on;
    if (m_overlay) m_overlay->update();
    update();
}

void Viewport3DCanvas::setAnnotations(const QVector<Annotation>& annotations)
{
    m_annotations = annotations;
    QSet<QString> present;
    for (const Annotation& a : m_annotations) present.insert(a.id);
    m_selectedIds.intersect(present);
    if (m_overlay) m_overlay->update();
    update();
}

bool Viewport3DCanvas::isEditingText() const
{
    return m_textEdit && m_textEdit->isVisible();
}

void Viewport3DCanvas::commitEdits()
{
    if (isEditingText()) finishTextEdit(true);
    if (m_nav == NavMode::Draw && m_draft) {
        Annotation a = shapedDraft();
        m_draft.reset();
        m_nav = NavMode::None;
        const QRectF box = AnnotationPainter::boundingBox(a, QSizeF(size()));
        if (a.type == QLatin1String("stroke") || box.width() > 6 || box.height() > 6)
            emit annotationCreated(a);
    } else if (m_nav == NavMode::Erase) {
        m_nav = NavMode::None;
        emit eraseEnd();
    } else if (m_nav == NavMode::Move) {
        m_nav = NavMode::None;
        if (m_moveChanged) {
            QVector<Annotation> changed;
            for (const Annotation& a : m_annotations)
                if (m_selectedIds.contains(a.id)) changed.append(a);
            if (!changed.isEmpty()) emit annotationsEdited(changed);
        }
        m_moveOrig.clear();
        m_moveChanged = false;
    }
    update();
}

void Viewport3DCanvas::updateToolCursor()
{
    switch (m_tool) {
    case Tool::Select: setCursor(Qt::ArrowCursor); break;
    case Tool::Text: setCursor(Qt::IBeamCursor); break;
    case Tool::Eraser: setCursor(Qt::CrossCursor); break;
    default: setCursor(Qt::CrossCursor); break;
    }
}

QPointF Viewport3DCanvas::toNorm(const QPointF& widgetPt) const
{
    const double w = std::max(1.0, double(width()));
    const double h = std::max(1.0, double(height()));
    return QPointF(widgetPt.x() / w, widgetPt.y() / h);
}

QString Viewport3DCanvas::hitAnnotation(const QPointF& widgetPt) const
{
    const QSizeF sz(std::max(1, width()), std::max(1, height()));
    for (qsizetype i = m_annotations.size() - 1; i >= 0; --i) {
        const Annotation& a = m_annotations[i];
        if (a.locked) continue;
        if (AnnotationPainter::hitShape(a, sz, widgetPt, 10.0)) return a.id;
    }
    return {};
}

Annotation Viewport3DCanvas::shapedDraft() const
{
    Annotation a = *m_draft;
    if (a.type == QLatin1String("stroke") && !m_straightStroke)
        PenShaping::applyTaper(a, QSizeF(std::max(1, width()), std::max(1, height())), m_pen);
    return a;
}

void Viewport3DCanvas::updateDraft(const QPointF& widgetPt, Qt::KeyboardModifiers mods, bool finish)
{
    if (!m_draft) return;
    QPointF n = toNorm(widgetPt);
    const QPointF s = toNorm(m_draftStart);
    Annotation& a = *m_draft;
    if (a.type == QLatin1String("stroke")) {
        m_straightStroke = m_straightStroke || bool(mods & Qt::ShiftModifier);
        if (m_straightStroke) {
            a.points = { s, n };
            return;
        }
        if (!finish && m_pen.stabilizer > 0) {
            m_stabInk = PenShaping::stabilize(m_stabInk, widgetPt, PenShaping::stringLengthPx(m_pen.stabilizer));
            n = toNorm(m_stabInk);
        }
        const QPointF last = a.points.isEmpty() ? QPointF(-1, -1) : a.points.last();
        const double dx = (n.x() - last.x()) * width();
        const double dy = (n.y() - last.y()) * height();
        if (std::hypot(dx, dy) >= 1.2) a.points.append(n);
    } else if (a.type == QLatin1String("line") || a.type == QLatin1String("arrow")) {
        a.x2 = n.x();
        a.y2 = n.y();
    } else if (a.type == QLatin1String("rect")) {
        a.x = std::min(s.x(), n.x());
        a.y = std::min(s.y(), n.y());
        a.w = std::abs(n.x() - s.x());
        a.h = std::abs(n.y() - s.y());
    } else if (a.type == QLatin1String("circle")) {
        const double rx = std::abs(n.x() - s.x()) / 2.0;
        const double ry = std::abs(n.y() - s.y()) / 2.0;
        const bool freeEllipse = (mods & Qt::ShiftModifier) != 0;
        if (freeEllipse) {
            a.rx = rx;
            a.ry = ry;
        } else {
            const double rad = std::max(rx * width(), ry * height());
            a.rx = rad / std::max(1, width());
            a.ry = rad / std::max(1, height());
        }
        a.cx = (s.x() + n.x()) / 2.0;
        a.cy = (s.y() + n.y()) / 2.0;
    }
}

void Viewport3DCanvas::beginTextEdit(const Annotation& a, bool isNew)
{
    const Annotation next = a;
    if (isEditingText()) finishTextEdit(true);
    emit editStarted();
    if (!m_textEdit) {
        m_textEdit = new QPlainTextEdit(this);
        m_textEdit->setObjectName(QStringLiteral("Viewport3DTextEdit"));
        m_textEdit->setFrameStyle(QFrame::NoFrame);
        m_textEdit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_textEdit->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_textEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
        m_textEdit->document()->setDocumentMargin(0);
        m_textEdit->installEventFilter(this);
        connect(m_textEdit, &QPlainTextEdit::textChanged, this, &Viewport3DCanvas::positionTextEditor);
    }
    m_textAnn = next;
    m_textOriginal = next;
    m_textIsNew = isNew;
    m_textEdit->setPlainText(next.text);
    positionTextEditor();
    m_textEdit->show();
    m_textEdit->raise();
    m_textEdit->setFocus();
    m_textEdit->moveCursor(QTextCursor::End);
    update();
}

void Viewport3DCanvas::positionTextEditor()
{
    if (!m_textEdit) return;
    const Annotation& a = m_textAnn;
    QFont f(a.fontFamily);
    f.setBold(a.bold);
    f.setItalic(a.italic);
    f.setPixelSize(std::max(10, int(std::round(a.fontSize * a.scale))));
    QColor bg = a.useBg ? QColor(a.bgColor.isEmpty() ? QStringLiteral("#202020") : a.bgColor) : QColor(0, 0, 0, 110);
    if (a.useBg) bg.setAlphaF(std::clamp(bg.alphaF() * a.bgOpacity * a.opacity, 0.0, 1.0));
    QString fam = a.fontFamily;
    fam.replace('\\', "\\\\"); fam.replace('"', "\\\"");
    m_textEdit->setStyleSheet(QStringLiteral(
        "QPlainTextEdit { font-family: \"%1\"; font-size: %2px; color: %3; background: %4; "
        "border: 1px dashed rgba(255,255,255,160); border-radius: 3px; padding: 2px 4px; }")
        .arg(fam)
        .arg(f.pixelSize())
        .arg(QColor(a.color.red(), a.color.green(), a.color.blue(), qRound(a.opacity * 255)).name(QColor::HexArgb))
        .arg(bg.name(QColor::HexArgb)));
    m_textEdit->setFont(f);
    const QFontMetricsF fm(f);
    double w = fm.horizontalAdvance(QStringLiteral("M")) * 4;
    const QStringList lines = m_textEdit->toPlainText().split(QLatin1Char('\n'));
    for (const QString& l : lines) w = std::max(w, fm.horizontalAdvance(l) + fm.horizontalAdvance(QStringLiteral("M")) * 1.5);
    const double h = fm.lineSpacing() * std::max<qsizetype>(1, lines.size()) + 10;
    const int px = int((a.x * a.scale + a.tx) * width());
    const int py = int((a.y * a.scale + a.ty) * height());
    m_textEdit->setGeometry(std::clamp(px - 4, 4, std::max(4, width() - 60)),
                            std::clamp(py - 4, 4, std::max(4, height() - 32)),
                            std::min(width() - 12, int(w) + 12),
                            int(h));
}

void Viewport3DCanvas::finishTextEdit(bool commit)
{
    if (!isEditingText()) return;
    QString text = m_textEdit->toPlainText();
    while (text.endsWith(QLatin1Char('\n')) || text.endsWith(QLatin1Char(' '))) text.chop(1);
    m_textEdit->hide();
    setFocus();
    if (commit) {
        Annotation a = m_textAnn;
        a.text = text;
        if (m_textIsNew) {
            if (!text.isEmpty()) emit annotationCreated(a);
        } else if (text.isEmpty()) {
            emit annotationsRemoved({ a.id });
        } else if (a.toJson() != m_textOriginal.toJson()) {
            emit annotationsEdited({ a });
        }
    }
    update();
}

void Viewport3DCanvas::frameSelection()
{
    if (m_mesh.isEmpty()) {
        m_pivot = QVector3D(0.f, 0.f, 0.f);
        m_distance = 6.0f;
    } else {
        m_pivot = m_mesh.center();
        const float r = std::max(0.25f, m_mesh.boundingRadius());
        const float halfFovRad = (effectiveFovY() * 0.5f) * kDegToRad;
        m_distance = std::clamp((r / std::sin(halfFovRad)) * 1.18f, 0.4f, 4000.f);
    }
    update();
    emit userCameraChanged();
}

float Viewport3DCanvas::effectiveFovY() const
{
    return m_fov;
}

void Viewport3DCanvas::resetCamera()
{
    m_yaw = 45.f;
    m_pitch = 24.f;
    frameSelection();
}

int Viewport3DCanvas::uploadedTextureCount() const
{
    int n = 0;
    for (GLuint id : m_matTextures)
        if (id != 0) ++n;
    return n;
}

void Viewport3DCanvas::setStatusBanner(const QString& text, bool isError)
{
    m_bannerText = text;
    m_bannerError = isError;
    update();
}

void Viewport3DCanvas::releaseMaterialTextures()
{
    if (!m_glReady) {
        m_matTextures.clear();
        return;
    }
    for (GLuint id : m_matTextures) {
        if (id != 0) glDeleteTextures(1, &id);
    }
    m_matTextures.clear();
}

void Viewport3DCanvas::uploadMaterialTextures()
{
    m_texturesDirty = false;
    releaseMaterialTextures();
    if (!m_glReady || m_mesh.materials.isEmpty()) return;

    m_matTextures.fill(0, m_mesh.materials.size());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (qsizetype i = 0; i < m_mesh.materials.size(); ++i) {
        const QImage& img = m_mesh.materials[i].diffuseImage;
        if (img.isNull()) continue;
        const QImage rgba = (img.format() == QImage::Format_RGBA8888)
            ? img : img.convertToFormat(QImage::Format_RGBA8888);
        GLuint tex = 0;
        glGenTextures(1, &tex);
        if (tex == 0) continue;
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rgba.width(), rgba.height(), 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
        m_matTextures[i] = tex;
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

void Viewport3DCanvas::buildGridGeometry()
{
    QVector<LineVertex> lines;
    const int half = 12;
    const float minorC = 0.22f;
    const float majorC = 0.30f;

    for (int i = -half; i <= half; ++i) {
        if (i == 0) continue;
        const float c = (i % 4 == 0) ? majorC : minorC;
        lines.append({ float(i), 0.f, float(-half), c, c, c });
        lines.append({ float(i), 0.f, float(half),  c, c, c });
        lines.append({ float(-half), 0.f, float(i), c, c, c });
        lines.append({ float(half),  0.f, float(i), c, c, c });
    }
    lines.append({ float(-half), 0.001f, 0.f, 0.78f, 0.33f, 0.30f });
    lines.append({ float(half),  0.001f, 0.f, 0.78f, 0.33f, 0.30f });
    lines.append({ 0.f, 0.001f, float(-half), 0.30f, 0.52f, 0.78f });
    lines.append({ 0.f, 0.001f, float(half),  0.30f, 0.52f, 0.78f });

    m_gridVertexCount = int(lines.size());
    if (!m_gridVbo.isCreated()) m_gridVbo.create();
    m_gridVbo.bind();
    m_gridVbo.allocate(lines.constData(), int(lines.size() * sizeof(LineVertex)));
    m_gridVbo.release();
}

void Viewport3DCanvas::uploadMeshBuffers()
{
    m_meshDirty = false;
    m_indexCount = 0;
    if (!m_glReady || m_mesh.isEmpty()) return;

    QVector<PackedVertex> packed;
    packed.resize(m_mesh.vertices.size());
    for (qsizetype i = 0; i < m_mesh.vertices.size(); ++i) {
        const QVector3D& v = m_mesh.vertices[i];
        const QVector3D n = (i < m_mesh.normals.size()) ? m_mesh.normals[i] : QVector3D(0.f, 1.f, 0.f);
        const QVector2D uv = (i < m_mesh.uvs.size()) ? m_mesh.uvs[i] : QVector2D(0.f, 0.f);
        packed[i] = { v.x(), v.y(), v.z(), n.x(), n.y(), n.z(), uv.x(), uv.y() };
    }

    if (!m_vbo.isCreated()) m_vbo.create();
    m_vbo.bind();
    m_vbo.allocate(packed.constData(), int(packed.size() * sizeof(PackedVertex)));
    m_vbo.release();

    QVector<uint32_t> combined;
    const qsizetype triCount = m_mesh.indices.size() / 3;
    const bool buildWire = triCount <= 250'000;
    combined.reserve(m_mesh.indices.size() + (buildWire ? triCount * 6 : 0));
    combined = m_mesh.indices;
    if (buildWire) {
        for (qsizetype i = 0; i + 2 < m_mesh.indices.size(); i += 3) {
            const uint32_t a = m_mesh.indices[i];
            const uint32_t b = m_mesh.indices[i + 1];
            const uint32_t c = m_mesh.indices[i + 2];
            combined << a << b << b << c << c << a;
        }
    }

    if (!m_ibo.isCreated()) m_ibo.create();
    m_ibo.bind();
    m_ibo.allocate(combined.constData(), int(combined.size() * sizeof(uint32_t)));
    m_ibo.release();
    m_indexCount = int(m_mesh.indices.size());
}

void Viewport3DCanvas::initializeGL()
{
    initializeOpenGLFunctions();
    m_glReady = true;

    const bool okMesh =
        m_meshProg.addShaderFromSourceCode(QOpenGLShader::Vertex, kMeshVert) &&
        m_meshProg.addShaderFromSourceCode(QOpenGLShader::Fragment, kMeshFrag) &&
        m_meshProg.link();
    const bool okLine =
        m_lineProg.addShaderFromSourceCode(QOpenGLShader::Vertex, kLineVert) &&
        m_lineProg.addShaderFromSourceCode(QOpenGLShader::Fragment, kLineFrag) &&
        m_lineProg.link();
    m_shadersReady = okMesh && okLine;

    if (m_shadersReady) {
        buildGridGeometry();
        uploadMeshBuffers();
        uploadMaterialTextures();
    }
}

void Viewport3DCanvas::resizeGL(int w, int h)
{
    if (!m_glReady) return;
    const qreal dpr = devicePixelRatioF();
    glViewport(0, 0, std::max(1, int(std::round(w * dpr))), std::max(1, int(std::round(h * dpr))));
}

void Viewport3DCanvas::resizeEvent(QResizeEvent* e)
{
    QOpenGLWidget::resizeEvent(e);
    if (m_overlay) m_overlay->setGeometry(rect());
}

QMatrix4x4 Viewport3DCanvas::viewMatrix(QVector3D* outCamPos, QVector3D* outRight, QVector3D* outUp) const
{
    const float yawRad = m_yaw * kDegToRad;
    const float pitchRad = m_pitch * kDegToRad;
    const float cp = std::cos(pitchRad);
    const QVector3D offset(
        m_distance * cp * std::sin(yawRad),
        m_distance * std::sin(pitchRad),
        m_distance * cp * std::cos(yawRad));
    const QVector3D camPos = m_pivot + offset;
    const QVector3D worldUp(0.f, 1.f, 0.f);
    const QVector3D forward = (m_pivot - camPos).normalized();
    const QVector3D right = QVector3D::crossProduct(forward, worldUp).normalized();
    const QVector3D up = QVector3D::crossProduct(right, forward).normalized();

    if (outCamPos) *outCamPos = camPos;
    if (outRight) *outRight = right;
    if (outUp) *outUp = up;

    QMatrix4x4 view;
    view.lookAt(camPos, m_pivot, up);
    return view;
}

QMatrix4x4 Viewport3DCanvas::projectionMatrix() const
{
    QMatrix4x4 proj;
    const float aspect = float(std::max(1, width())) / float(std::max(1, height()));
    const float nearPlane = std::max(0.01f, m_distance * 0.002f);
    const float farPlane = std::max(200.f, m_distance * 25.f + m_mesh.boundingRadius() * 6.f);
    proj.perspective(effectiveFovY(), aspect, nearPlane, farPlane);
    return proj;
}

void Viewport3DCanvas::paintGL()
{
    QVector3D camPos;
    const QMatrix4x4 view = viewMatrix(&camPos);
    const QMatrix4x4 proj = projectionMatrix();
    const QMatrix4x4 mvp = proj * view;

    if (m_glReady) {
        const qreal dpr = devicePixelRatioF();
        glViewport(0, 0, std::max(1, qRound(width() * dpr)), std::max(1, qRound(height() * dpr)));
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_STENCIL_TEST);
        glDepthMask(GL_TRUE);
        glClearColor(0.094f, 0.094f, 0.090f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    if (m_glReady && m_shadersReady) {
        if (m_meshDirty) uploadMeshBuffers();
        if (m_texturesDirty) uploadMaterialTextures();

        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);

        if (m_showGrid && m_gridVbo.isCreated() && m_gridVertexCount > 0) {
            m_lineProg.bind();
            m_lineProg.setUniformValue("uMvp", mvp);
            m_gridVbo.bind();
            const int posLoc = m_lineProg.attributeLocation("aPos");
            const int colLoc = m_lineProg.attributeLocation("aColor");
            if (posLoc >= 0) {
                m_lineProg.enableAttributeArray(posLoc);
                m_lineProg.setAttributeBuffer(posLoc, GL_FLOAT, 0, 3, int(sizeof(LineVertex)));
            }
            if (colLoc >= 0) {
                m_lineProg.enableAttributeArray(colLoc);
                m_lineProg.setAttributeBuffer(colLoc, GL_FLOAT, 3 * int(sizeof(float)), 3, int(sizeof(LineVertex)));
            }
            glDrawArrays(GL_LINES, 0, m_gridVertexCount);
            if (posLoc >= 0) m_lineProg.disableAttributeArray(posLoc);
            if (colLoc >= 0) m_lineProg.disableAttributeArray(colLoc);
            m_gridVbo.release();
            m_lineProg.release();
        }

        if (m_vbo.isCreated() && m_ibo.isCreated() && m_indexCount >= 3) {
            m_meshProg.bind();
            m_meshProg.setUniformValue("uMvp", mvp);
            m_meshProg.setUniformValue("uModel", QMatrix4x4());
            m_meshProg.setUniformValue("uCamPos", camPos);
            m_meshProg.setUniformValue("uDiffuseMap", 0);

            m_vbo.bind();
            m_ibo.bind();
            const int posLoc = m_meshProg.attributeLocation("aPos");
            const int nrmLoc = m_meshProg.attributeLocation("aNormal");
            const int uvLoc  = m_meshProg.attributeLocation("aUv");
            if (posLoc >= 0) {
                m_meshProg.enableAttributeArray(posLoc);
                m_meshProg.setAttributeBuffer(posLoc, GL_FLOAT, 0, 3, int(sizeof(PackedVertex)));
            }
            if (nrmLoc >= 0) {
                m_meshProg.enableAttributeArray(nrmLoc);
                m_meshProg.setAttributeBuffer(nrmLoc, GL_FLOAT, 3 * int(sizeof(float)), 3, int(sizeof(PackedVertex)));
            }
            if (uvLoc >= 0) {
                m_meshProg.enableAttributeArray(uvLoc);
                m_meshProg.setAttributeBuffer(uvLoc, GL_FLOAT, 6 * int(sizeof(float)), 2, int(sizeof(PackedVertex)));
            }

            if (m_shading == ShadingMode::Shaded || m_shading == ShadingMode::ShadedWireframe) {
                if (m_shading == ShadingMode::ShadedWireframe) {
                    glEnable(GL_POLYGON_OFFSET_FILL);
                    glPolygonOffset(1.0f, 1.0f);
                }
                m_meshProg.setUniformValue("uWireframe", 0.0f);
                glActiveTexture(GL_TEXTURE0);
                if (!m_mesh.subMeshes.isEmpty()) {
                    for (const SubMesh3D& sm : m_mesh.subMeshes) {
                        if (sm.indexCount < 3 || int(sm.indexOffset + sm.indexCount) > m_indexCount) continue;
                        QVector3D col(0.76f, 0.75f, 0.73f);
                        GLuint texId = 0;
                        if (sm.materialIndex >= 0 && sm.materialIndex < m_mesh.materials.size()) {
                            col = m_mesh.materials[sm.materialIndex].diffuseColor;
                            if (sm.materialIndex < m_matTextures.size()) texId = m_matTextures[sm.materialIndex];
                        }
                        const bool useTex = m_showTextures && texId != 0;
                        m_meshProg.setUniformValue("uBaseColor", col);
                        m_meshProg.setUniformValue("uHasTexture", useTex ? 1.0f : 0.0f);
                        glBindTexture(GL_TEXTURE_2D, useTex ? texId : 0);
                        const auto ptr = reinterpret_cast<const void*>(size_t(sm.indexOffset) * sizeof(uint32_t));
                        glDrawElements(GL_TRIANGLES, int(sm.indexCount), GL_UNSIGNED_INT, ptr);
                    }
                    glBindTexture(GL_TEXTURE_2D, 0);
                } else {
                    m_meshProg.setUniformValue("uBaseColor", QVector3D(0.76f, 0.75f, 0.73f));
                    m_meshProg.setUniformValue("uHasTexture", 0.0f);
                    glDrawElements(GL_TRIANGLES, m_indexCount, GL_UNSIGNED_INT, nullptr);
                }
                if (m_shading == ShadingMode::ShadedWireframe) glDisable(GL_POLYGON_OFFSET_FILL);
            }

            if (m_shading == ShadingMode::Wireframe || m_shading == ShadingMode::ShadedWireframe) {
                const int triCount = m_indexCount / 3;
                if (triCount <= 250'000) {
                    const QVector3D wireColor = (m_shading == ShadingMode::Wireframe)
                        ? QVector3D(0.72f, 0.80f, 0.90f)
                        : QVector3D(0.14f, 0.14f, 0.13f);
                    m_meshProg.setUniformValue("uBaseColor", wireColor);
                    m_meshProg.setUniformValue("uHasTexture", 0.0f);
                    m_meshProg.setUniformValue("uWireframe", 1.0f);
                    const auto offset = reinterpret_cast<const void*>(size_t(m_indexCount) * sizeof(uint32_t));
                    glDrawElements(GL_LINES, triCount * 6, GL_UNSIGNED_INT, offset);
                }
            }

            if (posLoc >= 0) m_meshProg.disableAttributeArray(posLoc);
            if (nrmLoc >= 0) m_meshProg.disableAttributeArray(nrmLoc);
            if (uvLoc >= 0) m_meshProg.disableAttributeArray(uvLoc);
            m_ibo.release();
            m_vbo.release();
            m_meshProg.release();
        }

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glDepthMask(GL_TRUE);
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glUseProgram(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }

    if (!m_shadersReady) {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), QColor(0x18, 0x18, 0x17));
        paintSoftwareFallback(p, mvp);
        p.end();
    }
    if (m_overlay) m_overlay->update();
}

void Viewport3DCanvas::paintSoftwareFallback(QPainter& p, const QMatrix4x4& mvp)
{
    auto project = [&](const QVector3D& pt, QPointF& out) -> bool {
        const QVector4D clip = mvp * QVector4D(pt, 1.f);
        if (clip.w() <= 0.001f) return false;
        const float nx = clip.x() / clip.w();
        const float ny = clip.y() / clip.w();
        out = QPointF((nx * 0.5f + 0.5f) * width(), (1.f - (ny * 0.5f + 0.5f)) * height());
        return true;
    };
    if (m_showGrid) {
        p.setPen(QPen(QColor(56, 56, 54), 1));
        for (int i = -10; i <= 10; ++i) {
            QPointF a, b;
            if (project(QVector3D(float(i), 0, -10), a) && project(QVector3D(float(i), 0, 10), b)) p.drawLine(a, b);
            if (project(QVector3D(-10, 0, float(i)), a) && project(QVector3D(10, 0, float(i)), b)) p.drawLine(a, b);
        }
    }
    p.setPen(QPen(QColor(185, 198, 214), 1));
    const qsizetype maxTris = std::min<qsizetype>(m_mesh.indices.size() / 3, 25'000);
    for (qsizetype t = 0; t < maxTris; ++t) {
        QPointF p0, p1, p2;
        const uint32_t i0 = m_mesh.indices[t * 3];
        const uint32_t i1 = m_mesh.indices[t * 3 + 1];
        const uint32_t i2 = m_mesh.indices[t * 3 + 2];
        if (project(m_mesh.vertices[i0], p0) && project(m_mesh.vertices[i1], p1) && project(m_mesh.vertices[i2], p2)) {
            p.drawLine(p0, p1);
            p.drawLine(p1, p2);
            p.drawLine(p2, p0);
        }
    }
}

void Viewport3DCanvas::paintOverlayHud(QPainter& p, const QMatrix4x4& view)
{
    if (m_poseMode && hasRig()) paintRig(p);

    // 1. 2D Annotations Overlay directly on top of the 3D scene!
    if (m_showAnnotations) {
        const QSizeF sz(std::max(1, width()), std::max(1, height()));
        for (const Annotation& a : m_annotations) {
            if (isEditingText() && !m_textIsNew && a.id == m_textAnn.id) continue;
            AnnotationPainter::paint(p, a, sz, 1.0, false);
            if (m_selectedIds.contains(a.id)) {
                p.save();
                p.setPen(QPen(QColor(0xd9, 0x77, 0x57, 220), 1.4, Qt::DashLine));
                p.setBrush(Qt::NoBrush);
                p.drawPolygon(AnnotationPainter::outline(a, sz));
                p.restore();
            }
        }
        if (m_draft)
            AnnotationPainter::paint(p, shapedDraft(), sz, 1.0, false);

        if (m_tool == Tool::Eraser && m_hoverPos.x() >= 0) {
            p.save();
            p.setPen(QPen(QColor(250, 249, 245, 190), 1.2));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(m_hoverPos, m_eraserSize / 2.0, m_eraserSize / 2.0);
            p.restore();
        }
    }

    // 2. Bottom-left Maya orientation triad (X red, Y green, Z blue).
    const QPointF origin(42.0, height() - 42.0);
    const float axisLen = 24.0f;
    struct Axis { QVector3D dir; QColor col; const char* label; };
    const Axis axes[3] = {
        { { 1, 0, 0 }, QColor(0xd9, 0x5c, 0x53), "X" },
        { { 0, 1, 0 }, QColor(0x63, 0xb8, 0x6d), "Y" },
        { { 0, 0, 1 }, QColor(0x52, 0x90, 0xd9), "Z" },
    };
    QFont axisFont = font();
    axisFont.setPixelSize(10);
    axisFont.setBold(true);
    p.setFont(axisFont);
    for (const Axis& a : axes) {
        const QVector3D v = view.mapVector(a.dir);
        const QPointF tip(origin.x() + v.x() * axisLen, origin.y() - v.y() * axisLen);
        p.setPen(QPen(a.col, 1.8));
        p.drawLine(origin, tip);
        const QPointF labelPt(origin.x() + v.x() * (axisLen + 10.f) - 4.f,
                              origin.y() - v.y() * (axisLen + 10.f) + 4.f);
        p.drawText(labelPt, QLatin1String(a.label));
    }

    // 3. Bottom-right Maya + Annotation legend.
    QFont hintFont = font();
    hintFont.setPixelSize(11);
    p.setFont(hintFont);
    const QString hint = m_poseMode
        ? L("Pose: drag a joint or controller  ·  Shift+Drag: twist  ·  Ctrl+Z / Ctrl+Y  ·  Alt+Drag: camera",
            "포즈: 관절·컨트롤러 드래그로 회전  ·  Shift+드래그: 비틀기  ·  Ctrl+Z / Ctrl+Y  ·  Alt+드래그: 카메라")
        : L("Alt+Drag: Maya Camera  ·  LMB: Annotate  ·  F Frame  ·  4/5/6 Shading  ·  T Texture",
            "Alt+드래그: Maya 카메라  ·  좌클릭: 2D 주석  ·  F 포커스  ·  4/5/6 쉐이딩  ·  T 텍스처");
    const QFontMetrics fm(hintFont);
    const int pillW = fm.horizontalAdvance(hint) + 20;
    const int pillH = 24;
    if (width() > pillW + 100) {
        const QRect pillRect(width() - pillW - 12, height() - pillH - 12, pillW, pillH);
        p.setPen(QPen(QColor(64, 63, 60, 180), 1));
        p.setBrush(QColor(28, 28, 26, 200));
        p.drawRoundedRect(pillRect, 6, 6);
        p.setPen(QColor(186, 184, 178));
        p.drawText(pillRect, Qt::AlignCenter, hint);
    }

    if (!m_bannerText.isEmpty()) {
        const QRect br(16, 12, std::min(width() - 32, 680), 36);
        p.setPen(QPen(m_bannerError ? QColor(217, 92, 83) : QColor(82, 81, 77), 1));
        p.setBrush(m_bannerError ? QColor(56, 28, 26, 232) : QColor(34, 34, 32, 224));
        p.drawRoundedRect(br, 6, 6);
        p.setPen(m_bannerError ? QColor(250, 210, 206) : QColor(225, 223, 217));
        p.drawText(br.adjusted(12, 0, -12, 0), Qt::AlignVCenter | Qt::TextWordWrap, m_bannerText);
    }
}

void Viewport3DCanvas::mousePressEvent(QMouseEvent* e)
{
    if (isEditingText()) finishTextEdit(true);
    setFocus(Qt::MouseFocusReason);
    m_lastPos = e->position();
    m_hoverPos = e->position();
    const bool alt = (e->modifiers() & Qt::AltModifier) != 0;

    // 1. Maya camera navigation always wins when Alt is held (or Middle-click pan).
    if (alt && e->button() == Qt::LeftButton) {
        m_nav = NavMode::Tumble;
        setCursor(Qt::ClosedHandCursor);
        e->accept();
        return;
    }
    if (e->button() == Qt::MiddleButton) {
        m_nav = NavMode::Track;
        setCursor(Qt::SizeAllCursor);
        e->accept();
        return;
    }
    if (alt && e->button() == Qt::RightButton) {
        m_nav = NavMode::Dolly;
        setCursor(Qt::SizeVerCursor);
        e->accept();
        return;
    }

    // 2. Pose mode: a plain left drag on a joint, bone or controller rotates that joint.
    if (m_poseMode && e->button() == Qt::LeftButton && !alt) {
        const QPair<int, int> hit = pickJoint(e->position());
        selectJoint(hit.first, hit.second);
        if (hit.second >= 0 && m_mesh.animator) {
            m_poseDragStart = m_mesh.animator->poseSnapshot();
            m_poseTwist = (e->modifiers() & Qt::ShiftModifier) != 0;
            m_nav = NavMode::Pose;
            setCursor(Qt::ClosedHandCursor);
        }
        e->accept();
        return;
    }

    // 3. Plain Left-click (no Alt): 2D annotation drawing / editing overlay!
    if (e->button() == Qt::LeftButton && !alt) {
        const QPointF pos = e->position();
        const QPointF n = toNorm(pos);
        switch (m_tool) {
        case Tool::Pencil:
        case Tool::Pen:
        case Tool::Highlighter:
        case Tool::Line:
        case Tool::Arrow:
        case Tool::Rect:
        case Tool::Circle: {
            emit editStarted();
            Annotation a;
            a.id = Annotation::newId();
            a.color = m_color;
            a.size = m_brushSize;
            a.opacity = m_brushOpacity;
            m_straightStroke = bool(e->modifiers() & Qt::ShiftModifier);
            m_draftStart = pos;
            m_stabInk = pos;
            if (m_tool == Tool::Pencil || m_tool == Tool::Pen || m_tool == Tool::Highlighter) {
                a.type = QStringLiteral("stroke");
                a.points = { n };
                a.penStyle = (m_tool == Tool::Highlighter) ? QStringLiteral("highlighter")
                           : (m_tool == Tool::Pen)         ? QStringLiteral("pen")
                                                           : QStringLiteral("pencil");
            } else if (m_tool == Tool::Line) {
                a.type = QStringLiteral("line");
            } else if (m_tool == Tool::Arrow) {
                a.type = QStringLiteral("arrow");
            } else if (m_tool == Tool::Rect) {
                a.type = QStringLiteral("rect");
            } else {
                a.type = QStringLiteral("circle");
            }
            a.x1 = a.x2 = n.x();
            a.y1 = a.y2 = n.y();
            m_draft = a;
            m_nav = NavMode::Draw;
            update();
            e->accept();
            return;
        }
        case Tool::Text: {
            const QString hit = hitAnnotation(pos);
            if (!hit.isEmpty()) {
                for (const Annotation& existing : m_annotations) {
                    if (existing.id == hit && existing.type == QLatin1String("text")) {
                        beginTextEdit(existing, false);
                        e->accept();
                        return;
                    }
                }
            }
            Annotation a;
            a.id = Annotation::newId();
            a.type = QStringLiteral("text");
            a.color = m_color;
            a.opacity = m_brushOpacity;
            a.fontSize = m_textSize;
            a.x = n.x();
            a.y = n.y();
            beginTextEdit(a, true);
            e->accept();
            return;
        }
        case Tool::Eraser:
            emit editStarted();
            m_nav = NavMode::Erase;
            emit eraseBegin();
            emit eraseAt(pos, m_eraserSize / 2.0);
            update();
            e->accept();
            return;
        case Tool::Select: {
            const QString hit = hitAnnotation(pos);
            if (!hit.isEmpty()) {
                if (!(e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)))
                    m_selectedIds = { hit };
                else if (m_selectedIds.contains(hit))
                    m_selectedIds.remove(hit);
                else
                    m_selectedIds.insert(hit);
                m_moveOrig.clear();
                for (const Annotation& a : m_annotations)
                    if (m_selectedIds.contains(a.id) && !a.locked) m_moveOrig.append(a);
                m_moveStart = pos;
                m_moveChanged = false;
                if (!m_moveOrig.isEmpty()) {
                    emit editStarted();
                    m_nav = NavMode::Move;
                }
            } else {
                m_selectedIds.clear();
            }
            update();
            e->accept();
            return;
        }
        default:
            break;
        }
    }
    QOpenGLWidget::mousePressEvent(e);
}

void Viewport3DCanvas::mouseMoveEvent(QMouseEvent* e)
{
    m_hoverPos = e->position();
    if (m_nav == NavMode::None) {
        if (m_tool == Tool::Eraser) update();
        QOpenGLWidget::mouseMoveEvent(e);
        return;
    }
    const QPointF pos = e->position();
    const QPointF delta = pos - m_lastPos;
    m_lastPos = pos;

    if (m_nav == NavMode::Tumble) {
        m_yaw -= float(delta.x()) * 0.42f;
        m_pitch = std::clamp(m_pitch + float(delta.y()) * 0.42f, -89.f, 89.f);
    } else if (m_nav == NavMode::Track) {
        QVector3D right, up;
        viewMatrix(nullptr, &right, &up);
        const float worldPerPixel =
            (2.f * m_distance * std::tan((effectiveFovY() * 0.5f) * kDegToRad)) / float(std::max(1, height()));
        m_pivot += (-right * float(delta.x()) + up * float(delta.y())) * worldPerPixel;
    } else if (m_nav == NavMode::Dolly) {
        const float factor = std::exp(-(float(delta.x()) + float(delta.y())) * 0.0055f);
        m_distance = std::clamp(m_distance * factor, 0.15f, 5000.f);
    } else if (m_nav == NavMode::Pose && m_mesh.animator) {
        const QVector3D jointPos = jointWorldPos(m_poseSkel, m_poseJoint);
        if (m_poseTwist) {
            // Twist about the bone: towards the first child, else the joint's own X axis.
            const SceneAnimator3D& a = *m_mesh.animator;
            const QVector<QMatrix4x4> jw = a.jointWorld(m_poseSkel, m_mesh.currentFrame);
            QVector3D axis = m_poseJoint < jw.size() ? jw[m_poseJoint].column(0).toVector3D() : QVector3D(1, 0, 0);
            for (qsizetype j = 0; j < a.skeletons[m_poseSkel].joints.size(); ++j)
                if (a.skeletons[m_poseSkel].joints[j].parent == m_poseJoint) {
                    axis = jw[j].map(QVector3D()) - jointPos;
                    break;
                }
            if (axis.lengthSquared() > 1e-12f && delta.x() != 0.0)
                rotateSelectedJoint(QQuaternion::fromAxisAndAngle(axis.normalized(), float(delta.x()) * 0.6f));
        } else {
            // Turn about the view axis by the angle the cursor swept around the joint on screen.
            bool visible = false;
            const QPointF jp = projectToWidget(jointPos, &visible);
            const QPointF a = (pos - delta) - jp;
            const QPointF b = pos - jp;
            if (visible && std::hypot(a.x(), a.y()) > 3.0 && std::hypot(b.x(), b.y()) > 3.0) {
                double deg = (std::atan2(b.y(), b.x()) - std::atan2(a.y(), a.x())) * 180.0 / 3.14159265358979323846;
                if (deg > 180.0) deg -= 360.0;
                if (deg < -180.0) deg += 360.0;
                QVector3D camPos;
                viewMatrix(&camPos);
                const QVector3D forward = (jointPos - camPos).normalized();
                if (std::abs(deg) > 1e-4 && !forward.isNull())
                    rotateSelectedJoint(QQuaternion::fromAxisAndAngle(forward, float(deg)));
            }
        }
    }
    if (m_nav == NavMode::Tumble || m_nav == NavMode::Track || m_nav == NavMode::Dolly) {
        emit userCameraChanged();
    } else if (m_nav == NavMode::Draw) {
        updateDraft(pos, e->modifiers());
    } else if (m_nav == NavMode::Erase) {
        emit eraseAt(pos, m_eraserSize / 2.0);
    } else if (m_nav == NavMode::Move) {
        const QPointF totalDelta = pos - m_moveStart;
        const QSizeF sz(std::max(1, width()), std::max(1, height()));
        if (std::hypot(totalDelta.x(), totalDelta.y()) > 1.0) m_moveChanged = true;
        for (const Annotation& orig : m_moveOrig) {
            for (Annotation& cur : m_annotations) {
                if (cur.id == orig.id) {
                    cur = orig;
                    AnnotationTransform::translate(cur, totalDelta, sz);
                    break;
                }
            }
        }
    }
    update();
    e->accept();
}

void Viewport3DCanvas::mouseReleaseEvent(QMouseEvent* e)
{
    const NavMode mode = m_nav;
    if (mode != NavMode::None) {
        m_nav = NavMode::None;
        if (mode == NavMode::Draw && m_draft) {
            updateDraft(e->position(), e->modifiers(), true);
            Annotation a = shapedDraft();
            m_draft.reset();
            const QRectF box = AnnotationPainter::boundingBox(a, QSizeF(size()));
            if (a.type == QLatin1String("stroke") || box.width() > 6 || box.height() > 6)
                emit annotationCreated(a);
        } else if (mode == NavMode::Erase) {
            emit eraseEnd();
        } else if (mode == NavMode::Pose) {
            if (m_mesh.animator && m_mesh.animator->poseSnapshot() != m_poseDragStart) {
                m_poseUndo.append(m_poseDragStart);
                if (m_poseUndo.size() > 200) m_poseUndo.removeFirst();
                m_poseRedo.clear();
                emit poseChanged();
            }
            m_poseDragStart.clear();
        } else if (mode == NavMode::Move) {
            if (m_moveChanged) {
                QVector<Annotation> changed;
                for (const Annotation& a : m_annotations)
                    if (m_selectedIds.contains(a.id)) changed.append(a);
                if (!changed.isEmpty()) emit annotationsEdited(changed);
            }
            m_moveOrig.clear();
            m_moveChanged = false;
        }
        updateToolCursor();
        update();
        e->accept();
        return;
    }
    QOpenGLWidget::mouseReleaseEvent(e);
}

void Viewport3DCanvas::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton && !(e->modifiers() & Qt::AltModifier)) {
        const QString hit = hitAnnotation(e->position());
        for (const Annotation& a : m_annotations) {
            if (a.id == hit && a.type == QLatin1String("text") && !a.locked) {
                m_nav = NavMode::None;
                beginTextEdit(a, false);
                e->accept();
                return;
            }
        }
    }
    QOpenGLWidget::mouseDoubleClickEvent(e);
}

void Viewport3DCanvas::wheelEvent(QWheelEvent* e)
{
    const float steps = float(e->angleDelta().y()) / 120.f;
    if (steps != 0.f) {
        m_distance = std::clamp(m_distance * std::pow(0.86f, steps), 0.15f, 5000.f);
        update();
        emit userCameraChanged();
    }
    e->accept();
}

void Viewport3DCanvas::keyPressEvent(QKeyEvent* e)
{
    if (isEditingText()) {
        QOpenGLWidget::keyPressEvent(e);
        return;
    }
    if (m_poseMode) {
        const bool ctrl = (e->modifiers() & Qt::ControlModifier) != 0;
        const bool shift = (e->modifiers() & Qt::ShiftModifier) != 0;
        if (ctrl && e->key() == Qt::Key_Z && !shift) {
            undoPose();
            e->accept();
            return;
        }
        if (ctrl && (e->key() == Qt::Key_Y || (e->key() == Qt::Key_Z && shift))) {
            redoPose();
            e->accept();
            return;
        }
        if (e->key() == Qt::Key_Escape && m_poseJoint >= 0) {
            selectJoint(-1, -1);
            e->accept();
            return;
        }
    }
    switch (e->key()) {
    case Qt::Key_Delete:
    case Qt::Key_Backspace:
        if (!m_selectedIds.isEmpty()) {
            const QStringList ids(m_selectedIds.begin(), m_selectedIds.end());
            m_selectedIds.clear();
            emit annotationsRemoved(ids);
            e->accept();
            return;
        }
        break;
    case Qt::Key_F:
        frameSelection();
        e->accept();
        return;
    case Qt::Key_A:
        resetCamera();
        e->accept();
        return;
    case Qt::Key_4:
        setShadingMode(ShadingMode::Wireframe);
        e->accept();
        return;
    case Qt::Key_5:
        setShadingMode(ShadingMode::Shaded);
        e->accept();
        return;
    case Qt::Key_6:
        setShadingMode(ShadingMode::ShadedWireframe);
        e->accept();
        return;
    case Qt::Key_T:
        setShowTextures(!m_showTextures);
        e->accept();
        return;
    case Qt::Key_G:
        setShowGrid(!m_showGrid);
        e->accept();
        return;
    default:
        break;
    }
    QOpenGLWidget::keyPressEvent(e);
}

bool Viewport3DCanvas::event(QEvent* e)
{
    if (e->type() == QEvent::ShortcutOverride && !isEditingText()) {
        auto* ke = static_cast<QKeyEvent*>(e);
        if (m_poseMode) {  // pose undo / redo stay in the viewport while posing
            const bool ctrl = (ke->modifiers() & Qt::ControlModifier) != 0;
            const bool shift = (ke->modifiers() & Qt::ShiftModifier) != 0;
            if ((ctrl && ke->key() == Qt::Key_Z && !shift && canUndoPose()) ||
                (ctrl && (ke->key() == Qt::Key_Y || (ke->key() == Qt::Key_Z && shift)) && canRedoPose()) ||
                (ke->key() == Qt::Key_Escape && m_poseJoint >= 0)) {
                e->accept();
                return true;
            }
        }
        if (ke->modifiers() == Qt::NoModifier) {
            switch (ke->key()) {
            case Qt::Key_F:
            case Qt::Key_A:
            case Qt::Key_4:
            case Qt::Key_5:
            case Qt::Key_6:
            case Qt::Key_T:
            case Qt::Key_G:
                e->accept();
                return true;
            case Qt::Key_Delete:
            case Qt::Key_Backspace:
                if (!m_selectedIds.isEmpty()) {
                    e->accept();
                    return true;
                }
                break;
            default:
                break;
            }
        }
    }
    return QOpenGLWidget::event(e);
}

bool Viewport3DCanvas::eventFilter(QObject* obj, QEvent* e)
{
    if (obj == m_textEdit) {
        if (e->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(e);
            if (ke->key() == Qt::Key_Escape) {
                finishTextEdit(false);
                return true;
            }
            if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) && !(ke->modifiers() & Qt::ShiftModifier)) {
                finishTextEdit(true);
                return true;
            }
            ke->accept();
        } else if (e->type() == QEvent::ShortcutOverride) {
            e->accept();
            return false;
        }
    }
    return QOpenGLWidget::eventFilter(obj, e);
}

void Viewport3DCanvas::dragEnterEvent(QDragEnterEvent* e)
{
    if (e->mimeData()->hasUrls()) {
        for (const QUrl& u : e->mimeData()->urls()) {
            if (u.isLocalFile() &&
                (Mesh3D::isSupportedExtension(u.toLocalFile()) || Mesh3D::isSupportedTextureExtension(u.toLocalFile()))) {
                e->acceptProposedAction();
                return;
            }
        }
    }
    e->ignore();
}

void Viewport3DCanvas::dropEvent(QDropEvent* e)
{
    if (!e->mimeData()->hasUrls()) return;
    for (const QUrl& u : e->mimeData()->urls()) {
        if (!u.isLocalFile()) continue;
        const QString p = u.toLocalFile();
        if (Mesh3D::isSupportedExtension(p)) {
            emit fileDropped(p);
            e->acceptProposedAction();
            return;
        }
        if (Mesh3D::isSupportedTextureExtension(p)) {
            emit textureDropped(p);
            e->acceptProposedAction();
            return;
        }
    }
}

// ============================================================================ Bone pose

namespace {

QQuaternion rotationOf(const QMatrix4x4& m)
{
    QVector3D x = m.column(0).toVector3D().normalized();
    QVector3D y = m.column(1).toVector3D().normalized();
    QVector3D z = m.column(2).toVector3D().normalized();
    const float rows[9] = { x.x(), y.x(), z.x(), x.y(), y.y(), z.y(), x.z(), y.z(), z.z() };
    return QQuaternion::fromRotationMatrix(QMatrix3x3(rows)).normalized();
}

double segmentDistance(const QPointF& p, const QPointF& a, const QPointF& b)
{
    const QPointF ab = b - a;
    const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
    double t = len2 > 1e-9 ? ((p.x() - a.x()) * ab.x() + (p.y() - a.y()) * ab.y()) / len2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    const QPointF q = a + ab * t - p;
    return std::hypot(q.x(), q.y());
}

}  // namespace

void Viewport3DCanvas::setPoseMode(bool on)
{
    if (on && !hasRig()) on = false;
    if (on == m_poseMode) return;
    m_poseMode = on;
    if (!on && m_nav == NavMode::Pose) m_nav = NavMode::None;
    if (on && m_poseJoint < 0 && m_mesh.animator && !m_mesh.animator->skeletons.isEmpty() &&
        !m_mesh.animator->skeletons.first().joints.isEmpty())
        selectJoint(0, 0);
    if (!on) updateToolCursor();
    else setCursor(Qt::ArrowCursor);
    emit poseModeChanged(on);
    update();
    if (m_overlay) m_overlay->update();
}

QString Viewport3DCanvas::selectedJointName() const
{
    if (!m_mesh.animator || m_poseSkel < 0 || m_poseSkel >= m_mesh.animator->skeletons.size()) return {};
    const auto& joints = m_mesh.animator->skeletons[m_poseSkel].joints;
    return m_poseJoint >= 0 && m_poseJoint < joints.size() ? joints[m_poseJoint].name : QString();
}

void Viewport3DCanvas::selectJoint(int skeleton, int joint)
{
    const bool valid = m_mesh.animator && skeleton >= 0 && skeleton < m_mesh.animator->skeletons.size() && joint >= 0 &&
                       joint < m_mesh.animator->skeletons[skeleton].joints.size();
    if (!valid) skeleton = joint = -1;
    if (skeleton == m_poseSkel && joint == m_poseJoint) return;
    m_poseSkel = skeleton;
    m_poseJoint = joint;
    emit poseSelectionChanged();
    update();
    if (m_overlay) m_overlay->update();
}

QPointF Viewport3DCanvas::projectToWidget(const QVector3D& world, bool* visible) const
{
    const QVector4D clip = projectionMatrix() * viewMatrix() * QVector4D(world, 1.f);
    if (visible) *visible = clip.w() > 0.001f;
    if (clip.w() <= 0.001f) return { -1e6, -1e6 };
    return { (clip.x() / clip.w() * 0.5 + 0.5) * width(), (1.0 - (clip.y() / clip.w() * 0.5 + 0.5)) * height() };
}

QVector3D Viewport3DCanvas::jointWorldPos(int skeleton, int joint) const
{
    if (!m_mesh.animator) return {};
    const QVector<QMatrix4x4> jw = m_mesh.animator->jointWorld(skeleton, m_mesh.currentFrame);
    return joint >= 0 && joint < jw.size() ? jw[joint].map(QVector3D()) : QVector3D();
}

QPointF Viewport3DCanvas::jointScreenPos(int skeleton, int joint, bool* visible) const
{
    return projectToWidget(jointWorldPos(skeleton, joint), visible);
}

QPair<int, int> Viewport3DCanvas::pickJoint(const QPointF& pt) const
{
    QPair<int, int> best{ -1, -1 };
    if (!m_mesh.animator) return best;
    const SceneAnimator3D& a = *m_mesh.animator;
    double bestDist = 1e9;
    auto offer = [&](int s, int j, double d, double limit) {
        if (d <= limit && d < bestDist) {
            bestDist = d;
            best = { s, j };
        }
    };
    for (qsizetype s = 0; s < a.skeletons.size(); ++s) {
        const QVector<QMatrix4x4> jw = a.jointWorld(int(s), m_mesh.currentFrame);
        QVector<QPointF> sp(jw.size());
        QVector<bool> vis(jw.size());
        for (qsizetype j = 0; j < jw.size(); ++j) {
            bool v = false;
            sp[j] = projectToWidget(jw[j].map(QVector3D()), &v);
            vis[j] = v;
        }
        for (qsizetype j = 0; j < jw.size(); ++j) {
            if (!vis[j]) continue;
            offer(int(s), int(j), std::hypot(sp[j].x() - pt.x(), sp[j].y() - pt.y()) - 3.0, 9.0);  // joints win ties
            const int parent = a.skeletons[s].joints[j].parent;
            if (parent >= 0 && vis[parent]) offer(int(s), parent, segmentDistance(pt, sp[parent], sp[j]), 5.0);  // a bone turns its parent
        }
    }
    for (qsizetype c = 0; c < a.controllers.size(); ++c) {
        const QVector<QVector3D> pts = a.controllerWorld(int(c), m_mesh.currentFrame);
        QVector<QPointF> sp;
        for (const QVector3D& w : pts) {
            bool v = false;
            const QPointF q = projectToWidget(w, &v);
            if (v) sp.append(q);
        }
        double d = 1e9;
        for (qsizetype i = 0; i + 1 < sp.size(); ++i) d = std::min(d, segmentDistance(pt, sp[i], sp[i + 1]));
        if (a.controllers[c].closed && sp.size() > 2) d = std::min(d, segmentDistance(pt, sp.last(), sp.first()));
        offer(a.controllers[c].skeleton, a.controllers[c].joint, d, 7.0);
    }
    return best;
}

QVector3D Viewport3DCanvas::selectedJointEuler() const
{
    if (!m_mesh.animator || m_poseJoint < 0) return {};
    return m_mesh.animator->pose(m_poseSkel, m_poseJoint).toEulerAngles();
}

void Viewport3DCanvas::setSelectedJointEuler(const QVector3D& degrees)
{
    if (!m_mesh.animator || m_poseJoint < 0) return;
    m_mesh.animator->setPose(m_poseSkel, m_poseJoint, QQuaternion::fromEulerAngles(degrees));
    applyPose();
}

void Viewport3DCanvas::rotateSelectedJoint(const QQuaternion& worldRotation)
{
    if (!m_mesh.animator || m_poseJoint < 0) return;
    SceneAnimator3D& a = *m_mesh.animator;
    const QVector<QMatrix4x4> jw = a.jointWorld(m_poseSkel, m_mesh.currentFrame);
    if (m_poseJoint >= jw.size()) return;
    // world = A * pose; turning the world frame by R about the joint: pose' = pose * qW^-1 * R * qW.
    const QQuaternion qW = rotationOf(jw[m_poseJoint]);
    a.setPose(m_poseSkel, m_poseJoint, a.pose(m_poseSkel, m_poseJoint) * qW.conjugated() * worldRotation * qW);
    applyPose();
}

void Viewport3DCanvas::beginPoseEdit()
{
    if (!m_mesh.animator) return;
    m_poseUndo.append(m_mesh.animator->poseSnapshot());
    if (m_poseUndo.size() > 200) m_poseUndo.removeFirst();
    m_poseRedo.clear();
}

void Viewport3DCanvas::resetSelectedJoint()
{
    if (!m_mesh.animator || m_poseJoint < 0) return;
    if (m_mesh.animator->pose(m_poseSkel, m_poseJoint).isIdentity()) return;
    beginPoseEdit();
    m_mesh.animator->resetPose(m_poseSkel, m_poseJoint);
    applyPose();
}

void Viewport3DCanvas::resetAllJoints()
{
    if (!m_mesh.animator || !m_mesh.animator->hasPose()) return;
    beginPoseEdit();
    m_mesh.animator->resetPose();
    applyPose();
}

bool Viewport3DCanvas::undoPose()
{
    if (!m_mesh.animator || m_poseUndo.isEmpty()) return false;
    m_poseRedo.append(m_mesh.animator->poseSnapshot());
    m_mesh.animator->restorePose(m_poseUndo.takeLast());
    applyPose();
    return true;
}

bool Viewport3DCanvas::redoPose()
{
    if (!m_mesh.animator || m_poseRedo.isEmpty()) return false;
    m_poseUndo.append(m_mesh.animator->poseSnapshot());
    m_mesh.animator->restorePose(m_poseRedo.takeLast());
    applyPose();
    return true;
}

void Viewport3DCanvas::applyPose()
{
    m_mesh.refreshPose();
    m_meshDirty = true;
    update();
    if (m_overlay) m_overlay->update();
    emit poseChanged();
}

void Viewport3DCanvas::paintRig(QPainter& p)
{
    const SceneAnimator3D& a = *m_mesh.animator;
    p.save();
    // Controllers in their Maya colours; the selected joint's controller drawn heavier.
    for (qsizetype c = 0; c < a.controllers.size(); ++c) {
        const Controller3D& ctrl = a.controllers[c];
        QPolygonF poly;
        for (const QVector3D& w : a.controllerWorld(int(c), m_mesh.currentFrame)) {
            bool v = false;
            const QPointF q = projectToWidget(w, &v);
            if (v) poly << q;
        }
        if (poly.size() < 2) continue;
        const bool sel = ctrl.skeleton == m_poseSkel && ctrl.joint == m_poseJoint;
        const QColor col = QColor::fromRgbF(std::clamp(ctrl.color.x(), 0.f, 1.f), std::clamp(ctrl.color.y(), 0.f, 1.f),
                                            std::clamp(ctrl.color.z(), 0.f, 1.f));
        p.setPen(QPen(sel ? QColor(255, 255, 255) : col, sel ? 2.6 : 1.6));
        p.setBrush(Qt::NoBrush);
        if (ctrl.closed) p.drawPolygon(poly);
        else p.drawPolyline(poly);
    }
    for (qsizetype s = 0; s < a.skeletons.size(); ++s) {
        const QVector<QMatrix4x4> jw = a.jointWorld(int(s), m_mesh.currentFrame);
        QVector<QPointF> sp(jw.size());
        QVector<bool> vis(jw.size());
        for (qsizetype j = 0; j < jw.size(); ++j) {
            bool v = false;
            sp[j] = projectToWidget(jw[j].map(QVector3D()), &v);
            vis[j] = v;
        }
        for (qsizetype j = 0; j < jw.size(); ++j) {
            const int parent = a.skeletons[s].joints[j].parent;
            if (parent < 0 || !vis[j] || !vis[parent]) continue;
            const bool sel = int(s) == m_poseSkel && parent == m_poseJoint;
            p.setPen(QPen(QColor(18, 18, 17, 200), sel ? 5.0 : 4.0, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(sp[parent], sp[j]);
            p.setPen(QPen(sel ? QColor(255, 255, 255) : QColor(0x8f, 0xb8, 0xe8), sel ? 2.6 : 1.8, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(sp[parent], sp[j]);
        }
        for (qsizetype j = 0; j < jw.size(); ++j) {
            if (!vis[j]) continue;
            const bool sel = int(s) == m_poseSkel && int(j) == m_poseJoint;
            p.setPen(QPen(QColor(18, 18, 17, 220), 1.4));
            p.setBrush(sel ? QColor(255, 255, 255) : QColor(0x52, 0x90, 0xd9));
            p.drawEllipse(sp[j], sel ? 6.0 : 4.5, sel ? 6.0 : 4.5);
        }
        if (int(s) == m_poseSkel && m_poseJoint >= 0 && m_poseJoint < jw.size() && vis[m_poseJoint]) {
            QFont f = font();
            f.setPixelSize(11);
            f.setBold(true);
            p.setFont(f);
            p.setPen(QColor(250, 249, 245));
            p.drawText(sp[m_poseJoint] + QPointF(10, -8), a.skeletons[s].joints[m_poseJoint].name);
        }
    }
    p.restore();
}

// ============================================================================ Viewport3DPanel

Viewport3DPanel::Viewport3DPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("Viewport3DPanel"));
    setAttribute(Qt::WA_StyledBackground);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("Viewport3DToolbar"));
    bar->setAttribute(Qt::WA_StyledBackground);
    bar->setFixedHeight(40);
    auto* bl = new QHBoxLayout(bar);
    bl->setContentsMargins(10, 4, 10, 4);
    bl->setSpacing(6);

    auto* back2d = new QToolButton(bar);
    back2d->setObjectName(QStringLiteral("Viewport3DBack2D"));
    back2d->setText(L("2D View", "2D 뷰"));
    back2d->setIcon(Icons::icon(QStringLiteral("film")));
    back2d->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    back2d->setCursor(Qt::PointingHandCursor);
    back2d->setToolTip(L("Switch back to 2D / Video Viewport", "2D / 비디오 뷰포트로 돌아가기"));
    connect(back2d, &QToolButton::clicked, this, &Viewport3DPanel::switchTo2DRequested);
    bl->addWidget(back2d);

    auto makeSep = [&] {
        auto* f = new QFrame(bar);
        f->setObjectName(QStringLiteral("CompareDivider"));
        f->setFixedSize(1, 20);
        return f;
    };
    bl->addWidget(makeSep());

    auto* openBtn = new QPushButton(L("Open 3D…", "3D 열기…"), bar);
    openBtn->setObjectName(QStringLiteral("Viewport3DOpenBtn"));
    openBtn->setIcon(Icons::icon(QStringLiteral("folder")));
    openBtn->setIconSize(QSize(15, 15));
    openBtn->setCursor(Qt::PointingHandCursor);
    openBtn->setFixedHeight(28);
    openBtn->setToolTip(L("Load FBX, OBJ, USD, Alembic (.abc), or STL 3D model",
                          "FBX, OBJ, USD, Alembic(.abc), STL 3D 모델 열기"));
    connect(openBtn, &QPushButton::clicked, this, &Viewport3DPanel::openModelDialog);
    bl->addWidget(openBtn);

    auto* texBtn = new QPushButton(L("Texture…", "텍스처…"), bar);
    texBtn->setObjectName(QStringLiteral("Viewport3DTextureBtn"));
    texBtn->setIcon(Icons::icon(QStringLiteral("image")));
    texBtn->setIconSize(QSize(15, 15));
    texBtn->setCursor(Qt::PointingHandCursor);
    texBtn->setFixedHeight(28);
    texBtn->setToolTip(L("Apply a diffuse texture image (PNG, JPG, WebP, BMP, TGA) to the current model",
                         "현재 모델에 디퓨즈 텍스처 이미지(PNG, JPG, WebP, BMP, TGA) 적용"));
    connect(texBtn, &QPushButton::clicked, this, &Viewport3DPanel::openTextureDialog);
    bl->addWidget(texBtn);

    m_sampleCombo = new QComboBox(bar);
    m_sampleCombo->setObjectName(QStringLiteral("Viewport3DSampleCombo"));
    m_sampleCombo->setFixedHeight(28);
    m_sampleCombo->setMinimumWidth(100);
    m_sampleCombo->addItem(L("Cube", "큐브"));
    m_sampleCombo->addItem(L("Sphere", "구"));
    m_sampleCombo->addItem(L("Torus", "토러스"));
    connect(m_sampleCombo, QOverload<int>::of(&QComboBox::activated), this, &Viewport3DPanel::loadSamplePrimitive);
    bl->addWidget(m_sampleCombo);

    bl->addWidget(makeSep());

    auto makeSeg = [&](const QString& label, const QString& tip, const char* objName) {
        auto* b = new QToolButton(bar);
        b->setObjectName(QString::fromLatin1(objName));
        b->setProperty("segment", true);
        b->setText(label);
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(tip);
        b->setFixedHeight(28);
        return b;
    };
    m_btnShaded = makeSeg(L("Shaded", "쉐이딩"), L("Smooth shaded (5)", "부드러운 쉐이딩 (5)"), "Segment");
    m_btnWireShaded = makeSeg(L("Wire+Shaded", "와이어+쉐이딩"), L("Wireframe on shaded (6)", "와이어프레임+쉐이딩 (6)"), "Segment");
    m_btnWire = makeSeg(L("Wireframe", "와이어프레임"), L("Wireframe (4)", "와이어프레임 (4)"), "Segment");
    bl->addWidget(m_btnShaded);
    bl->addWidget(m_btnWireShaded);
    bl->addWidget(m_btnWire);

    bl->addWidget(makeSep());

    m_btnTextures = makeSeg(L("Textures", "텍스처"), L("Toggle diffuse textures (T)", "디퓨즈 텍스처 표시 토글 (T)"), "Segment");
    m_btnTextures->setChecked(true);
    bl->addWidget(m_btnTextures);

    m_btnGrid = makeSeg(L("Grid", "그리드"), L("Toggle ground grid (G)", "바닥 그리드 토글 (G)"), "Segment");
    m_btnGrid->setChecked(true);
    bl->addWidget(m_btnGrid);

    auto* frameBtn = new QToolButton(bar);
    frameBtn->setObjectName(QStringLiteral("Viewport3DFrameBtn"));
    frameBtn->setText(L("Frame (F)", "포커스 (F)"));
    frameBtn->setIcon(Icons::icon(QStringLiteral("fit")));
    frameBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    frameBtn->setCursor(Qt::PointingHandCursor);
    frameBtn->setFixedHeight(28);
    bl->addWidget(frameBtn);

    auto* resetBtn = new QToolButton(bar);
    resetBtn->setObjectName(QStringLiteral("Viewport3DResetBtn"));
    resetBtn->setText(L("Reset (A)", "초기화 (A)"));
    resetBtn->setIcon(Icons::icon(QStringLiteral("refresh")));
    resetBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    resetBtn->setCursor(Qt::PointingHandCursor);
    resetBtn->setFixedHeight(28);
    bl->addWidget(resetBtn);

    bl->addWidget(makeSep());
    m_btnPose = makeSeg(L("Pose", "포즈"),
                        L("Pose the model's bones: drag a joint or controller to rotate it (models with a skeleton, e.g. sent from Maya)",
                          "모델의 본 포즈: 관절이나 컨트롤러를 드래그해 회전 (스켈레톤이 있는 모델, 예: Maya에서 보낸 USD)"),
                        "Segment");
    m_btnPose->setObjectName(QStringLiteral("Viewport3DPoseBtn"));
    m_btnPose->setProperty("segment", true);
    m_btnPose->setIcon(Icons::icon(QStringLiteral("move")));
    m_btnPose->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    bl->addWidget(m_btnPose);

    bl->addStretch(1);

    m_infoLabel = new QLabel(bar);
    m_infoLabel->setObjectName(QStringLiteral("Viewport3DInfo"));
    bl->addWidget(m_infoLabel);

    root->addWidget(bar);

    auto* body = new QHBoxLayout();
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    m_canvas = new Viewport3DCanvas(this);
    body->addWidget(m_canvas, 1);

    // Pose side panel: the selected joint's rotation as sliders, reset and pose undo.
    m_posePanel = new QFrame(this);
    m_posePanel->setObjectName(QStringLiteral("Viewport3DPosePanel"));
    m_posePanel->setAttribute(Qt::WA_StyledBackground);
    m_posePanel->setFixedWidth(232);
    auto* pl = new QVBoxLayout(m_posePanel);
    pl->setContentsMargins(12, 12, 12, 12);
    pl->setSpacing(8);
    auto* poseTitle = new QLabel(L("Bone Pose", "본 포즈"), m_posePanel);
    poseTitle->setObjectName(QStringLiteral("PanelTitle"));
    pl->addWidget(poseTitle);
    auto* poseHint = new QLabel(L("Drag a joint, bone or controller in the view. Shift+drag twists. "
                                  "The pose is kept until you reset it and is not saved with the project.",
                                  "뷰에서 관절·본·컨트롤러를 드래그하세요. Shift+드래그는 비틀기. "
                                  "포즈는 초기화할 때까지 유지되며 프로젝트에 저장되지 않습니다."),
                                m_posePanel);
    poseHint->setObjectName(QStringLiteral("Muted"));
    poseHint->setWordWrap(true);
    pl->addWidget(poseHint);
    m_poseJointLabel = new QLabel(m_posePanel);
    m_poseJointLabel->setObjectName(QStringLiteral("Viewport3DPoseJoint"));
    pl->addWidget(m_poseJointLabel);
    static const char* kAxes[3] = { "X", "Y", "Z" };
    for (int k = 0; k < 3; ++k) {
        auto* row = new QHBoxLayout();
        row->setSpacing(6);
        auto* axis = new QLabel(QLatin1String(kAxes[k]), m_posePanel);
        axis->setFixedWidth(12);
        row->addWidget(axis);
        m_poseSliders[k] = new QSlider(Qt::Horizontal, m_posePanel);
        m_poseSliders[k]->setObjectName(QStringLiteral("Viewport3DPoseSlider%1").arg(QLatin1String(kAxes[k])));
        m_poseSliders[k]->setRange(-180, 180);
        row->addWidget(m_poseSliders[k], 1);
        m_poseSpins[k] = new QDoubleSpinBox(m_posePanel);
        m_poseSpins[k]->setObjectName(QStringLiteral("Viewport3DPoseSpin%1").arg(QLatin1String(kAxes[k])));
        m_poseSpins[k]->setRange(-180.0, 180.0);
        m_poseSpins[k]->setDecimals(1);
        m_poseSpins[k]->setSuffix(QStringLiteral("°"));
        m_poseSpins[k]->setFixedWidth(72);
        m_poseSpins[k]->setKeyboardTracking(false);
        row->addWidget(m_poseSpins[k]);
        pl->addLayout(row);
    }
    auto makePoseBtn = [&](const QString& text, const QString& icon, const char* name) {
        auto* b = new QToolButton(m_posePanel);
        b->setObjectName(QString::fromLatin1(name));
        b->setText(text);
        b->setIcon(Icons::icon(icon));
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(28);
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        return b;
    };
    m_poseResetJoint = makePoseBtn(L("Reset Joint", "관절 초기화"), QStringLiteral("refresh"), "Viewport3DPoseResetJoint");
    m_poseResetAll = makePoseBtn(L("Reset All", "전체 초기화"), QStringLiteral("refresh"), "Viewport3DPoseResetAll");
    m_poseUndoBtn = makePoseBtn(L("Undo", "실행 취소"), QStringLiteral("undo"), "Viewport3DPoseUndo");
    m_poseRedoBtn = makePoseBtn(L("Redo", "다시 실행"), QStringLiteral("redo"), "Viewport3DPoseRedo");
    auto* resetRow = new QHBoxLayout();
    resetRow->setSpacing(6);
    resetRow->addWidget(m_poseResetJoint);
    resetRow->addWidget(m_poseResetAll);
    pl->addLayout(resetRow);
    auto* undoRow = new QHBoxLayout();
    undoRow->setSpacing(6);
    undoRow->addWidget(m_poseUndoBtn);
    undoRow->addWidget(m_poseRedoBtn);
    pl->addLayout(undoRow);
    pl->addStretch(1);
    m_posePanel->hide();
    body->addWidget(m_posePanel);
    root->addLayout(body, 1);

    connect(m_btnPose, &QToolButton::toggled, m_canvas, &Viewport3DCanvas::setPoseMode);
    connect(m_canvas, &Viewport3DCanvas::poseModeChanged, this, [this] { syncPoseUi(); });
    connect(m_canvas, &Viewport3DCanvas::poseSelectionChanged, this, [this] { syncPoseUi(); });
    connect(m_canvas, &Viewport3DCanvas::poseChanged, this, [this] { syncPoseUi(); });
    connect(m_canvas, &Viewport3DCanvas::meshChanged, this, [this] { syncPoseUi(); });
    auto currentEuler = [this] {
        return QVector3D(float(m_poseSpins[0]->value()), float(m_poseSpins[1]->value()), float(m_poseSpins[2]->value()));
    };
    for (int k = 0; k < 3; ++k) {
        connect(m_poseSliders[k], &QSlider::sliderPressed, m_canvas, &Viewport3DCanvas::beginPoseEdit);
        connect(m_poseSliders[k], &QSlider::valueChanged, this, [this, k, currentEuler](int v) {
            if (!m_poseSliders[k]->isSliderDown()) m_canvas->beginPoseEdit();  // keyboard / click steps
            {
                const QSignalBlocker b(m_poseSpins[k]);
                m_poseSpins[k]->setValue(v);
            }
            m_canvas->setSelectedJointEuler(currentEuler());
        });
        connect(m_poseSpins[k], &QDoubleSpinBox::valueChanged, this, [this, currentEuler] {
            m_canvas->beginPoseEdit();
            m_canvas->setSelectedJointEuler(currentEuler());
        });
    }
    connect(m_poseResetJoint, &QToolButton::clicked, m_canvas, &Viewport3DCanvas::resetSelectedJoint);
    connect(m_poseResetAll, &QToolButton::clicked, m_canvas, &Viewport3DCanvas::resetAllJoints);
    connect(m_poseUndoBtn, &QToolButton::clicked, m_canvas, &Viewport3DCanvas::undoPose);
    connect(m_poseRedoBtn, &QToolButton::clicked, m_canvas, &Viewport3DCanvas::redoPose);

    connect(m_btnShaded, &QToolButton::clicked, this, [this] { m_canvas->setShadingMode(Viewport3DCanvas::ShadingMode::Shaded); });
    connect(m_btnWireShaded, &QToolButton::clicked, this, [this] { m_canvas->setShadingMode(Viewport3DCanvas::ShadingMode::ShadedWireframe); });
    connect(m_btnWire, &QToolButton::clicked, this, [this] { m_canvas->setShadingMode(Viewport3DCanvas::ShadingMode::Wireframe); });
    connect(m_btnTextures, &QToolButton::toggled, m_canvas, &Viewport3DCanvas::setShowTextures);
    connect(m_btnGrid, &QToolButton::toggled, m_canvas, &Viewport3DCanvas::setShowGrid);
    connect(frameBtn, &QToolButton::clicked, m_canvas, &Viewport3DCanvas::frameSelection);
    connect(resetBtn, &QToolButton::clicked, m_canvas, &Viewport3DCanvas::resetCamera);
    connect(m_canvas, &Viewport3DCanvas::shadingModeChanged, this, &Viewport3DPanel::syncShadingButtons);
    connect(m_canvas, &Viewport3DCanvas::showTexturesChanged, m_btnTextures, &QToolButton::setChecked);
    connect(m_canvas, &Viewport3DCanvas::showGridChanged, m_btnGrid, &QToolButton::setChecked);
    connect(m_canvas, &Viewport3DCanvas::meshChanged, this, [this] { updateInfoLabel(); });
    connect(m_canvas, &Viewport3DCanvas::fileDropped, this, [this](const QString& path) { loadModelFile(path); });
    connect(m_canvas, &Viewport3DCanvas::textureDropped, this, [this](const QString& path) { loadTextureFile(path); });

    syncShadingButtons(m_canvas->shadingMode());
    updateInfoLabel();
    syncPoseUi();
}

void Viewport3DPanel::syncPoseUi()
{
    const bool rig = m_canvas->hasRig();
    const bool on = m_canvas->poseMode();
    {
        const QSignalBlocker b(m_btnPose);
        m_btnPose->setChecked(on);
    }
    m_btnPose->setEnabled(rig);
    m_btnPose->setVisible(rig);
    m_posePanel->setVisible(on);
    if (!on) return;
    const QString joint = m_canvas->selectedJointName();
    const bool sel = !joint.isEmpty();
    m_poseJointLabel->setText(sel ? L("Joint: %1", "관절: %1").arg(joint) : L("No joint selected", "선택한 관절 없음"));
    const QVector3D e = m_canvas->selectedJointEuler();
    for (int k = 0; k < 3; ++k) {
        const QSignalBlocker bs(m_poseSliders[k]);
        const QSignalBlocker bp(m_poseSpins[k]);
        if (!m_poseSliders[k]->isSliderDown()) m_poseSliders[k]->setValue(qRound(e[k]));
        m_poseSpins[k]->setValue(e[k]);
        m_poseSliders[k]->setEnabled(sel);
        m_poseSpins[k]->setEnabled(sel);
    }
    m_poseResetJoint->setEnabled(sel);
    m_poseResetAll->setEnabled(m_canvas->mesh().animator != nullptr);
    m_poseUndoBtn->setEnabled(m_canvas->canUndoPose());
    m_poseRedoBtn->setEnabled(m_canvas->canRedoPose());
}

void Viewport3DPanel::syncShadingButtons(Viewport3DCanvas::ShadingMode mode)
{
    m_btnShaded->setChecked(mode == Viewport3DCanvas::ShadingMode::Shaded);
    m_btnWireShaded->setChecked(mode == Viewport3DCanvas::ShadingMode::ShadedWireframe);
    m_btnWire->setChecked(mode == Viewport3DCanvas::ShadingMode::Wireframe);
}

void Viewport3DPanel::updateInfoLabel()
{
    const Mesh3D& m = m_canvas->mesh();
    if (m.isEmpty()) {
        m_infoLabel->setText(L("No 3D model loaded", "불러온 3D 모델 없음"));
        return;
    }
    QString text = QStringLiteral("%1  ·  %2  ·  %3 %4  ·  %5 %6")
                       .arg(m.name,
                            m.format,
                            QLocale().toString(m.vertexCount()),
                            L("verts", "정점"),
                            QLocale().toString(m.triangleCount()),
                            L("tris", "삼각형"));
    const int texCnt = m.textureCount();
    if (texCnt > 0)
        text += QStringLiteral("  ·  %1 %2").arg(texCnt).arg(L("tex", "텍스처"));
    if (m.isAnimated())
        text += QStringLiteral("  ·  %1 %2").arg(m.animationFrameCount()).arg(L("frames", "프레임"));
    if (m.hasRig()) {
        qsizetype joints = 0;
        for (const Skeleton3D& s : m.animator->skeletons) joints += s.joints.size();
        text += QStringLiteral("  ·  %1 %2").arg(joints).arg(L("joints", "관절"));
    }
    m_infoLabel->setText(text);
}

void Viewport3DPanel::openModelDialog()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        L("Open 3D Model", "3D 모델 열기"),
        QString(),
        Mesh3D::fileDialogFilter());
    if (!path.isEmpty()) loadModelFile(path);
}

void Viewport3DPanel::openTextureDialog()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        L("Load Diffuse Texture", "디퓨즈 텍스처 불러오기"),
        QString(),
        Mesh3D::textureDialogFilter());
    if (!path.isEmpty()) loadTextureFile(path);
}

bool Viewport3DPanel::loadModelFile(const QString& path, QString* errorOut, bool emitSignal)
{
    Mesh3D mesh;
    QString err;
    if (!Mesh3D::loadFromFile(path, mesh, &err)) {
        if (errorOut) *errorOut = err;
        m_canvas->setStatusBanner(err, true);
        return false;
    }
    m_canvas->setStatusBanner(QString(), false);
    m_canvas->setMesh(mesh, true);
    if (emitSignal) emit modelLoaded(mesh.sourcePath);
    return true;
}

bool Viewport3DPanel::loadTextureFile(const QString& path, QString* errorOut)
{
    QString err;
    if (!m_canvas->applyTextureFile(path, &err)) {
        if (errorOut) *errorOut = err;
        m_canvas->setStatusBanner(err, true);
        return false;
    }
    m_canvas->setStatusBanner(QString(), false);
    return true;
}

void Viewport3DPanel::loadSamplePrimitive(int index)
{
    if (m_sampleCombo && index >= 0 && index < m_sampleCombo->count()) {
        const QSignalBlocker b(m_sampleCombo);
        m_sampleCombo->setCurrentIndex(index);
    }
    m_canvas->setStatusBanner(QString(), false);
    if (index == 1) m_canvas->setMesh(Mesh3D::makeSampleSphere(), true);
    else if (index == 2) m_canvas->setMesh(Mesh3D::makeSampleTorus(), true);
    else m_canvas->setMesh(Mesh3D::makeSampleCube(), true);
}
