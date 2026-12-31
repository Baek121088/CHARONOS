#pragma once

#include "model/Annotation.h"
#include "model/Mesh3D.h"
#include "model/PenShaping.h"
#include "ui/Viewport.h"

#include <QColor>
#include <QMatrix4x4>
#include <QOpenGLBuffer>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QPointF>
#include <QQuaternion>
#include <QSet>
#include <QVector>
#include <QVector3D>
#include <QWidget>

#include <optional>

class QLabel;
class QToolButton;
class QComboBox;
class QPlainTextEdit;
class QSlider;
class QDoubleSpinBox;

// Interactive OpenGL 3D viewport with Autodesk Maya-identical navigation AND
// 2D annotation overlay coexistence:
//   Alt + LMB drag : Maya Tumble (Orbit)
//   Alt + MMB drag : Maya Track  (Pan)
//   Alt + RMB drag : Maya Dolly  (Zoom)
//   Mouse Wheel    : Maya Dolly  (Zoom)
//   Plain LMB drag : Active CHARONOS 2D annotation tool (Pencil/Pen/Highlighter/Line/Arrow/Rect/Circle/Text/Eraser/Select)
//   F / A          : Frame / Reset camera angle
//   4 / 5 / 6      : Wireframe / Shaded / Wireframe-on-Shaded
//   T / G          : Toggle textures / Toggle ground grid
class Viewport3DCanvas : public QOpenGLWidget, protected QOpenGLFunctions {
    Q_OBJECT
public:
    enum class ShadingMode { Shaded, ShadedWireframe, Wireframe };

    explicit Viewport3DCanvas(QWidget* parent = nullptr);
    ~Viewport3DCanvas() override;

    void setMesh(const Mesh3D& mesh, bool autoFrame = true);
    const Mesh3D& mesh() const { return m_mesh; }
    bool setAnimationFrame(int frameIndex);
    int animationFrame() const { return m_animFrame; }
    bool applyTextureFile(const QString& imagePath, QString* error = nullptr);

    void setShadingMode(ShadingMode mode);
    ShadingMode shadingMode() const { return m_shading; }

    void setShowTextures(bool on);
    bool showTextures() const { return m_showTextures; }

    void setShowGrid(bool on);
    bool showGrid() const { return m_showGrid; }

    // 2D annotation overlay synced with MainWindow's tool strip & per-frame Annotation store.
    void setTool(Tool tool);
    Tool tool() const { return m_tool; }
    void setBrush(const QColor& color, double size, double opacity);
    void setPenSettings(const PenSettings& settings) { m_pen = settings.normalized(); }
    void setTextSize(double px) { m_textSize = px; }
    void setShowAnnotations(bool on);
    bool showAnnotations() const { return m_showAnnotations; }
    void setAnnotations(const QVector<Annotation>& annotations);
    const QVector<Annotation>& annotations() const { return m_annotations; }
    bool isEditingText() const;
    void commitEdits();

    void frameSelection();
    void resetCamera();

    // Camera & render state inspection (used by UI and unit tests).
    float yawDegrees() const { return m_yaw; }
    float pitchDegrees() const { return m_pitch; }
    float distance() const { return m_distance; }
    QVector3D pivot() const { return m_pivot; }
    float fovDegrees() const { return m_fov; }

    // Vertical field of view of the orbit camera.
    float effectiveFovY() const;
    QMatrix4x4 viewMatrix(QVector3D* outCamPos = nullptr, QVector3D* outRight = nullptr, QVector3D* outUp = nullptr) const;
    QMatrix4x4 projectionMatrix() const;
    int uploadedTextureCount() const;

    void setStatusBanner(const QString& text, bool isError = false);

    // Bone pose (models with a skeleton, e.g. sent from Maya as USD): in pose mode a left drag on a
    // joint or controller rotates that joint (Shift: twist along the bone). The pose sits on top of
    // the animation, is not saved with the project, and has its own undo (Ctrl+Z / Ctrl+Y).
    bool hasRig() const { return m_mesh.hasRig(); }
    void setPoseMode(bool on);
    bool poseMode() const { return m_poseMode; }
    int selectedSkeleton() const { return m_poseSkel; }
    int selectedJoint() const { return m_poseJoint; }
    QString selectedJointName() const;
    void selectJoint(int skeleton, int joint);
    // Pick the joint (or the joint a controller drives) under a widget point; {-1, -1} if none.
    QPair<int, int> pickJoint(const QPointF& widgetPt) const;
    QPointF projectToWidget(const QVector3D& world, bool* visible = nullptr) const;
    QPointF jointScreenPos(int skeleton, int joint, bool* visible = nullptr) const;
    QVector3D jointWorldPos(int skeleton, int joint) const;
    // Pose rotation of the selected joint as X/Y/Z degrees (QQuaternion Euler angles).
    QVector3D selectedJointEuler() const;
    void setSelectedJointEuler(const QVector3D& degrees);
    void rotateSelectedJoint(const QQuaternion& worldRotation);
    void beginPoseEdit();  // records an undo step before a change
    void resetSelectedJoint();
    void resetAllJoints();
    bool undoPose();
    bool redoPose();
    bool canUndoPose() const { return !m_poseUndo.isEmpty(); }
    bool canRedoPose() const { return !m_poseRedo.isEmpty(); }

signals:
    // Emitted when the user moves the camera interactively.
    void userCameraChanged();
    void meshChanged(const Mesh3D& mesh);
    void shadingModeChanged(Viewport3DCanvas::ShadingMode mode);
    void showTexturesChanged(bool on);
    void showGridChanged(bool on);
    void fileDropped(const QString& path);
    void textureDropped(const QString& path);
    void poseModeChanged(bool on);
    void poseSelectionChanged();
    void poseChanged();

    // 2D annotation signals (same contract as Viewport).
    void editStarted();
    void annotationCreated(Annotation a);
    void annotationsEdited(QVector<Annotation> modified);
    void annotationsRemoved(QStringList ids);
    void eraseBegin();
    void eraseAt(QPointF mediaPoint, double radius);
    void eraseEnd();

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;
    void resizeEvent(QResizeEvent* e) override;

    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    bool event(QEvent* e) override;
    bool eventFilter(QObject* obj, QEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    enum class NavMode { None, Tumble, Track, Dolly, Draw, Erase, Move, Pose };

    void uploadMeshBuffers();
    void uploadMaterialTextures();
    void releaseMaterialTextures();
    void buildGridGeometry();
    void paintSoftwareFallback(QPainter& p, const QMatrix4x4& mvp);
    void paintOverlayHud(QPainter& p, const QMatrix4x4& view);

    // 2D annotation helpers (overlay coordinate space = widget size).
    QPointF toNorm(const QPointF& widgetPt) const;
    void updateDraft(const QPointF& widgetPt, Qt::KeyboardModifiers mods, bool finish = false);
    Annotation shapedDraft() const;
    QString hitAnnotation(const QPointF& widgetPt) const;
    void beginTextEdit(const Annotation& a, bool isNew);
    void positionTextEditor();
    void finishTextEdit(bool commit);
    void updateToolCursor();
    void applyPose();
    void paintRig(QPainter& p);

    Mesh3D m_mesh;
    int m_animFrame = 0;
    bool m_meshDirty = true;
    bool m_texturesDirty = true;
    ShadingMode m_shading = ShadingMode::Shaded;
    bool m_showTextures = true;
    bool m_showGrid = true;

    // 2D annotation overlay state
    Tool m_tool = Tool::Select;
    QColor m_color{ 0xe5, 0x48, 0x3e };
    double m_brushSize = 3.0;
    double m_brushOpacity = 1.0;
    double m_textSize = 36.0;
    double m_eraserSize = 22.0;
    bool m_showAnnotations = true;
    QVector<Annotation> m_annotations;
    std::optional<Annotation> m_draft;
    PenSettings m_pen;
    QPointF m_stabInk;
    QPointF m_draftStart;
    bool m_straightStroke = false;
    QSet<QString> m_selectedIds;
    QVector<Annotation> m_moveOrig;
    QPointF m_moveStart;
    bool m_moveChanged = false;
    QPointF m_hoverPos{ -1, -1 };
    QPlainTextEdit* m_textEdit = nullptr;
    Annotation m_textAnn;
    Annotation m_textOriginal;
    bool m_textIsNew = false;

    // Maya camera orbit parameters (Y-up right-handed space).
    QVector3D m_pivot{ 0.f, 0.9f, 0.f };
    float m_yaw = 45.f;
    float m_pitch = 24.f;
    float m_distance = 5.5f;
    float m_fov = 40.f;

    NavMode m_nav = NavMode::None;
    QPointF m_lastPos;

    bool m_poseMode = false;
    int m_poseSkel = -1;
    int m_poseJoint = -1;
    bool m_poseTwist = false;
    QVector<QVector<QQuaternion>> m_poseDragStart;
    QVector<QVector<QVector<QQuaternion>>> m_poseUndo;
    QVector<QVector<QVector<QQuaternion>>> m_poseRedo;

    bool m_glReady = false;
    bool m_shadersReady = false;
    QOpenGLShaderProgram m_meshProg;
    QOpenGLShaderProgram m_lineProg;
    QOpenGLBuffer m_vbo{ QOpenGLBuffer::VertexBuffer };
    QOpenGLBuffer m_ibo{ QOpenGLBuffer::IndexBuffer };
    QOpenGLBuffer m_gridVbo{ QOpenGLBuffer::VertexBuffer };
    QVector<GLuint> m_matTextures;
    int m_gridVertexCount = 0;
    int m_indexCount = 0;

    QString m_bannerText;
    bool m_bannerError = false;
    QWidget* m_overlay = nullptr;
    friend class Viewport3DOverlay;
};

// Complete 3D Viewport widget with CHARONOS dark toolbar, file/texture loaders, shading controls,
// sample primitives, Maya-style interactive canvas, and 2D annotation overlay.
class Viewport3DPanel : public QWidget {
    Q_OBJECT
public:
    explicit Viewport3DPanel(QWidget* parent = nullptr);

    Viewport3DCanvas* canvas() const { return m_canvas; }
    bool loadModelFile(const QString& path, QString* errorOut = nullptr, bool emitSignal = true);
    bool loadTextureFile(const QString& path, QString* errorOut = nullptr);
    void loadSamplePrimitive(int index);  // 0=Cube, 1=Sphere, 2=Torus

signals:
    void switchTo2DRequested();
    void modelLoaded(const QString& path);

private:
    void openModelDialog();
    void openTextureDialog();
    void updateInfoLabel();
    void syncShadingButtons(Viewport3DCanvas::ShadingMode mode);
    void syncPoseUi();

    Viewport3DCanvas* m_canvas = nullptr;
    QToolButton* m_btnShaded = nullptr;
    QToolButton* m_btnWireShaded = nullptr;
    QToolButton* m_btnWire = nullptr;
    QToolButton* m_btnTextures = nullptr;
    QToolButton* m_btnGrid = nullptr;
    QComboBox* m_sampleCombo = nullptr;
    QLabel* m_infoLabel = nullptr;
    QToolButton* m_btnPose = nullptr;
    QWidget* m_posePanel = nullptr;
    QLabel* m_poseJointLabel = nullptr;
    QSlider* m_poseSliders[3] = { nullptr, nullptr, nullptr };
    QDoubleSpinBox* m_poseSpins[3] = { nullptr, nullptr, nullptr };
    QToolButton* m_poseResetJoint = nullptr;
    QToolButton* m_poseResetAll = nullptr;
    QToolButton* m_poseUndoBtn = nullptr;
    QToolButton* m_poseRedoBtn = nullptr;
};
