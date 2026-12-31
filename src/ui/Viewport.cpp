#include "Viewport.h"
#include "GridOverlay.h"
#include "PlaybackResolution.h"

#include "Palette.h"
#include "Icons.h"
#include "Lang.h"
#include "model/AnnotationPainter.h"
#include "platform/Platform.h"

#include <QApplication>
#include <QAbstractItemDelegate>
#include <QCheckBox>
#include <QColorDialog>
#include <QDialogButtonBox>
#include <QAbstractButton>
#include <QDoubleSpinBox>
#include <QFontComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QPainterPath>
#include <QSettings>
#include <QVBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QSlider>
#include <QStyleOptionComboBox>
#include <QStyleOptionViewItem>
#include <QTimer>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QTouchEvent>
#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QTabletEvent>
#include <QTextDocument>
#include <QWheelEvent>
#include <QDebug>
#include <QMatrix4x4>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QVector3D>
#include <QVector4D>
#include <QtMath>

#include <algorithm>
#include <cmath>


// OpenGL ES 2 headers (Android) lack these desktop / ES 3 enums; the values are the same everywhere.
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_RG
#define GL_RG 0x8227
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RG8
#define GL_RG8 0x822B
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif

namespace {

// Keep Qt's native combo interaction, with an explicit arrow on its styled button.
class InspectorFontComboBox final : public QFontComboBox {
public:
    using QFontComboBox::QFontComboBox;
protected:
    void paintEvent(QPaintEvent* event) override
    {
        QFontComboBox::paintEvent(event);
        QStyleOptionComboBox option;
        initStyleOption(&option);
        const QRect button = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        QPainter painter(this);
        Icons::icon("chevron-down").paint(&painter,
            QStyle::alignedRect(layoutDirection(), Qt::AlignCenter, QSize(18, 18), button));
    }
};

// Keep Qt's font-name/sample previews, replacing only its coloured font badge.
class NeutralFontIconDelegate final : public QAbstractItemDelegate {
public:
    NeutralFontIconDelegate(QAbstractItemDelegate* preview, QObject* parent)
        : QAbstractItemDelegate(parent), m_preview(preview) {}

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        return m_preview->sizeHint(option, index);
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        constexpr int badgeSize = 16;
        QRect gutter = option.rect;
        if (option.direction == Qt::RightToLeft) gutter.setLeft(gutter.right() - badgeSize - 3);
        else gutter.setWidth(badgeSize + 4);

        painter->save();
        painter->setClipRegion(QRegion(option.rect).subtracted(QRegion(gutter)), Qt::IntersectClip);
        m_preview->paint(painter, option, index);
        painter->restore();

        painter->save();
        painter->fillRect(gutter, option.state & QStyle::State_Selected ? option.palette.highlight() : option.palette.base());
        const QRect badge = QStyle::alignedRect(option.direction, Qt::AlignLeft | Qt::AlignVCenter,
                                                QSize(badgeSize, badgeSize), option.rect);
        const QIcon::Mode mode = !(option.state & QStyle::State_Enabled) ? QIcon::Disabled :
                                option.state & QStyle::State_Selected ? QIcon::Active : QIcon::Normal;
        Icons::icon("text").paint(painter, badge, Qt::AlignCenter, mode);
        painter->restore();
    }

private:
    QAbstractItemDelegate* m_preview; // owned by the same font combo
};

const char* kVertexShader = R"(
attribute vec2 aPos;
attribute vec2 aUv;
varying vec2 vUv;
void main() {
    vUv = aUv;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

// Layer styles (fx stage 4): one pass per style, behind its picture. aUv carries canvas pixels;
// same maths as adjust::styleCoverage (model/Adjust.h): keep both in step.
const char* kStyleFragmentShader = R"(
uniform int uKind;
uniform vec4 uP;
uniform vec2 uOffset;
uniform vec4 uBox;    // centre x, y, half width, half height (canvas pixels)
uniform vec4 uColor;  // rgb, a = amount * the picture's opacity
varying vec2 vUv;
float boxDistance(vec2 p) {
    vec2 q = abs(p - uBox.xy) - uBox.zw;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0);
}
float falloff(float d, float edge, float width) {
    float t = clamp((d - edge) / width, 0.0, 1.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}
void main() {
    float d = boxDistance(vUv);
    float knock = d >= 0.0 ? 1.0 : 0.0;
    float cov = 0.0;
    if (uKind == 12) {
        cov = clamp(uP.x - d + 0.5, 0.0, 1.0);
    } else if (uKind == 13) {
        float e = uP.x * uP.y;
        cov = uP.x > 0.0 ? falloff(d, e, max(uP.x - e, 1.0)) : 0.0;
    } else if (uKind == 11) {
        float e = uP.z * uP.w;
        float b = max(uP.z - e, 1.0);
        cov = falloff(boxDistance(vUv - uOffset), e - b * 0.5, b);
    }
    gl_FragColor = vec4(uColor.rgb, uColor.a * cov * knock);
}
)";

// Video arrives as three 8-bit planes (Y', Cb, Cr) and is converted here with the frame's own
// matrix and range, so the cache holds 1.5 bytes per pixel for 4:2:0 instead of 4.
// uTint colours onion-skin frames (rgb = colour, a = strength) the way 2D animation tools do.
// 1.1: the analysis filters (same maths as analysis::apply) run per picture, with a reference
// picture (background plate / previous frame) on units 3-5, and the blend modes of timeline
// layers; Difference reads what is already drawn (uDst) from the off-screen stack.
const char* kFragmentShader = R"(
uniform sampler2D uTex0;
uniform sampler2D uTex1;
uniform sampler2D uTex2;
uniform int uLayout;
uniform int uPairRG;
uniform mat4 uYuv;
uniform float uOpacity;
uniform int uChannel;
uniform vec4 uTint;
uniform int uFilter;
uniform float uThreshold;
uniform float uSoft;
uniform int uInvert;
uniform int uLevels;
uniform float uShowOriginal;
uniform vec3 uInk;
uniform vec3 uPaper;
uniform vec3 uAccent;
uniform vec2 uTexel;
uniform sampler2D uRef0;
uniform sampler2D uRef1;
uniform sampler2D uRef2;
uniform int uRefLayout;
uniform mat4 uRefYuv;
uniform sampler2D uDst;
uniform int uBlend;
uniform vec2 uViewport;
uniform int uAdjCount;
uniform int uAdjKind[16];
uniform vec4 uAdjP[16];
uniform float uAdjAmt[16];
varying vec2 vUv;

vec3 fetchMain(vec2 uv) {
    if (uLayout == 1) {
        vec4 yuv = vec4(texture2D(uTex0, uv).r, texture2D(uTex1, uv).r, texture2D(uTex2, uv).r, 1.0);
        return clamp((uYuv * yuv).rgb, 0.0, 1.0);
    } else if (uLayout == 2) {
        vec4 pair = texture2D(uTex1, uv);  // NV12: Cb/Cr side by side in one texel
        vec4 yuv = vec4(texture2D(uTex0, uv).r, pair.r, uPairRG == 1 ? pair.g : pair.a, 1.0);
        return clamp((uYuv * yuv).rgb, 0.0, 1.0);
    }
    return texture2D(uTex0, uv).rgb;
}
vec3 fetchRef(vec2 uv) {
    if (uRefLayout == 1) {
        vec4 yuv = vec4(texture2D(uRef0, uv).r, texture2D(uRef1, uv).r, texture2D(uRef2, uv).r, 1.0);
        return clamp((uRefYuv * yuv).rgb, 0.0, 1.0);
    } else if (uRefLayout == 2) {
        vec4 pair = texture2D(uRef1, uv);
        vec4 yuv = vec4(texture2D(uRef0, uv).r, pair.r, uPairRG == 1 ? pair.g : pair.a, 1.0);
        return clamp((uRefYuv * yuv).rgb, 0.0, 1.0);
    }
    return texture2D(uRef0, uv).rgb;
}
float lumaOf(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
float diffAt(vec2 uv) {
    vec3 d = abs(fetchMain(uv) - fetchRef(uv));
    return max(d.r, max(d.g, d.b));
}
float areaDiff() {
    return (diffAt(vUv) + diffAt(vUv + vec2(uTexel.x, 0.0)) + diffAt(vUv - vec2(uTexel.x, 0.0)) +
            diffAt(vUv + vec2(0.0, uTexel.y)) + diffAt(vUv - vec2(0.0, uTexel.y))) / 5.0;
}
float lumaAt(vec2 d) { return lumaOf(fetchMain(vUv + d * uTexel)); }
// Clip adjustments (fx), top to bottom; same maths as adjust::applyStep (model/Adjust.h).
vec3 applyAdjust(vec3 c) {
    for (int i = 0; i < 16; ++i) {
        if (i >= uAdjCount) break;
        vec4 p = uAdjP[i];
        vec3 o = c;
        if (uAdjKind[i] == 1) {
            o = c * exp2(p.x);
        } else if (uAdjKind[i] == 2) {
            float k = clamp(p.y, -1.0, 1.0);
            float f = k >= 0.0 ? 1.0 / (1.0 - 0.95 * k) : 1.0 + k;
            o = (c - 0.5) * f + 0.5 + p.x;
        } else if (uAdjKind[i] == 3) {
            float y = dot(c, vec3(0.2126, 0.7152, 0.0722));
            o = y + (c - y) * (1.0 + p.x);
        } else if (uAdjKind[i] == 5) {
            o = p.z + clamp((c - p.x) / max(p.y - p.x, 0.001), 0.0, 1.0) * (p.w - p.z);
        } else if (uAdjKind[i] == 6) {
            o = pow(max(c, vec3(0.0)), vec3(1.0 / max(p.x, 0.01)));
        } else if (uAdjKind[i] == 7) {
            float a = radians(p.x);
            float cs = cos(a);
            float t = (1.0 - cs) / 3.0;
            float q = sqrt(1.0 / 3.0) * sin(a);
            o = vec3((cs + t) * c.r + (t - q) * c.g + (t + q) * c.b,
                     (t + q) * c.r + (cs + t) * c.g + (t - q) * c.b,
                     (t - q) * c.r + (t + q) * c.g + (cs + t) * c.b);
        } else if (uAdjKind[i] == 8) {
            o = c * (1.0 + p.xyz);
        } else if (uAdjKind[i] == 9) {
            o = 1.0 - c;
        } else if (uAdjKind[i] == 10) {
            o = vec3(dot(c, vec3(0.2126, 0.7152, 0.0722)));
        }
        c = clamp(mix(c, o, uAdjAmt[i]), 0.0, 1.0);
    }
    return c;
}
void main() {
    vec3 c = fetchMain(vUv);
    if (uAdjCount > 0) c = applyAdjust(c);
    if (uFilter != 0) {
        float Y = lumaOf(c);
        vec3 back = mix(uPaper, c, uShowOriginal);
        float soft = max(uSoft, 0.002);
        float lo = uThreshold - soft;
        float hi = uThreshold + soft;
        if (uFilter == 1) {
            float s = smoothstep(lo, hi, Y);
            c = mix(back, uInk, uInvert == 1 ? s : 1.0 - s);
        } else if (uFilter == 2) {
            float m = uRefLayout >= 0 ? smoothstep(lo, hi, areaDiff()) : 0.0;
            c = mix(back, uInk, m);
        } else if (uFilter == 3) {
            float a = lumaAt(vec2(-1.0, -1.0)), b = lumaAt(vec2(0.0, -1.0)), e = lumaAt(vec2(1.0, -1.0));
            float l = lumaAt(vec2(-1.0, 0.0)), r = lumaAt(vec2(1.0, 0.0));
            float f = lumaAt(vec2(-1.0, 1.0)), g = lumaAt(vec2(0.0, 1.0)), h = lumaAt(vec2(1.0, 1.0));
            float gx = (e + 2.0 * r + h) - (a + 2.0 * l + f);
            float gy = (f + 2.0 * g + h) - (a + 2.0 * b + e);
            c = mix(back, uInk, smoothstep(lo, hi, sqrt(gx * gx + gy * gy) * 0.25));
        } else if (uFilter == 4) {
            c = vec3(Y);
        } else if (uFilter == 5) {
            vec3 dark = uInvert == 1 ? uPaper : uInk;
            vec3 light = uInvert == 1 ? uInk : uPaper;
            if (uLevels >= 3) c = Y < uThreshold - 0.15 ? dark : (Y < uThreshold + 0.15 ? mix(dark, light, 0.5) : light);
            else c = Y < uThreshold ? dark : light;
        } else if (uFilter == 6) {
            float m = uRefLayout >= 0 ? smoothstep(lo, hi, areaDiff()) : 0.0;
            c = mix(vec3(Y * 0.55), uAccent, m);
        }
    }
    if (uChannel == 1) c = vec3(c.r, 0.0, 0.0);
    else if (uChannel == 2) c = vec3(0.0, c.g, 0.0);
    else if (uChannel == 3) c = vec3(0.0, 0.0, c.b);
    if (uTint.a > 0.0) {
        float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
        c = mix(c, uTint.rgb * (0.35 + 0.65 * luma), uTint.a);
    }
    if (uBlend == 4) {  // difference with what is under it
        vec3 d = texture2D(uDst, gl_FragCoord.xy / uViewport).rgb;
        gl_FragColor = vec4(mix(d, abs(c - d), uOpacity), 1.0);
    } else if (uBlend == 3) {  // multiply: GL_DST_COLOR, GL_ZERO
        gl_FragColor = vec4(mix(vec3(1.0), c, uOpacity), 1.0);
    } else if (uBlend == 2) {  // screen: GL_ONE_MINUS_DST_COLOR, GL_ONE
        gl_FragColor = vec4(c * uOpacity, 1.0);
    } else {
        gl_FragColor = vec4(c, uOpacity);  // normal / add (alpha weights)
    }
}
)";

QRectF fitInto(const QSizeF& src, const QRectF& box)
{
    if (src.isEmpty()) return box;
    const double s = std::min(box.width() / src.width(), box.height() / src.height());
    const QSizeF sz = src * s;
    return QRectF(box.center() - QPointF(sz.width() / 2, sz.height() / 2), sz);
}

double dist(const QPointF& a, const QPointF& b) { return std::hypot(a.x() - b.x(), a.y() - b.y()); }

constexpr double kHandle = 7.0;         // screen px
constexpr double kRotateOffset = 26.0;  // screen px above the box

// Item #41 (10): "+" cursor for adding a compare window (white with a dark outline).
const QCursor& plusCursor()
{
    static const QCursor cursor = [] {
        const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
        QPixmap pm(QSize(24, 24) * dpr);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        QPainterPath plus;
        plus.addRect(QRectF(10.5, 3, 3, 18));
        plus.addRect(QRectF(3, 10.5, 18, 3));
        plus = plus.simplified();
        p.setPen(QPen(QColor(0, 0, 0, 200), 2.0));
        p.setBrush(Qt::white);
        p.drawPath(plus);
        p.end();
        return QCursor(pm, 12, 12);
    }();
    return cursor;
}

// Item #41 (5): handle i of a selection outline (corners 0..3 = TL, TR, BR, BL; edge midpoints
// 4..7 = top, right, bottom, left) and the handle opposite to it.
QPointF handlePoint(const QPolygonF& box, int i)
{
    if (box.size() != 4 || i < 0 || i > 7) return {};
    return i < 4 ? box[i] : (box[i - 4] + box[(i - 3) % 4]) / 2;
}
int oppositeHandle(int i) { return i < 0 || i > 7 ? -1 : i < 4 ? (i + 2) % 4 : (i - 2) % 4 + 4; }

// Item #41 (2): colour dialog with large, easy OK / Cancel buttons. It is parented to the top-level
// window: as a child of a floating inspector it inherited "#TextOptions QPushButton { padding: 0 }"
// and its buttons shrank to the size of their text.
QColor pickColor(QWidget* owner, const QColor& initial, const QString& title)
{
    QColorDialog dlg(initial, owner ? owner->window() : nullptr);
    dlg.setObjectName("ColorPicker");
    dlg.setWindowTitle(title);
    dlg.setOption(QColorDialog::DontUseNativeDialog);
    if (auto* box = dlg.findChild<QDialogButtonBox*>())
        for (QAbstractButton* b : box->buttons()) {
            b->setMinimumSize(112, 38);
            b->setCursor(Qt::PointingHandCursor);
        }
    return dlg.exec() == QDialog::Accepted ? dlg.selectedColor() : QColor();
}

} // namespace

Viewport::Viewport(QWidget* parent)
    : QOpenGLWidget(parent)
{
    setAcceptDrops(true);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(Platform::isAndroid() ? 200 : 320, Platform::isAndroid() ? 140 : 200);
    if (Platform::isAndroid()) setAttribute(Qt::WA_AcceptTouchEvents);
    m_longPress = new QTimer(this);
    m_longPress->setSingleShot(true);
    m_longPress->setInterval(550);
    connect(m_longPress, &QTimer::timeout, this, [this] {
        // Long press = right click (context menus are how most commands are reached).
        if (m_touch != TouchMode::Single) return;
        cancelTouchAction();
        m_touch = TouchMode::None;
        QContextMenuEvent ce(QContextMenuEvent::Mouse, m_touchStart.toPoint(), mapToGlobal(m_touchStart.toPoint()));
        contextMenuEvent(&ce);
    });
}

Viewport::~Viewport()
{
    if (!m_glReady) return;  // never shown: no context, nothing to free
    makeCurrent();
    release(m_a);
    release(m_b);
    release(m_aRef);
    release(m_bRef);
    for (Tex& t : m_extra) release(t);
    for (Tex& t : m_ghostTex) release(t);
    for (QVector<LayerTex>* list : { &m_below, &m_above })
        for (LayerTex& l : *list) {
            release(l.tex);
            release(l.ref);
        }
    if (m_dstTex) glDeleteTextures(1, &m_dstTex);
    delete m_stackFbo;
    delete m_resFbo;
    m_vbo.destroy();
    doneCurrent();
}

// ================================================================== state setters

void Viewport::setMediaSize(QSize size)
{
    if (size.isValid() && size != m_media) {
        m_media = size;
        fitToView();
    }
}

void Viewport::setFrame(FrameCache::Ptr image)
{
    if (image == m_a.frame) return;
    m_a.frame = std::move(image);
    m_a.dirty = true;
    update();
}

void Viewport::setPrimaryPlacement(QSize size, QRectF rect, float opacity, BlendMode blend)
{
    if (!size.isValid() || rect.isEmpty()) {
        size = QSize();
        rect = QRectF();
    }
    if (size == m_aSize && rect == m_aRect && opacity == m_aOpacity && blend == m_aBlend) return;
    m_aSize = size;
    m_aRect = rect;
    m_aOpacity = opacity;
    m_aBlend = blend;
    positionTextEditor();
    update();
}

void Viewport::setPrimaryAdjust(const AdjustStack& adjust)
{
    if (adjust == m_aAdjust) return;
    m_aAdjust = adjust;
    update();
}

void Viewport::setCompareAdjust(const AdjustStack& adjust)
{
    if (adjust == m_bAdjust) return;
    m_bAdjust = adjust;
    update();
}

QRectF Viewport::primaryRect() const { return m_aRect.isEmpty() ? QRectF(QPointF(0, 0), QSizeF(m_media)) : m_aRect; }

QTransform Viewport::primaryToCanvas() const
{
    if (m_aRect.isEmpty() || !m_aSize.isValid()) return {};
    QTransform t;
    t.translate(m_aRect.x(), m_aRect.y());
    t.scale(m_aRect.width() / m_aSize.width(), m_aRect.height() / m_aSize.height());
    return t;
}

void Viewport::setTexFrame(Tex& t, FrameCache::Ptr frame)
{
    if (frame == t.frame) return;
    t.frame = std::move(frame);
    t.dirty = bool(t.frame);
}

void Viewport::setLayers(QVector<Layer> below, QVector<Layer> above)
{
    auto assign = [this](QVector<LayerTex>& texs, const QVector<Layer>& layers) {
        if (texs.size() > layers.size()) {
            if (m_glReady) {
                makeCurrent();
                for (qsizetype i = layers.size(); i < texs.size(); ++i) {
                    release(texs[i].tex);
                    release(texs[i].ref);
                }
                doneCurrent();
            }
            texs.resize(layers.size());
        }
        if (texs.size() < layers.size()) texs.resize(layers.size());
        for (qsizetype i = 0; i < layers.size(); ++i) {
            setTexFrame(texs[i].tex, layers[i].frame);
            setTexFrame(texs[i].ref, layers[i].reference);
            texs[i].rect = layers[i].rect;
            texs[i].opacity = layers[i].opacity;
            texs[i].blend = layers[i].blend;
            texs[i].adjust = layers[i].adjust;
        }
    };
    assign(m_below, below);
    assign(m_above, above);
    update();
}

void Viewport::setFilter(const AnalysisFilter& filter, double threshold)
{
    m_filter = filter;
    m_filterThreshold = threshold;
    update();
}

void Viewport::setFilterReference(FrameCache::Ptr a, FrameCache::Ptr b)
{
    setTexFrame(m_aRef, std::move(a));
    setTexFrame(m_bRef, std::move(b));
    update();
}

void Viewport::clearFrame()
{
    m_a.frame.reset();
    m_a.dirty = false;
    m_b.frame.reset();
    m_b.dirty = false;
    for (Tex& t : m_extra) {
        t.frame.reset();
        t.dirty = false;
    }
    m_aRef.frame.reset();
    m_bRef.frame.reset();
    // Release the per-layer GL textures before dropping the rows. Tex holds raw texture ids and
    // has no destructor, so clearing the vectors without release() would lose the ids without
    // glDeleteTextures and leak GPU memory on every project switch — a delayed out-of-memory /
    // context loss on Android after several projects.
    if (m_glReady) makeCurrent();
    for (QVector<LayerTex>* list : { &m_below, &m_above })
        for (LayerTex& l : *list) {
            release(l.tex);
            release(l.ref);
        }
    if (m_glReady) doneCurrent();
    m_below.clear();
    m_above.clear();
    for (Tex& t : m_ghostTex) {
        t.frame.reset();
        t.dirty = false;
    }
    m_ghostInfo.clear();
    update();
}

void Viewport::setCompareMode(CompareMode mode)
{
    if (mode == m_compare) return;
    m_compare = mode;
    const int side = !sideEditable(1) ? 0 : mode == CompareMode::Blend ? m_blendSide : m_side;
    if (side != m_side) {
        m_sel.clear();
        m_side = side;
        emit activeSideChanged(side);
    }
    fitToView();
}

void Viewport::setCompareExtra(int slot, FrameCache::Ptr image, QSize size, const QString& label)
{
    if (slot < 2 || slot > 3) return;
    Tex& t = m_extra[slot - 2];
    m_extraSize[slot - 2] = size;
    m_extraLabel[slot - 2] = label;
    if (image != t.frame) {
        t.frame = std::move(image);
        t.dirty = true;
    }
    update();
}

void Viewport::setCompareFrame(FrameCache::Ptr image, QSize size)
{
    m_bSize = size;
    if (image == m_b.frame) return;
    m_b.frame = std::move(image);
    m_b.dirty = true;
    update();
}

void Viewport::setCompareLabels(const QString& a, const QString& b)
{
    m_labelA = a;
    m_labelB = b;
    update();
}

void Viewport::setAnnotations(QVector<Item> items)
{
    if (m_drag == Drag::Move || m_drag == Drag::Scale || m_drag == Drag::Rotate || m_drag == Drag::Radius) return;  // don't fight an active drag
    m_layers[0] = std::move(items);
    if (isEditingShape() && m_side == 0) {
        // Keep showing the shape editor's live state; close the editor when its shape is gone.
        if (Item* i = findItem(m_shapeEditId)) i->annotation = m_shapeAnn;
        else finishShapeEdit(false);
    }
    QSet<QString> present;
    for (const Item& i : this->items()) present.insert(i.annotation.id);
    const int before = m_sel.size();
    m_sel.intersect(present);
    if (m_sel.size() != before) emit selectionChanged(m_sel.size());
    update();
}

void Viewport::setCompareAnnotations(QVector<Item> items)
{
    if (m_drag == Drag::Move || m_drag == Drag::Scale || m_drag == Drag::Rotate || m_drag == Drag::Radius) return;
    m_layers[1] = std::move(items);
    if (m_side == 1) {
        QSet<QString> present;
        for (const Item& i : m_layers[1]) present.insert(i.annotation.id);
        m_sel.intersect(present);
    }
    update();
}

void Viewport::setOnion(QVector<Ghost> notes, QVector<FrameGhost> frames)
{
    m_ghosts = std::move(notes);
    if (m_ghostTex.size() < frames.size()) m_ghostTex.resize(frames.size());
    m_ghostInfo.clear();
    m_ghostInfo.reserve(frames.size());
    for (const FrameGhost& g : frames) m_ghostInfo.append({ g.opacity, g.side, g.tint, g.tintStrength });
    for (qsizetype i = 0; i < m_ghostTex.size(); ++i) {
        FrameCache::Ptr f = i < frames.size() ? frames[i].frame : nullptr;
        // Re-uploading costs a texture transfer per ghost, so only when the picture changed.
        if (f != m_ghostTex[i].frame) {
            m_ghostTex[i].frame = f;
            m_ghostTex[i].dirty = bool(f);
        }
    }
    update();
}

void Viewport::setFlipHorizontal(bool on)
{
    if (on == m_flipH) return;
    m_flipH = on;
    positionTextEditor();
    update();
}

void Viewport::setHud(const QString& text)
{
    if (text == m_hud) return;
    m_hud = text;
    if (m_showHud) update();
}

void Viewport::setShowHud(bool on)
{
    m_showHud = on;
    update();
}

void Viewport::setPassiveTracks(QVector<Track> tracks, int frame)
{
    m_passiveTracks = std::move(tracks);
    m_passiveFrame = frame;
    update();
}

void Viewport::setTracks(QVector<Track> tracks, int frame, const QString& selectedId, int range, bool frameNumbers)
{
    if (m_drag == Drag::TrackMove) return;
    m_tracks = std::move(tracks);
    m_trackFrame = frame;
    m_selectedTrack = selectedId;
    m_trackRange = range;
    m_trackNumbers = frameNumbers;
    update();
}

void Viewport::setShowTracks(bool on) { m_showTracks = on; update(); }

void Viewport::selectAll()
{
    m_sel.clear();
    for (const Item& i : items())
        if (!i.annotation.locked) m_sel.insert(i.annotation.id);
    emit selectionChanged(m_sel.size());
    update();
}

void Viewport::clearSelection()
{
    if (m_sel.isEmpty()) return;
    m_sel.clear();
    emit selectionChanged(0);
    update();
}

void Viewport::setSelection(const QStringList& ids)
{
    m_sel = QSet<QString>(ids.begin(), ids.end());
    emit selectionChanged(m_sel.size());
    update();
}

void Viewport::setTool(Tool tool)
{
    if (isEditingText()) commitTextEdit();
    finishShapeEdit(true);
    m_tool = tool;
    m_draft.reset();
    if (tool != Tool::Select && tool != Tool::Text) clearSelection();
    setCursor(tool == Tool::Select ? Qt::ArrowCursor : tool == Tool::Text ? Qt::IBeamCursor : Qt::CrossCursor);
    update();
}

void Viewport::setBrush(const QColor& color, double size, double opacity)
{
    m_color = color;
    m_brushSize = size;
    m_brushOpacity = opacity;
    m_eraserSize = std::max(14.0, size * 4);
}

void Viewport::setVideoOpacity(double v) { m_videoOpacity = v; update(); }
void Viewport::setColorChannel(ColorChannel channel) { m_colorChannel = channel; update(); }
void Viewport::setShowAnnotations(bool on) { m_showAnnotations = on; update(); }
void Viewport::setShowGrid(bool on) { m_showGrid = on; update(); }
void Viewport::setAnalysisGrid(GridOverlay* grid) { m_analysisGrid = grid; update(); }
void Viewport::setPlaybackResolution(int height) { m_playbackResolution = std::max(0, height); update(); }

void Viewport::setPlaceholder(const QString& text) { m_placeholder = text; update(); }

void Viewport::fitToView()
{
    m_zoom = 1.0;
    m_pan = {};
    positionTextEditor();
    emit zoomChanged(displayScale());
    update();
}

void Viewport::setZoom(double displayScaleTarget)
{
    m_zoom = std::clamp(displayScaleTarget / fitScale(), 0.02, 64.0);
    m_pan = {};
    positionTextEditor();
    emit zoomChanged(displayScale());
    update();
}

// ================================================================== geometry

QSizeF Viewport::virtualSize() const
{
    const QSizeF a(m_media);
    if (m_compare == CompareMode::Grid) return { a.width() * 2, a.height() * 2 };  // 2 x 2 cells of A's size
    if (m_compare == CompareMode::SideBySide) {
        // Scale B to A's height so both fill their halves without gaps
        if (m_bSize.isValid() && m_bSize.height() > 0)
            return { a.width() + m_bSize.width() * (a.height() / m_bSize.height()), a.height() };
        return { a.width() * 2, a.height() };
    }
    if (m_compare == CompareMode::TopBottom) {
        if (m_bSize.isValid() && m_bSize.width() > 0)
            return { a.width(), a.height() + m_bSize.height() * (a.width() / m_bSize.width()) };
        return { a.width(), a.height() * 2 };
    }
    return a;
}

QRectF Viewport::compareRect() const
{
    const QSizeF a(m_media);
    if (m_compare == CompareMode::Grid)
        return fitInto(QSizeF(m_bSize.isValid() ? m_bSize : m_media), QRectF(QPointF(a.width(), 0), a));
    if (m_compare == CompareMode::SideBySide) {
        if (m_bSize.isValid() && m_bSize.height() > 0) {
            const double s = a.height() / m_bSize.height();
            const QSizeF bScaled = m_bSize * s;
            return QRectF(a.width(), 0, bScaled.width(), bScaled.height());
        }
        return QRectF(a.width(), 0, a.width(), a.height());
    }
    if (m_compare == CompareMode::TopBottom) {
        if (m_bSize.isValid() && m_bSize.width() > 0) {
            const double s = a.width() / m_bSize.width();
            const QSizeF bScaled = m_bSize * s;
            return QRectF(0, a.height(), bScaled.width(), bScaled.height());
        }
        return QRectF(0, a.height(), a.width(), a.height());
    }
    return fitInto(QSizeF(m_bSize.isValid() ? m_bSize : m_media), QRectF(QPointF(0, 0), a));
}

double Viewport::fitScale() const
{
    const QSizeF v = virtualSize();
    return std::min(width() / v.width(), height() / v.height()) * 0.97;
}

double Viewport::displayScale() const { return fitScale() * m_zoom; }

QTransform Viewport::mediaToWidget() const
{
    const QSizeF v = virtualSize();
    const double s = displayScale();
    QTransform t;
    t.translate(width() / 2.0 + m_pan.x(), height() / 2.0 + m_pan.y());
    t.scale(s, s);
    t.translate(-v.width() / 2.0, -v.height() / 2.0);
    if (m_flipH) {
        // Mirror the whole layout (image, notes, tracks) around the centre; pointer mapping
        // uses the inverse, so drawing on a mirrored view lands where it is seen.
        t.translate(v.width(), 0);
        t.scale(-1, 1);
    }
    return t;
}

QPointF Viewport::widgetToMedia(const QPointF& p) const { return mediaToWidget().inverted().map(p); }

QPointF Viewport::toNormalized(const QPointF& m) const
{
    const QSize am = annoMedia();
    return QPointF(m.x() / am.width(), m.y() / am.height());
}

QSize Viewport::layerMedia(int side) const
{
    if (side == 1) return m_bSize.isValid() ? m_bSize : m_media;
    return m_aSize.isValid() && !m_aRect.isEmpty() ? m_aSize : m_media;
}

QTransform Viewport::annoToWidget(int side) const
{
    if (side == 0) return primaryToCanvas() * mediaToWidget();
    // B is drawn fitted into its half: B pixels -> that rect -> widget
    const QRectF r = compareRect();
    const QSizeF m(layerMedia(1));
    QTransform t;
    t.translate(r.x(), r.y());
    t.scale(r.width() / m.width(), r.height() / m.height());
    return t * mediaToWidget();
}

bool Viewport::sideEditable(int side) const
{
    return side == 0 || (m_compare != CompareMode::Off && m_b.frame);
}

QRectF Viewport::layerClip(int side) const
{
    QRectF r = side == 1 ? compareRect() : primaryRect();
    if (m_compare == CompareMode::Wipe) {
        // A on the left of the wipe line, B on the right
        const double x = m_media.width() * m_wipe;
        if (side == 0) r.setRight(std::min(r.right(), x));
        else r.setLeft(std::max(r.left(), x));
    }
    return r;
}

QRectF Viewport::annotationClip(int side) const
{
    QRectF area = mediaToWidget().inverted().mapRect(QRectF(rect()));
    if (m_compare == CompareMode::Grid) {
        if (side == 1) area = area.intersected(QRectF(QPointF(m_media.width(), 0), QSizeF(m_media)));
    } else if (m_compare == CompareMode::Wipe || m_compare == CompareMode::SideBySide) {
        const double split = m_compare == CompareMode::Wipe ? m_media.width() * m_wipe : m_media.width();
        if (side == 0) area.setRight(split); else area.setLeft(split);
    } else if (m_compare == CompareMode::TopBottom) {
        if (side == 0) area.setBottom(m_media.height()); else area.setTop(m_media.height());
    }
    return area;
}

int Viewport::sideAt(const QPointF& pos) const
{
    if (!sideEditable(1)) return 0;
    if (m_compare == CompareMode::Blend) return m_blendSide;
    return annotationClip(1).contains(widgetToMedia(pos)) ? 1 : 0;
}

void Viewport::setActiveSide(int side)
{
    m_blendSide = side;
    side = sideEditable(1) ? side : 0;
    if (side == m_side) return;
    if (isEditingText()) finishTextEdit(true);
    finishShapeEdit(true);
    m_draft.reset();
    m_sel.clear();
    emit selectionChanged(0);
    m_side = side;
    emit activeSideChanged(side);
    update();
}

bool Viewport::pickSide(const QPointF& pos)
{
    const int side = sideAt(pos);
    if (side == m_side) return false;
    if (isEditingText()) finishTextEdit(true);
    finishShapeEdit(true);
    m_draft.reset();
    m_sel.clear();
    emit selectionChanged(0);
    m_side = side;
    emit activeSideChanged(side);
    update();
    return true;
}

// ================================================================== GL

void Viewport::initializeGL()
{
    initializeOpenGLFunctions();
    m_program.removeAllShaders();
    const bool vsOk = m_program.addShaderFromSourceCode(QOpenGLShader::Vertex, kVertexShader);
    // OpenGL ES (Android) needs a default float precision in fragment shaders.
    const bool fsOk = m_program.addShaderFromSourceCode(QOpenGLShader::Fragment, context()->isOpenGLES()
                                                                   ? QByteArray("precision highp float;\nprecision highp int;\n") + kFragmentShader
                                                                   : QByteArray(kFragmentShader));
    m_program.bindAttributeLocation("aPos", 0);
    m_program.bindAttributeLocation("aUv", 1);
    m_shaderReady = vsOk && fsOk && m_program.link();
    if (!m_shaderReady) qWarning().noquote() << "Viewer shader failed (falling back to QPainter):" << m_program.log();
    m_styleProgram.removeAllShaders();
    m_styleReady = m_styleProgram.addShaderFromSourceCode(QOpenGLShader::Vertex, kVertexShader)
                   && m_styleProgram.addShaderFromSourceCode(QOpenGLShader::Fragment, context()->isOpenGLES()
                                                                 ? QByteArray("precision highp float;\nprecision highp int;\n") + kStyleFragmentShader
                                                                 : QByteArray(kStyleFragmentShader));
    m_styleProgram.bindAttributeLocation("aPos", 0);
    m_styleProgram.bindAttributeLocation("aUv", 1);
    m_styleReady = m_styleReady && m_styleProgram.link();
    if (!m_styleReady) qWarning().noquote() << "Viewer style shader failed:" << m_styleProgram.log();
    if (!m_vbo.isCreated()) m_vbo.create();
    // Single-channel planes: GL_LUMINANCE works on every compatibility / ES context we can get;
    // a core profile only has GL_RED / GL_RG (with sized GL_R8 / GL_RG8 internal formats).
    const QSurfaceFormat fmt = context()->format();
    const bool core = !context()->isOpenGLES() && fmt.profile() == QSurfaceFormat::CoreProfile;
    m_planeFormat = core ? GL_RED : GL_LUMINANCE;
    m_planeInternalFormat = core ? GL_R8 : GL_LUMINANCE;
    m_pairFormat = core ? GL_RG : GL_LUMINANCE_ALPHA;
    m_pairInternalFormat = core ? GL_RG8 : GL_LUMINANCE_ALPHA;
    // A lost context (Android background/resume) invalidates every texture and FBO id. Zero the
    // ids so the next upload() regenerates them instead of binding stale ids; the frames
    // themselves are kept and re-uploaded on the next paint.
    auto resetTex = [](Tex& t) {
        t.id[0] = t.id[1] = t.id[2] = 0;
        t.size[0] = t.size[1] = t.size[2] = QSize();
        t.layout = -1;
        t.dirty = bool(t.frame);
    };
    resetTex(m_a); resetTex(m_b); resetTex(m_aRef); resetTex(m_bRef);
    for (Tex& t : m_extra) resetTex(t);
    for (Tex& t : m_ghostTex) resetTex(t);
    for (QVector<LayerTex>* list : { &m_below, &m_above })
        for (LayerTex& l : *list) { resetTex(l.tex); resetTex(l.ref); }
    m_dstTex = 0;
    m_dstSize = QSize();
    delete m_stackFbo;
    m_stackFbo = nullptr;
    delete m_resFbo;
    m_resFbo = nullptr;
    m_glReady = true;
    const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    qInfo().noquote() << QStringLiteral("Viewer: OpenGL %1.%2 (%3 / %4), %5")
                             .arg(fmt.majorVersion())
                             .arg(fmt.minorVersion())
                             .arg(vendor ? QString::fromUtf8(vendor) : QStringLiteral("unknown"))
                             .arg(renderer ? QString::fromUtf8(renderer) : QStringLiteral("unknown"))
                             .arg(m_shaderReady ? QStringLiteral("GPU Y'CbCr -> RGB") : QStringLiteral("QPainter fallback"));
}

void Viewport::resizeGL(int, int)
{
    positionTextEditor();
    emit zoomChanged(displayScale());
}

void Viewport::upload(Tex& t)
{
    t.dirty = false;
    if (!t.frame || t.frame->isNull()) return;
    const VideoFrame& f = *t.frame;
    const bool rgba = f.format() == VideoFrame::Format::RGBA;
    const bool nv12 = f.format() == VideoFrame::Format::NV12;
    // A texture's storage is reallocated only when its size or pixel layout changes.
    const int layout = rgba ? 0 : nv12 ? 2 : 1;
    for (int i = 0; i < f.planeCount(); ++i) {
        const GLenum fmt = rgba ? GL_RGBA : (nv12 && i == 1) ? m_pairFormat : m_planeFormat;
        const GLenum internalFmt = rgba ? GL_RGBA : (nv12 && i == 1) ? m_pairInternalFormat : m_planeInternalFormat;
        const QSize size(f.planeWidth(i), f.planeHeight(i));
        const uint8_t* data = f.planeData(i);
        if (!data || size.isEmpty()) continue;
        if (!t.id[i]) glGenTextures(1, &t.id[i]);
        glBindTexture(GL_TEXTURE_2D, t.id[i]);
        glPixelStorei(GL_UNPACK_ALIGNMENT, rgba ? 4 : 1);
        if (t.size[i] != size || t.layout != layout) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexImage2D(GL_TEXTURE_2D, 0, GLint(internalFmt), size.width(), size.height(), 0, fmt, GL_UNSIGNED_BYTE, data);
            t.size[i] = size;
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size.width(), size.height(), fmt, GL_UNSIGNED_BYTE, data);
        }
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    t.layout = layout;
}

void Viewport::release(Tex& t)
{
    for (GLuint& id : t.id)
        if (id) glDeleteTextures(1, &id), id = 0;
    t.size[0] = t.size[1] = t.size[2] = QSize();
    t.layout = -1;
    t.dirty = bool(t.frame);
}

void Viewport::renderScaled(Tex& t)
{
    // Downsample the decoded picture into a small RGBA framebuffer. This genuinely reduces the
    // rendered resolution (and the number of source samples), while MediaInfo, clip geometry and
    // annotations stay at native coordinates. Only heights below the source are offered by the UI.
    if (!m_shaderReady) return;
    const VideoFrame& f = *t.frame;
    const int srcH = f.height(), srcW = f.width();
    if (m_playbackResolution < 2 || srcH <= m_playbackResolution || srcW < 2) return;
    const QSize src(srcW, srcH);
    const QSize size = PlaybackResolution::outputSize(src, m_playbackResolution);
    if (size == src || size.isEmpty()) return;
    if (!m_resFbo || m_resFbo->size() != size) {
        delete m_resFbo;
        m_resFbo = new QOpenGLFramebufferObject(size, QOpenGLFramebufferObject::NoAttachment, GL_TEXTURE_2D, GL_RGBA8);
        if (!m_resFbo->isValid()) {
            delete m_resFbo;
            m_resFbo = nullptr;
            return;
        }
    }

    GLint prevFbo = 0, prevVp[4] = { 0, 0, 0, 0 };
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevVp);
    m_resFbo->bind();
    glViewport(0, 0, size.width(), size.height());
    glClearColor(0.f, 0.f, 0.f, 0.f);
    glClear(GL_COLOR_BUFFER_BIT);

    const float verts[] = {
        -1, 1, 0, 0,   -1, -1, 0, 1,   1, -1, 1, 1,
        -1, 1, 0, 0,    1, -1, 1, 1,   1,  1, 1, 0,
    };
    m_program.bind();
    m_vbo.bind();
    m_vbo.allocate(verts, sizeof verts);
    m_program.enableAttributeArray(0);
    m_program.enableAttributeArray(1);
    m_program.setAttributeBuffer(0, GL_FLOAT, 0, 2, 4 * sizeof(float));
    m_program.setAttributeBuffer(1, GL_FLOAT, 2 * sizeof(float), 2, 4 * sizeof(float));
    m_program.setUniformValue("uTex0", 0);
    m_program.setUniformValue("uTex1", 1);
    m_program.setUniformValue("uTex2", 2);
    m_program.setUniformValue("uLayout", t.layout);
    m_program.setUniformValue("uPairRG", m_pairFormat == GL_RG ? 1 : 0);
    if (t.layout != 0) {
        float m[16];
        t.frame->yuvToRgbMatrix(m);
        m_program.setUniformValue("uYuv", QMatrix4x4(m));
    }
    m_program.setUniformValue("uOpacity", 1.f);
    m_program.setUniformValue("uChannel", 0);
    m_program.setUniformValue("uTint", QVector4D(0, 0, 0, 0));
    m_program.setUniformValue("uFilter", 0);
    m_program.setUniformValue("uRefLayout", -1);
    m_program.setUniformValue("uBlend", 0);
    m_program.setUniformValue("uAdjCount", 0);
    m_program.setUniformValue("uTexel", QVector2D(1.f / float(std::max(1, srcW)), 1.f / float(std::max(1, srcH))));
    m_program.setUniformValue("uViewport", QVector2D(float(size.width()), float(size.height())));
    const int planes = t.layout == 1 ? 3 : t.layout == 2 ? 2 : 1;
    for (int i = planes - 1; i >= 0; --i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, t.id[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glDisable(GL_BLEND);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindTexture(GL_TEXTURE_2D, 0);
    m_program.disableAttributeArray(0);
    m_program.disableAttributeArray(1);
    m_vbo.release();
    m_program.release();
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
}

void Viewport::drawTexture(Tex& t, const QRectF& mediaRect, float opacity, const QRectF* clip, const QColor& tint, float tintStrength,
                           Tex* ref, BlendMode blend, bool filtered, bool vFlip)
{
    if (!m_shaderReady) return;
    if (!t.frame || t.frame->isNull()) return;
    if (t.dirty) upload(t);
    if (!t.id[0]) return;
    if (!vFlip && m_playbackResolution >= 2 && t.frame->height() > m_playbackResolution) {
        renderScaled(t);
        if (m_resFbo && m_resFbo->isValid()) {
            Tex d;
            d.id[0] = m_resFbo->texture();
            d.size[0] = m_resFbo->size();
            d.layout = 0;
            d.dirty = false;
            d.frame = t.frame;
            drawTexture(d, mediaRect, opacity, clip, tint, tintStrength, ref, blend, filtered, true);
            return;
        }
    }
    if (ref && ref->frame && !ref->frame->isNull() && ref->dirty) upload(*ref);
    const bool useRef = ref && ref->frame && !ref->frame->isNull() && ref->id[0];
    const qreal dprNow = devicePixelRatioF();
    if (blend == BlendMode::Difference) {
        // What is already drawn here becomes uDst (the stack is single-sampled off screen).
        const QSize dev(qRound(width() * dprNow), qRound(height() * dprNow));
        if (dev.isEmpty()) return;
        if (!m_dstTex) glGenTextures(1, &m_dstTex);
        glActiveTexture(GL_TEXTURE6);
        glBindTexture(GL_TEXTURE_2D, m_dstTex);
        if (m_dstSize != dev) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, dev.width(), dev.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            m_dstSize = dev;
        }
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, dev.width(), dev.height());
        glActiveTexture(GL_TEXTURE0);
    }
    const QTransform xf = mediaToWidget();
    const QRectF r = xf.mapRect(mediaRect);
    const float W = float(width()), H = float(height());
    auto nx = [&](qreal x) { return float(2.0 * x / W - 1.0); };
    auto ny = [&](qreal y) { return float(1.0 - 2.0 * y / H); };
    const float l = nx(r.left()), rt = nx(r.right()), tp = ny(r.top()), b = ny(r.bottom());
    // Mirrored view: the quad stays put, the texture runs the other way.
    const float u0 = m_flipH ? 1.f : 0.f, u1 = m_flipH ? 0.f : 1.f;
    // The downsample pass renders into an FBO whose rows run bottom-up, so its V is inverted.
    const float vTop = vFlip ? 1.f : 0.f, vBottom = vFlip ? 0.f : 1.f;
    const float verts[] = {
        l, tp, u0, vTop,     l, b, u0, vBottom,   rt, b, u1, vBottom,
        l, tp, u0, vTop,     rt, b, u1, vBottom,  rt, tp, u1, vTop,
    };

    const qreal dpr = devicePixelRatioF();
    if (clip) {
        const QRectF c = xf.mapRect(*clip);
        glEnable(GL_SCISSOR_TEST);
        glScissor(int(c.left() * dpr), int((H - c.bottom()) * dpr), int(std::ceil(c.width() * dpr)),
                  int(std::ceil(c.height() * dpr)));
    }

    m_program.bind();
    m_vbo.bind();
    m_vbo.allocate(verts, sizeof verts);
    m_program.enableAttributeArray(0);
    m_program.enableAttributeArray(1);
    m_program.setAttributeBuffer(0, GL_FLOAT, 0, 2, 4 * sizeof(float));
    m_program.setAttributeBuffer(1, GL_FLOAT, 2 * sizeof(float), 2, 4 * sizeof(float));
    m_program.setUniformValue("uTex0", 0);
    m_program.setUniformValue("uTex1", 1);
    m_program.setUniformValue("uTex2", 2);
    m_program.setUniformValue("uLayout", t.layout);
    m_program.setUniformValue("uPairRG", m_pairFormat == GL_RG ? 1 : 0);
    if (t.layout != 0) {
        float m[16];
        t.frame->yuvToRgbMatrix(m);
        m_program.setUniformValue("uYuv", QMatrix4x4(m));
    }
    m_program.setUniformValue("uOpacity", opacity);
    m_program.setUniformValue("uChannel", int(m_colorChannel));
    m_program.setUniformValue("uTint", QVector4D(float(tint.redF()), float(tint.greenF()), float(tint.blueF()),
                                                 std::clamp(tintStrength, 0.f, 1.f)));
    // Analysis filter
    const bool filter = filtered && m_filter.enabled();
    m_program.setUniformValue("uFilter", filter ? int(m_filter.mode) : 0);
    m_program.setUniformValue("uThreshold", float(m_filterThreshold));
    m_program.setUniformValue("uSoft", float(m_filter.softness));
    m_program.setUniformValue("uInvert", m_filter.invert ? 1 : 0);
    m_program.setUniformValue("uLevels", m_filter.levels);
    m_program.setUniformValue("uShowOriginal", float(m_filter.showOriginal));
    auto vec = [](const QColor& c) { return QVector3D(float(c.redF()), float(c.greenF()), float(c.blueF())); };
    m_program.setUniformValue("uInk", vec(m_filter.ink));
    m_program.setUniformValue("uPaper", vec(m_filter.paper));
    m_program.setUniformValue("uAccent", vec(m_filter.accent));
    // uTexel and pixel peeping must follow the texture actually sampled (the FBO when a reduced
    // playback resolution is active), not the native frame size.
    const QSize texSize = t.size[0].isEmpty()
        ? QSize(std::max(1, t.frame->width()), std::max(1, t.frame->height())) : t.size[0];
    m_program.setUniformValue("uTexel", QVector2D(1.f / float(texSize.width()), 1.f / float(texSize.height())));
    m_program.setUniformValue("uRef0", 3);
    m_program.setUniformValue("uRef1", 4);
    m_program.setUniformValue("uRef2", 5);
    m_program.setUniformValue("uDst", 6);
    m_program.setUniformValue("uRefLayout", filter && useRef ? ref->layout : -1);
    if (filter && useRef && ref->layout != 0) {
        float m[16];
        ref->frame->yuvToRgbMatrix(m);
        m_program.setUniformValue("uRefYuv", QMatrix4x4(m));
    }
    m_program.setUniformValue("uBlend", int(blend));
    m_program.setUniformValue("uViewport", QVector2D(float(width() * dprNow), float(height() * dprNow)));
    {
        const QVector<adjust::Slot> fx = m_drawAdjust ? adjust::shaderSlots(*m_drawAdjust) : QVector<adjust::Slot>();
        GLint kinds[adjust::kMaxSlots] = {};
        GLfloat amounts[adjust::kMaxSlots] = {};
        QVector4D params[adjust::kMaxSlots];
        for (qsizetype i = 0; i < fx.size(); ++i) {
            kinds[i] = fx[i].kind;
            amounts[i] = fx[i].amount;
            params[i] = QVector4D(fx[i].p[0], fx[i].p[1], fx[i].p[2], fx[i].p[3]);
        }
        m_program.setUniformValue("uAdjCount", int(fx.size()));
        m_program.setUniformValueArray("uAdjKind", kinds, adjust::kMaxSlots);
        m_program.setUniformValueArray("uAdjAmt", amounts, adjust::kMaxSlots, 1);
        m_program.setUniformValueArray("uAdjP", params, adjust::kMaxSlots);
    }

    // Nearest filtering once a media pixel covers more than ~1.5 screen pixels (pixel peeping).
    const bool pixelPeep = (r.width() / std::max(1, texSize.width())) * dpr > 1.5;
    const int planes = t.layout == 1 ? 3 : t.layout == 2 ? 2 : 1;
    const int refPlanes = filter && useRef ? (ref->layout == 1 ? 3 : ref->layout == 2 ? 2 : 1) : 0;
    for (int i = 0; i < refPlanes; ++i) {
        glActiveTexture(GL_TEXTURE3 + i);
        glBindTexture(GL_TEXTURE_2D, ref->id[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    if (blend == BlendMode::Difference) {
        glActiveTexture(GL_TEXTURE6);
        glBindTexture(GL_TEXTURE_2D, m_dstTex);
    }
    for (int i = planes - 1; i >= 0; --i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, t.id[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, pixelPeep ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    switch (blend) {
    case BlendMode::Difference: glDisable(GL_BLEND); break;
    case BlendMode::Add: glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE); break;
    case BlendMode::Screen: glEnable(GL_BLEND); glBlendFunc(GL_ONE_MINUS_DST_COLOR, GL_ONE); break;
    case BlendMode::Multiply: glEnable(GL_BLEND); glBlendFunc(GL_DST_COLOR, GL_ZERO); break;
    default: glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); break;
    }
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisable(GL_BLEND);
    if (clip) glDisable(GL_SCISSOR_TEST);

    m_program.disableAttributeArray(0);
    m_program.disableAttributeArray(1);
    m_vbo.release();
    m_program.release();
    for (int i = 6; i >= 0; --i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
}

void Viewport::drawFramebuffer(GLuint texture)
{
    // The off-screen stack, 1:1 over the widget (its rows run bottom-up).
    const float verts[] = {
        -1, 1, 0, 1,   -1, -1, 0, 0,   1, -1, 1, 0,
        -1, 1, 0, 1,   1, -1, 1, 0,    1, 1, 1, 1,
    };
    m_program.bind();
    m_vbo.bind();
    m_vbo.allocate(verts, sizeof verts);
    m_program.enableAttributeArray(0);
    m_program.enableAttributeArray(1);
    m_program.setAttributeBuffer(0, GL_FLOAT, 0, 2, 4 * sizeof(float));
    m_program.setAttributeBuffer(1, GL_FLOAT, 2 * sizeof(float), 2, 4 * sizeof(float));
    m_program.setUniformValue("uTex0", 0);
    m_program.setUniformValue("uLayout", 0);
    m_program.setUniformValue("uOpacity", 1.f);
    m_program.setUniformValue("uChannel", 0);
    m_program.setUniformValue("uTint", QVector4D(0, 0, 0, 0));
    m_program.setUniformValue("uFilter", 0);
    m_program.setUniformValue("uRefLayout", -1);
    m_program.setUniformValue("uBlend", 0);
    m_program.setUniformValue("uAdjCount", 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glDisable(GL_BLEND);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindTexture(GL_TEXTURE_2D, 0);
    m_program.disableAttributeArray(0);
    m_program.disableAttributeArray(1);
    m_vbo.release();
    m_program.release();
}

void Viewport::drawGhosts(int side)
{
    // Onion-skin frames, clipped to their own side. Farther frames come first so the nearest
    // neighbours end up on top, like a light table.
    const bool comparing = m_compare != CompareMode::Off;
    for (qsizetype i = m_ghostInfo.size() - 1; i >= 0; --i) {
        if (i >= m_ghostTex.size()) continue;
        const GhostInfo& g = m_ghostInfo[i];
        if (g.side != side || !m_ghostTex[i].frame || !sideEditable(g.side)) continue;
        const QRectF clip = layerClip(g.side);
        // A ghost has its own previous frame, so motion highlight would compare the wrong pictures.
        const bool plate = m_filter.mode == AnalysisFilter::Mode::MovingSilhouette;
        m_drawAdjust = g.side == 0 ? &m_aAdjust : nullptr;  // A's ghosts look like A
        drawTexture(m_ghostTex[i], g.side ? compareRect() : primaryRect(), float(g.opacity), comparing ? &clip : nullptr,
                    g.tint, float(g.tintStrength), plate ? (g.side ? &m_bRef : &m_aRef) : nullptr, BlendMode::Normal,
                    m_filter.mode != AnalysisFilter::Mode::MotionHighlight);
    }
    m_drawAdjust = nullptr;
}

void Viewport::drawVideoStack()
{
    if (!m_shaderReady) return;
    // Track order: lower tracks first, the edited picture (A) at its own track, higher ones over it.
    bool difference = m_aBlend == BlendMode::Difference;
    for (const QVector<LayerTex>* list : { &m_below, &m_above })
        for (const LayerTex& l : *list) difference = difference || (l.blend == BlendMode::Difference && l.tex.frame);
    const qreal dpr = devicePixelRatioF();
    const QSize dev(qRound(width() * dpr), qRound(height() * dpr));
    if (dev.isEmpty()) return;
    if (difference) {
        if (!m_stackFbo || m_stackFbo->size() != dev) {
            delete m_stackFbo;
            m_stackFbo = new QOpenGLFramebufferObject(dev, QOpenGLFramebufferObject::NoAttachment, GL_TEXTURE_2D, GL_RGBA8);
            if (!m_stackFbo->isValid()) {
                delete m_stackFbo;
                m_stackFbo = nullptr;
            }
        }
        if (m_stackFbo && m_stackFbo->isValid()) {
            m_stackFbo->bind();
            glViewport(0, 0, dev.width(), dev.height());
            glClearColor(Pal::viewer.redF(), Pal::viewer.greenF(), Pal::viewer.blueF(), 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
        } else {
            difference = false;
        }
    }
    const float base = float(m_videoOpacity);
    // Each picture with its own clip's adjustments (fx); m_drawAdjust is read by drawTexture.
    // Its layer styles (shadow, glow, stroke) go under it first.
    auto draw = [&](LayerTex& l) {
        if (l.tex.frame) drawStyles(l.rect, l.adjust, l.opacity * base);
        m_drawAdjust = &l.adjust;
        drawTexture(l.tex, l.rect, l.opacity * base, nullptr, QColor(), 0.f, &l.ref, l.blend);
    };
    for (LayerTex& l : m_below) draw(l);
    const float aOpacity = m_aOpacity * float(adjust::opacityFactor(m_aAdjust)) * base;
    if (m_a.frame) drawStyles(primaryRect(), m_aAdjust, aOpacity);
    m_drawAdjust = &m_aAdjust;
    drawTexture(m_a, primaryRect(), aOpacity, nullptr, QColor(), 0.f, &m_aRef, m_aBlend);
    drawGhosts(0);  // A's onion skin belongs to A's track: higher tracks still cover it
    for (LayerTex& l : m_above) draw(l);
    m_drawAdjust = nullptr;
    if (difference) {
        glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
        glViewport(0, 0, dev.width(), dev.height());
        drawFramebuffer(m_stackFbo->texture());
    }
}

void Viewport::drawStyles(const QRectF& rect, const AdjustStack& stack, float opacity)
{
    if (!m_styleReady || rect.isEmpty() || opacity <= 0.f || !adjust::hasStyles(stack)) return;
    // Only on the canvas, like an exported frame.
    const QRectF canvas(QPointF(0, 0), QSizeF(m_media));
    const QTransform xf = mediaToWidget();
    const float W = float(width()), H = float(height());
    auto nx = [&](qreal x) { return float(2.0 * x / W - 1.0); };
    auto ny = [&](qreal y) { return float(1.0 - 2.0 * y / H); };
    m_styleProgram.bind();
    m_vbo.bind();
    m_styleProgram.enableAttributeArray(0);
    m_styleProgram.enableAttributeArray(1);
    m_styleProgram.setUniformValue("uBox", QVector4D(float(rect.center().x()), float(rect.center().y()),
                                                     float(rect.width() / 2), float(rect.height() / 2)));
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (const Adjustment& a : adjust::styles(stack)) {
        const QRectF area = adjust::styleBounds(a, rect) & canvas;
        if (area.isEmpty()) continue;
        const QRectF r = xf.mapRect(area);
        const float l = nx(r.left()), rt = nx(r.right()), tp = ny(r.top()), b = ny(r.bottom());
        const float u0 = float(area.left()), u1 = float(area.right()), v0 = float(area.top()), v1 = float(area.bottom());
        const float verts[] = {
            l, tp, u0, v0,   l, b, u0, v1,   rt, b, u1, v1,
            l, tp, u0, v0,   rt, b, u1, v1,  rt, tp, u1, v0,
        };
        m_vbo.allocate(verts, sizeof verts);
        m_styleProgram.setAttributeBuffer(0, GL_FLOAT, 0, 2, 4 * sizeof(float));
        m_styleProgram.setAttributeBuffer(1, GL_FLOAT, 2 * sizeof(float), 2, 4 * sizeof(float));
        const QPointF off = adjust::shadowOffset(a);
        const QColor c = a.color.isValid() ? a.color : QColor(0, 0, 0);
        m_styleProgram.setUniformValue("uKind", int(a.kind));
        m_styleProgram.setUniformValue("uP", QVector4D(float(a.p[0]), float(a.p[1]), float(a.p[2]), float(a.p[3])));
        m_styleProgram.setUniformValue("uOffset", QVector2D(float(off.x()), float(off.y())));
        m_styleProgram.setUniformValue("uColor", QVector4D(float(c.redF()), float(c.greenF()), float(c.blueF()),
                                                           float(std::clamp(a.amount, 0.0, 1.0)) * std::clamp(opacity, 0.f, 1.f)));
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    glDisable(GL_BLEND);
    m_styleProgram.disableAttributeArray(0);
    m_styleProgram.disableAttributeArray(1);
    m_vbo.release();
    m_styleProgram.release();
}

// ================================================================== painting

// The viewer's GL surface has no multisampling (see main.cpp), and without it QPainter's GL
// engine ignores the Antialiasing hint for paths and polygons, so annotations came out jagged.
// When anti-aliasing is on, the annotations are rendered by the raster engine (true coverage AA,
// identical to exported frames) into an image covering only their on-screen bounds, at device
// resolution, and that image is composited over the picture 1:1.
void Viewport::paintAnnotationsSmooth(QPainter& p)
{
    const bool drawing = m_draft.has_value();
    const QString editing = m_textEdit && m_textEdit->isVisible() ? m_textAnn.id : QString();
    const int draftSide = m_compare != CompareMode::Off ? 0 : m_side;

    // On-screen bounds of everything that will be drawn (outline + pen width + arrow heads).
    QRectF bounds;
    auto include = [&](const Annotation& a, const QSizeF& lm, const QTransform& t) {
        const double scale = std::sqrt(std::abs(t.determinant()));
        const double reach = (a.size * (a.penStyle == QLatin1String("highlighter") ? 2.0 : 1.0) * 1.5 +
                              15.0 * a.scale + a.size * 1.2) * std::max(1.0, std::max(a.stretchX, a.stretchY));
        const double pad = reach * scale + 3.0;
        bounds |= t.mapRect(AnnotationPainter::outline(a, lm).boundingRect()).adjusted(-pad, -pad, pad, pad);
    };
    for (int side = 0; side < 2; ++side) {
        if (!sideEditable(side)) continue;
        const QSizeF lm(layerMedia(side));
        const QTransform t = annoToWidget(side);
        for (const Ghost& g : m_ghosts)
            if (g.side == side) include(g.annotation, lm, t);
        for (const Item& item : m_layers[side])
            if (item.annotation.id != editing) include(item.annotation, lm, t);
        if (m_draft && side == draftSide) include(*m_draft, lm, t);
    }
    bounds &= QRectF(rect());
    if (bounds.isEmpty()) return;

    // Snap to whole device pixels so the overlay maps 1:1 (no resampling blur).
    const qreal dpr = devicePixelRatioF();
    const QRect dev = QRectF(bounds.topLeft() * dpr, bounds.size() * dpr).toAlignedRect();
    if (dev.isEmpty()) return;
    const QRectF target(QPointF(dev.topLeft()) / dpr, QSizeF(dev.size()) / dpr);

    if (m_annoOverlay.size() != dev.size()) m_annoOverlay = QImage(dev.size(), QImage::Format_ARGB32_Premultiplied);
    m_annoOverlay.setDevicePixelRatio(dpr);
    m_annoOverlay.fill(Qt::transparent);  // buffer is reused while the bounds keep their size
    {
        QPainter ip(&m_annoOverlay);
        ip.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
        const QTransform shift = QTransform::fromTranslate(-target.left(), -target.top());
        for (int side = 0; side < 2; ++side) {
            if (!sideEditable(side)) continue;
            const QSizeF lm(layerMedia(side));
            ip.setWorldTransform(annoToWidget(side) * shift);
            for (const Ghost& g : m_ghosts)
                if (g.side == side) AnnotationPainter::paint(ip, g.annotation, lm, g.opacity, false, g.tint);
            for (const Item& item : m_layers[side])
                if (item.annotation.id != editing)
                    AnnotationPainter::paint(ip, item.annotation, lm, 1.0, drawing && side == m_side && item.inherited);
            if (m_draft && side == draftSide) AnnotationPainter::paint(ip, shapedDraft(), lm, 1.0, false);
        }
    }
    p.save();
    p.resetTransform();
    p.setRenderHint(QPainter::SmoothPixmapTransform, false);
    p.drawImage(target.topLeft(), m_annoOverlay);
    p.restore();
}

void Viewport::paintGL()
{
    const QTransform xf = mediaToWidget();
    const QSizeF msize(m_media);
    const QRectF mediaRect(QPointF(0, 0), msize);
    const bool comparing = m_compare != CompareMode::Off;
    const double s = displayScale();

    QPainter p(this);
    if (m_shaderReady) {
        p.beginNativePainting();
        const qreal dpr = devicePixelRatioF();
        glViewport(0, 0, std::max(1, qRound(width() * dpr)), std::max(1, qRound(height() * dpr)));
        glClearColor(Pal::viewer.redF(), Pal::viewer.greenF(), Pal::viewer.blueF(), 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        drawVideoStack();
        if (comparing && m_b.frame) {
            const QRectF br = compareRect();
            m_drawAdjust = &m_bAdjust;
            if (m_compare == CompareMode::Wipe) {
                const QRectF clip(QPointF(msize.width() * m_wipe, 0), QPointF(msize.width(), msize.height()));
                drawTexture(m_b, br, float(m_videoOpacity), &clip, QColor(), 0.f, &m_bRef);
            } else {
                drawTexture(m_b, br, m_compare == CompareMode::Blend ? 0.5f : float(m_videoOpacity), nullptr, QColor(), 0.f, &m_bRef);
            }
            m_drawAdjust = nullptr;
        }
        if (comparing && m_compare == CompareMode::Grid)
            for (int i = 0; i < 2; ++i)
                if (m_extra[i].frame) {
                    const QSizeF cell(m_media);
                    const QRectF r = fitInto(QSizeF(m_extraSize[i].isValid() ? m_extraSize[i] : m_media),
                                             QRectF(QPointF(i == 0 ? 0 : cell.width(), cell.height()), cell));
                    drawTexture(m_extra[i], r, float(m_videoOpacity), nullptr, QColor(), 0.f, nullptr);
                }
        drawGhosts(1);
        p.endNativePainting();
    } else {
        // Software fallback when an old/broken GPU driver cannot compile GLSL shaders.
        p.fillRect(rect(), Pal::viewer);
        if (m_a.frame && !m_a.frame->isNull()) {
            QImage img = m_a.frame->toImage();
            if (m_flipH) img = img.mirrored(true, false);
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawImage(xf.mapRect(primaryRect()), img);
        }
    }

    p.setRenderHint(QPainter::Antialiasing, true);
    p.setTransform(xf);

    if (!m_a.frame && !m_placeholder.isEmpty()) {
        p.resetTransform();
        p.setPen(Pal::textFaint);
        QFont f = font();
        f.setPixelSize(13);
        p.setFont(f);
        p.drawText(rect(), Qt::AlignCenter, m_placeholder);
        return;
    }

    if (m_analysisGrid && m_a.frame) {
        p.save();
        p.resetTransform();
        const QRectF videoRect = xf.mapRect(mediaRect);
        m_analysisGrid->paint(p, videoRect);
        p.restore();
        p.setTransform(xf);
    }

    if (m_showGrid) {
      for (int side = 0; side < 2; ++side) {
        if (!sideEditable(side)) continue;
        p.save();
        if (comparing) p.setClipRect(layerClip(side));
        p.setTransform(annoToWidget(side));
        const QSizeF msize(layerMedia(side));
        QPen grid(QColor(255, 255, 255, 34), 0);
        grid.setCosmetic(true);
        p.setPen(grid);
        for (int i = 1; i < 12; ++i) {
            p.drawLine(QPointF(msize.width() * i / 12.0, 0), QPointF(msize.width() * i / 12.0, msize.height()));
            p.drawLine(QPointF(0, msize.height() * i / 12.0), QPointF(msize.width(), msize.height() * i / 12.0));
        }
        QPen thirds(QColor(255, 255, 255, 80), 0);
        thirds.setCosmetic(true);
        p.setPen(thirds);
        for (int i = 1; i < 3; ++i) {
            p.drawLine(QPointF(msize.width() * i / 3.0, 0), QPointF(msize.width() * i / 3.0, msize.height()));
            p.drawLine(QPointF(0, msize.height() * i / 3.0), QPointF(msize.width(), msize.height() * i / 3.0));
        }
        p.restore();
      }
    }

    if (m_showAnnotations && AnnotationPainter::antialiasing()) {
        paintAnnotationsSmooth(p);
        p.setTransform(xf);
    } else if (m_showAnnotations) {
        // Anti-aliasing off: the GL paint engine draws directly (no multisampling, hard edges).
        const bool drawing = m_draft.has_value();
        const QString editing = m_textEdit && m_textEdit->isVisible() ? m_textAnn.id : QString();
        for (int side = 0; side < 2; ++side) {
            if (!sideEditable(side)) continue;
            const QSizeF lm(layerMedia(side));
            p.save();
            // Compare mode: annotations on a single canvas, no A/B boundary — draw across the
            // entire viewer without clipping.
            p.setTransform(annoToWidget(side));
            for (const Ghost& g : m_ghosts)
                if (g.side == side) AnnotationPainter::paint(p, g.annotation, lm, g.opacity, false, g.tint);
            for (const Item& item : m_layers[side])
                if (item.annotation.id != editing)
                    AnnotationPainter::paint(p, item.annotation, lm, 1.0, drawing && side == m_side && item.inherited);
            if (m_draft && side == (m_compare != CompareMode::Off ? 0 : m_side)) AnnotationPainter::paint(p, shapedDraft(), lm, 1.0, false);
            p.restore();
        }
        p.setTransform(xf);
    }

    if (m_showTracks) {
        // active side's tracks on top; the other side's are drawn too but can't be picked
        for (int pass = 0; pass < 2; ++pass) {
            const int side = pass == 0 ? 1 - m_side : m_side;
            const QVector<Track>& tracks = pass == 0 ? m_passiveTracks : m_tracks;
            if (tracks.isEmpty() || !sideEditable(side)) continue;
            const QTransform lx = annoToWidget(side);
            TrackPainter::Style st;
            st.range = m_trackRange;
            st.frameNumbers = m_trackNumbers;
            st.unit = 1.0 / lx.m11();  // one screen pixel in that layer's pixels
            st.selectedId = pass == 1 ? m_selectedTrack : QString();
            p.save();
            if (comparing) p.setClipRect(layerClip(side));
            p.setTransform(lx);
            TrackPainter::paint(p, tracks, pass == 0 ? m_passiveFrame : m_trackFrame, QSizeF(layerMedia(side)), st);
            p.restore();
        }
        p.setTransform(xf);
    }

    // selection gizmo
    p.resetTransform();
    const Gizmo g = gizmo();
    if (g.valid && m_showAnnotations) {
        const QTransform ax = annoXf();
        const QPolygonF box = ax.map(g.box);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 120), 3));
        p.drawPolygon(box);
        QPen dash(Pal::textStrong, 1, Qt::DashLine);
        dash.setDashPattern({ 4, 3 });
        p.setPen(dash);
        p.drawPolygon(box);
        if (m_sel.size() > 1)
            for (const Item& i : items())
                if (m_sel.contains(i.annotation.id)) {
                    p.setPen(QPen(QColor(255, 255, 255, 90), 1, Qt::DotLine));
                    p.drawPolygon(ax.map(AnnotationPainter::outline(i.annotation, QSizeF(annoMedia()))));
                }
        const QPointF top = (box[0] + box[1]) / 2;
        const QPointF rot = ax.map(g.rotateHandle);
        p.setPen(QPen(Pal::textStrong, 1));
        p.drawLine(top, rot);
        p.setBrush(Pal::panel);
        p.drawEllipse(rot, 5, 5);
        for (const QPointF& c : box) p.drawRect(QRectF(c.x() - 4, c.y() - 4, 8, 8));
        for (int i = 0; i < 4; ++i) {
            const QPointF c = (box[i] + box[(i+1)%4]) / 2;
            p.drawRect(QRectF(c.x()-4, c.y()-4, 8, 8));
        }
        // Item #41 (4): corner-radius handle just inside the first corner (white like the others).
        if (QPointF rh; radiusHandle(g, &rh)) {
            const QPointF c = ax.map(rh);
            p.setPen(QPen(QColor(0, 0, 0, 160), 1));
            p.setBrush(Pal::textStrong);
            p.drawEllipse(c, 4.5, 4.5);
        }
    }
    if (isEditingShape()) QTimer::singleShot(0, this, &Viewport::positionShapeOptions);
    if (m_drag == Drag::Marquee) {
        const QRectF r = annoXf().mapRect(m_marquee);
        p.setPen(QPen(QColor(255, 255, 255, 170), 1, Qt::DashLine));
        p.setBrush(QColor(255, 255, 255, 18));
        p.drawRect(r);
    }

    if (comparing) {
        QFont f = font();
        f.setPixelSize(11);
        p.setFont(f);
        auto label = [&](const QRectF& mediaBox, const QString& tag, const QString& name, bool right, bool active) {
            const QRectF w = xf.mapRect(mediaBox);
            const QString text = tag + QStringLiteral("  ") + name;
            const QFontMetrics fm(f);
            const int tw = fm.horizontalAdvance(text) + 14;
            const QRectF pill(right ? w.right() - tw - 8 : w.left() + 8, w.top() + 8, tw, 20);
            p.setPen(active ? QPen(QColor(217, 119, 87), 1.2) : QPen(Qt::NoPen));
            p.setBrush(QColor(20, 20, 19, 190));
            p.drawRoundedRect(pill, 6, 6);
            p.setPen(Pal::text);
            p.drawText(pill, Qt::AlignCenter, text);
        };
        if (m_compare == CompareMode::Wipe) {
            const double x = xf.map(QPointF(msize.width() * m_wipe, 0)).x();
            const QRectF w = xf.mapRect(mediaRect);
            p.setPen(QPen(QColor(0, 0, 0, 120), 3));
            p.drawLine(QPointF(x, w.top()), QPointF(x, w.bottom()));
            p.setPen(QPen(QColor(255, 255, 255, 220), 1));
            p.drawLine(QPointF(x, w.top()), QPointF(x, w.bottom()));
            p.setBrush(Pal::text);
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(x, w.center().y()), 5, 5);
            label(mediaRect, "A", m_labelA, false, m_b.frame && m_side == 0);
            label(mediaRect, "B", m_labelB, true, m_side == 1);
        } else {
            label(mediaRect, "A", m_labelA, false, m_b.frame && m_side == 0);
            label(compareRect(), m_compare == CompareMode::Blend ? "B 50%" : "B", m_labelB, m_compare == CompareMode::Blend, m_side == 1);
            if (m_compare == CompareMode::Grid)
                for (int i = 0; i < 2; ++i)
                    if (m_extra[i].frame)
                        label(QRectF(QPointF(i == 0 ? 0 : msize.width(), msize.height()), msize), i == 0 ? "C" : "D", m_extraLabel[i], false, false);
        }
        // Item #41 (9)(10): empty panes offer a "+" to pick / open a video for them.
        p.save();
        p.resetTransform();
        for (int slot = 0; slot < 4; ++slot) {
            if (!compareSlotEmpty(slot)) continue;
            const QRectF cell = compareSlotWidgetRect(slot);
            if (cell.width() < 40 || cell.height() < 40) continue;
            const bool hot = m_compareHot == slot;
            const bool wholeCell = m_compare == CompareMode::SideBySide || m_compare == CompareMode::TopBottom || m_compare == CompareMode::Grid;
            if (wholeCell) {
                QPen frame(QColor(255, 255, 255, hot ? 150 : 70), 1.2, Qt::DashLine);
                frame.setDashPattern({ 5, 4 });
                p.setPen(frame);
                p.setBrush(QColor(255, 255, 255, hot ? 16 : 6));
                p.drawRoundedRect(cell.adjusted(8, 8, -8, -8), 10, 10);
            }
            const QPointF c = cell.center();
            const double r = 26;
            p.setPen(QPen(QColor(0, 0, 0, 120), 1));
            p.setBrush(QColor(20, 20, 19, hot ? 235 : 200));
            p.drawEllipse(c, r, r);
            p.setPen(QPen(QColor(255, 255, 255, hot ? 255 : 210), 2.4, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(c + QPointF(-10, 0), c + QPointF(10, 0));
            p.drawLine(c + QPointF(0, -10), c + QPointF(0, 10));
            p.setPen(QColor(255, 255, 255, hot ? 235 : 170));
            const QString hint = slot == 0 ? L("Add a video", "영상 추가") : L("Add a video to compare", "비교할 영상 추가");
            p.drawText(QRectF(c.x() - 120, c.y() + r + 6, 240, 20), Qt::AlignHCenter | Qt::AlignTop, hint);
        }
        p.restore();
    }

    if (m_tool == Tool::Eraser && m_hover.x() >= 0) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(255, 255, 255, 170), 1));
        p.drawEllipse(m_hover, m_eraserSize / 2, m_eraserSize / 2);
    }

    // Frame counter overlay (Video > Frame HUD): frame, clip frame, time, rate.
    if (m_showHud && !m_hud.isEmpty()) {
        p.resetTransform();
        QFont f(QStringLiteral("Cascadia Mono"));
        f.setStyleHint(QFont::Monospace);
        f.setPixelSize(13);
        p.setFont(f);
        const QFontMetrics fm(f);
        const QStringList lines = m_hud.split('\n');
        int w = 0;
        for (const QString& line : lines) w = std::max(w, fm.horizontalAdvance(line));
        const QRectF box(12, height() - 14 - lines.size() * fm.height() - 10, w + 20, lines.size() * fm.height() + 10);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(12, 12, 11, 190));
        p.drawRoundedRect(box, 6, 6);
        p.setPen(Pal::textStrong);
        p.drawText(box.adjusted(10, 5, -10, -5), Qt::AlignLeft | Qt::AlignVCenter, m_hud);
    }
    if (m_flipH) {
        p.resetTransform();
        QFont f = font();
        f.setPixelSize(11);
        p.setFont(f);
        const QString tag = L("MIRRORED", "좌우 반전");
        const int tw = QFontMetrics(f).horizontalAdvance(tag) + 16;
        const QRectF pill(width() - tw - 12, height() - 32, tw, 20);
        p.setPen(QPen(Pal::accent, 1));
        p.setBrush(QColor(20, 20, 19, 200));
        p.drawRoundedRect(pill, 6, 6);
        p.setPen(Pal::text);
        p.drawText(pill, Qt::AlignCenter, tag);
    }
}

// ================================================================== selection helpers

Viewport::Item* Viewport::findItem(const QString& id)
{
    for (Item& i : items())
        if (i.annotation.id == id) return &i;
    return nullptr;
}

QString Viewport::hitItem(const QPointF& mediaPt, bool includeLocked) const
{
    const double tol = 5.0 / annoScale();
    for (auto it = items().rbegin(); it != items().rend(); ++it)
        if ((includeLocked || !it->annotation.locked) && AnnotationPainter::hitShape(it->annotation, QSizeF(annoMedia()), mediaPt, tol))
            return it->annotation.id;
    return {};
}

Viewport::Gizmo Viewport::gizmo() const
{
    Gizmo g;
    QVector<const Annotation*> sel;
    for (const Item& i : items())
        if (m_sel.contains(i.annotation.id)) sel << &i.annotation;
    if (sel.isEmpty()) return g;
    const QSizeF m(annoMedia());
    if (sel.size() == 1) {
        g.box = AnnotationPainter::outline(*sel[0], m);
        g.center = AnnotationPainter::boundingBox(*sel[0], m).center();
    } else {
        QRectF r;
        for (const Annotation* a : sel) r = r.united(AnnotationPainter::outline(*a, m).boundingRect());
        g.box = QPolygonF(r);
        g.box.removeLast();
        g.center = r.center();
    }
    if (g.box.size() != 4) return g;
    const QPointF top = (g.box[0] + g.box[1]) / 2;
    QPointF dir = top - g.center;
    const double len = std::hypot(dir.x(), dir.y());
    dir = len > 1e-6 ? dir / len : QPointF(0, -1);
    g.rotateHandle = top + dir * (kRotateOffset / annoScale());
    g.valid = true;
    return g;
}

void Viewport::applyDrag(const QPointF& mp, Qt::KeyboardModifiers mods)
{
    const QSizeF m(annoMedia());
    for (auto it = m_dragOrig.constBegin(); it != m_dragOrig.constEnd(); ++it) {
        Item* item = findItem(it.key());
        if (!item) continue;
        Annotation a = it.value();
        if (m_drag == Drag::Move) {
            QPointF d = mp - m_pressMedia;
            if (mods & Qt::ShiftModifier) (std::abs(d.x()) > std::abs(d.y()) ? d.ry() : d.rx()) = 0;  // axis lock
            AnnotationTransform::translate(a, d, m);
        } else if (m_drag == Drag::Scale) {
            // Item #41 (5): handles follow the usual convention. The opposite corner / edge stays
            // where it is (Alt: the centre does); a corner resizes width and height together
            // (Shift or Ctrl: freely), an edge moves only its own side.
            const bool fromCenter = (mods & Qt::AltModifier) != 0;
            const QPointF anchor = fromCenter ? m_gizmoCenter : m_scaleAnchor;
            const QPointF start = m_pressMedia - anchor, now = mp - anchor;
            auto dot = [](QPointF a, QPointF b) { return a.x()*b.x() + a.y()*b.y(); };
            auto ratio = [&](QPointF axis) {
                const double d = dot(start, axis);
                return std::abs(d) < 1e-6 ? 1.0 : std::clamp(dot(now, axis)/d, 0.02, 100.0);
            };
            const bool corner = m_resizeHandle >= 0 && m_resizeHandle < 4;
            const bool vertical = m_resizeHandle == 4 || m_resizeHandle == 6;
            double x = ratio(m_scaleAxisX), y = ratio(m_scaleAxisY);
            if (vertical) x = 1;
            if (m_resizeHandle == 5 || m_resizeHandle == 7) y = 1;
            // Pictures keep their aspect ratio on the edges too unless Ctrl is held; Shift on an
            // edge scales uniformly as before.
            const bool uniform = corner ? !(mods & (Qt::ShiftModifier | Qt::ControlModifier))
                                        : (mods & Qt::ShiftModifier) || (item->annotation.type == "image" && !(mods & Qt::ControlModifier));
            if (uniform) {
                double k = vertical ? y : x;
                if (corner) {
                    const double d = dot(start, start);
                    k = d < 1e-9 ? 1.0 : std::clamp(dot(now, start) / d, 0.02, 100.0);
                }
                AnnotationTransform::scaleAbout(a, k, anchor, m);
            } else if (m_sel.size() == 1) {
                AnnotationTransform::stretchAbout(a, x, y, anchor, m);
            } else {
                // A group uses the gizmo's axes for its positions and each item's local shape.
                const QPointF c = AnnotationPainter::boundingBox(a, m).center();
                const QPointF d = c - anchor;
                AnnotationTransform::translate(a, m_scaleAxisX * (dot(d,m_scaleAxisX)*(x-1)) +
                                                   m_scaleAxisY * (dot(d,m_scaleAxisY)*(y-1)), m);
                a.stretchX *= x;
                a.stretchY *= y;
            }
            // A single object: pin the fixed handle exactly (the outline's padding does not scale).
            if (m_sel.size() == 1 && m_dragOrig.size() == 1) {
                const QPointF cur = fromCenter || m_anchorHandle < 0 ? AnnotationPainter::boundingBox(a, m).center()
                                                                     : handlePoint(AnnotationPainter::outline(a, m), m_anchorHandle);
                AnnotationTransform::translate(a, anchor - cur, m);
            }
        } else if (m_drag == Drag::Radius) {
            // Item #41 (4): the corner-radius handle moves along the corner's diagonal.
            const QPolygonF box = AnnotationPainter::outline(a, m);
            const QPointF ex = box[1] - box[0], ey = box[3] - box[0];
            const double lx = std::max(1e-6, std::hypot(ex.x(), ex.y())), ly = std::max(1e-6, std::hypot(ey.x(), ey.y()));
            const QPointF v = mp - box[0];
            const double along = ((v.x()*ex.x() + v.y()*ex.y()) / lx + (v.x()*ey.x() + v.y()*ey.y()) / ly) / 2;
            const double pad = a.type == "rect" ? 5.0 : 0.0;
            const double px = std::clamp(along - pad, 0.0, std::min(lx, ly) / 2);
            a.bgRadius = std::round(px / std::max(1e-6, std::abs(a.scale)));
        } else if (m_drag == Drag::Rotate) {
            double th = std::atan2(mp.y() - m_gizmoCenter.y(), mp.x() - m_gizmoCenter.x()) -
                        std::atan2(m_pressMedia.y() - m_gizmoCenter.y(), m_pressMedia.x() - m_gizmoCenter.x());
            if (mods & Qt::ShiftModifier) th = std::round(th / (M_PI / 12)) * (M_PI / 12);  // 15° steps
            AnnotationTransform::rotateAbout(a, th, m_gizmoCenter, m);
        }
        item->annotation = a;
    }
    m_dragChanged = true;
}

void Viewport::updateHoverCursor(const QPointF& pos)
{
    if (m_tool != Tool::Select || m_drag != Drag::None) return;
    if (nearWipe(pos)) return setCursor(Qt::SplitHCursor);
    const Gizmo g = gizmo();
    const QTransform xf = annoXf();
    if (g.valid) {
        if (dist(xf.map(g.rotateHandle), pos) < kHandle + 2) return setCursor(Qt::CrossCursor);
        if (QPointF rh; radiusHandle(g, &rh) && dist(xf.map(rh), pos) < kHandle + 1) return setCursor(Qt::PointingHandCursor);
        for (int i = 0; i < 4; ++i)
            if (dist(xf.map(g.box[i]), pos) < kHandle + 2) {
                // The diagonal cursor along the corner's own diagonal.
                const QPointF d = xf.map(g.box[i]) - xf.map(g.center);
                return setCursor(d.x() * d.y() >= 0 ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
            }
        for (int i = 0; i < 4; ++i)
            if (dist(xf.map((g.box[i]+g.box[(i+1)%4])/2), pos) < kHandle+2)
                return setCursor(i%2 ? Qt::SizeHorCursor : Qt::SizeVerCursor);
        if (xf.map(g.box).containsPoint(pos, Qt::OddEvenFill)) return setCursor(Qt::SizeAllCursor);
    }
    setCursor(hitItem(widgetToAnno(pos)).isEmpty() ? Qt::ArrowCursor : Qt::SizeAllCursor);
}

QString Viewport::hitTrack(const QPointF& pos) const
{
    if (!m_showTracks) return {};
    const QTransform xf = annoXf();
    const QSize am = annoMedia();
    QString best;
    double bestD = 14.0;
    for (const Track& t : m_tracks)
        if (const auto p = t.visibleAt(m_trackFrame) ? t.at(m_trackFrame) : std::nullopt) {
            const double d = dist(xf.map(QPointF(p->x() * am.width(), p->y() * am.height())), pos);
            if (d < bestD) {
                bestD = d;
                best = t.id;
            }
        }
    return best;
}

// ================================================================== text editing

bool Viewport::isEditingText() const { return m_textEdit && m_textEdit->isVisible(); }

namespace {

// Colour chip for the compact text inspector: the colour over a checkerboard (so transparency
// shows) with a light outline; a struck-through chip when the background is off.
QIcon colorChipIcon(const QColor& color, bool enabled)
{
    const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
    const int side = 16;
    QPixmap pm(QSize(side, side) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r(1, 1, side - 2, side - 2);
    QPainterPath clip;
    clip.addRoundedRect(r, 3, 3);
    p.setClipPath(clip);
    p.fillRect(r, QColor(0x9a, 0x9a, 0x9a));
    for (int y = 0; y < side; y += 4)
        for (int x = (y / 4) % 2 * 4; x < side; x += 8) p.fillRect(QRectF(x, y, 4, 4), QColor(0x5a, 0x5a, 0x5a));
    p.fillRect(r, color);
    p.setClipping(false);
    p.setPen(QPen(QColor(255, 255, 255, 190), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(r, 3, 3);
    if (!enabled) {
        p.setPen(QPen(QColor(255, 255, 255, 220), 1.4));
        p.drawLine(QPointF(3, side - 3), QPointF(side - 3, 3));
    }
    return QIcon(pm);
}

// Rounded-corner glyph for the background radius control (no Lucide icon shows a corner).
QPixmap cornerRadiusGlyph(const QColor& color)
{
    const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
    QPixmap pm(QSize(16, 16) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath path(QPointF(3, 14));
    path.lineTo(3, 9);
    path.arcTo(QRectF(3, 2, 14, 14), 180, -90);
    path.lineTo(14, 2);
    p.drawPath(path);
    p.setPen(QPen(color, 1.2, Qt::DotLine, Qt::RoundCap));
    p.drawLine(QPointF(3, 2.6), QPointF(8, 2.6));
    p.drawLine(QPointF(3.6, 2), QPointF(3.6, 7));
    return pm;
}

} // namespace

void Viewport::createTextOptions()
{
    // Item #29: compact two-row inspector. Row 1 = type (font, size, B/I, colour, opacity),
    // row 2 = background (on/off, colour, opacity, corner radius) and apply / cancel.
    // Every control is 28 px high; labels are icons with tooltips and accessible names.
    m_textOptions = new QWidget(this);
    m_textOptions->setObjectName("TextOptions");
    m_textOptions->setAttribute(Qt::WA_StyledBackground);
    m_textOptions->setAttribute(Qt::WA_NoMousePropagation);
    // Styled by the global sheet (#TextOptions) so the floating inspector follows the same
    // type scale, borders and indicator colours as the rest of the application.
    constexpr int kH = 28;
    auto* rows = new QVBoxLayout(m_textOptions);
    rows->setContentsMargins(6, 6, 6, 6);
    rows->setSpacing(4);
    auto* top = new QHBoxLayout;
    auto* bottom = new QHBoxLayout;
    top->setSpacing(4);
    bottom->setSpacing(4);
    rows->addLayout(top);
    rows->addLayout(bottom);
    auto glyph = [this](const char* name, const QString& tip) {
        auto* l = new QLabel(m_textOptions);
        l->setPixmap(Icons::pixmap(QString::fromLatin1(name), Pal::textDim, 16));
        l->setFixedSize(18, kH);
        l->setAlignment(Qt::AlignCenter);
        l->setToolTip(tip);
        return l;
    };
    auto button = [this](const char* name, const QString& tip, bool checkable = false) {
        auto* b = new QPushButton(m_textOptions);
        b->setObjectName(name);
        b->setCheckable(checkable);
        b->setFixedSize(kH, kH);
        b->setToolTip(tip);
        b->setAccessibleName(tip);
        b->setIconSize(QSize(16, 16));
        return b;
    };
    auto percent = [this](const char* name, const QString& tip, const QString& accessible) {
        auto* sp = new QSpinBox(m_textOptions);
        sp->setObjectName(name);
        sp->setRange(0, 100);
        sp->setSuffix(" %");
        sp->setAlignment(Qt::AlignCenter);
        sp->setFixedSize(66, kH);
        sp->setToolTip(tip);
        sp->setAccessibleName(accessible);
        sp->setKeyboardTracking(false);
        return sp;
    };

    auto* family = new InspectorFontComboBox(m_textOptions);
    family->setItemDelegate(new NeutralFontIconDelegate(family->itemDelegate(), family));
    family->setObjectName("TextFontFamily");
    family->setMinimumWidth(110);
    family->setFixedHeight(kH);
    family->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    family->setToolTip(L("Font", "글꼴"));
    family->setAccessibleName(family->toolTip());
    auto* size = new QDoubleSpinBox(m_textOptions);
    size->setObjectName("TextFontSize");
    size->setRange(1, 2000); size->setDecimals(1); size->setSuffix(" px");
    size->setKeyboardTracking(false);
    size->setFixedSize(84, kH);
    size->setToolTip(L("Font size (media pixels)", "글자 크기 (미디어 픽셀)"));
    size->setAccessibleName(size->toolTip());
    auto* bold = button("TextBold", L("Bold", "굵게"), true);
    bold->setText("B");
    QFont bf = bold->font(); bf.setBold(true); bold->setFont(bf);
    auto* italic = button("TextItalic", L("Italic", "기울임"), true);
    italic->setText("I");
    QFont it = italic->font(); it.setItalic(true); italic->setFont(it);
    auto* color = button("TextColor", L("Text Color", "글자색"));
    auto* opacity = percent("TextOpacity", L("Text opacity: 0% transparent, 100% opaque", "글자 불투명도: 0% 투명, 100% 불투명"),
                            L("Text opacity (%)", "글자 불투명도 (%)"));
    top->addWidget(family, 1);
    top->addWidget(size);
    top->addWidget(bold);
    top->addWidget(italic);
    top->addWidget(color);
    top->addWidget(glyph("blend", opacity->toolTip()));
    top->addWidget(opacity);

    auto* bg = new QCheckBox(m_textOptions);
    bg->setObjectName("TextBackground");
    bg->setIcon(Icons::icon("background-color"));
    bg->setIconSize(QSize(16, 16));
    bg->setFixedHeight(kH);
    bg->setToolTip(L("Background", "배경"));
    bg->setAccessibleName(bg->toolTip());
    auto* bgColor = button("TextBackgroundColor", L("Background Color", "배경색"));
    auto* bgOpacity = percent("TextBgOpacity", L("Background opacity: 0% transparent, 100% opaque", "배경 불투명도: 0% 투명, 100% 불투명"),
                              L("Background opacity (%)", "배경 불투명도 (%)"));
    // Item #29 (2): user-set corner radius of the background box. "Auto" keeps the old look
    // (14 % of the font size, 2..10 px); 0 gives square corners.
    auto* radius = new QSpinBox(m_textOptions);
    radius->setObjectName("TextBgRadius");
    radius->setRange(-1, 200);
    radius->setSpecialValueText(L("Auto", "자동"));
    radius->setSuffix(" px");
    radius->setAlignment(Qt::AlignCenter);
    radius->setFixedSize(76, kH);
    radius->setKeyboardTracking(false);
    radius->setToolTip(L("Background corner radius in font pixels (Auto: follows the font size, 0: square)",
                         "배경 모서리 반경, 글자 픽셀 단위 (자동: 글자 크기에 맞춤, 0: 직각)"));
    radius->setAccessibleName(L("Background corner radius (px)", "배경 모서리 반경 (px)"));
    auto* done = button("TextDone", L("Apply", "적용"));
    done->setIcon(QIcon(Icons::pixmap(QStringLiteral("check"), Pal::window, 16)));  // dark on the light primary button
    auto* cancel = button("TextCancel", L("Cancel", "취소"));
    cancel->setIcon(Icons::icon("close"));
    bottom->addWidget(bg);
    bottom->addWidget(bgColor);
    bottom->addWidget(glyph("blend", bgOpacity->toolTip()));
    bottom->addWidget(bgOpacity);
    auto* cornerLabel = glyph("aspect-square", radius->toolTip());
    cornerLabel->setPixmap(cornerRadiusGlyph(Pal::textDim));
    bottom->addWidget(cornerLabel);
    bottom->addWidget(radius);
    bottom->addStretch(1);
    bottom->addWidget(done);
    bottom->addWidget(cancel);

    connect(family, &QFontComboBox::currentFontChanged, this, [this](const QFont& f) {
        m_textAnn.fontFamily = f.family(); positionTextEditor();
    });
    connect(size, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        m_textAnn.fontSize = v; positionTextEditor();
    });
    connect(bold, &QPushButton::toggled, this, [this](bool on) { m_textAnn.bold = on; positionTextEditor(); });
    connect(italic, &QPushButton::toggled, this, [this](bool on) { m_textAnn.italic = on; positionTextEditor(); });
    connect(opacity, &QSpinBox::valueChanged, this, [this](int v) { m_textAnn.opacity = v / 100.0; positionTextEditor(); });
    auto enableBackground = [this] {
        if (m_textAnn.useBg) return;
        m_textAnn.useBg = true;
        if (m_textAnn.bgColor.isEmpty()) m_textAnn.bgColor = "#202020";
        syncTextOptions();
    };
    connect(bgOpacity, &QSpinBox::valueChanged, this, [this, enableBackground](int v) {
        m_textAnn.bgOpacity = std::clamp(v / 100.0, 0.0, 1.0);
        enableBackground();
        positionTextEditor();
    });
    connect(radius, &QSpinBox::valueChanged, this, [this, enableBackground](int v) {
        m_textAnn.bgRadius = v < 0 ? -1.0 : double(v);
        QSettings().setValue("text/bgRadius", m_textAnn.bgRadius);  // new text starts with the last radius
        enableBackground();
        positionTextEditor();
    });
    connect(bg, &QCheckBox::toggled, this, [this](bool on) {
        m_textAnn.useBg = on;
        if (m_textAnn.bgColor.isEmpty()) m_textAnn.bgColor = "#202020";
        syncTextOptions();
        positionTextEditor();
    });
    auto chooseColor = [this](bool background) {
        m_textOptionDialog = true;
        const QColor initial = background ? QColor(m_textAnn.bgColor.isEmpty() ? "#202020" : m_textAnn.bgColor) : m_textAnn.color;
        const QColor chosen = pickColor(this, initial, background ? L("Background Color", "배경색") : L("Text Color", "글자색"));
        m_textOptionDialog = false;
        if (chosen.isValid()) {
            if (background) {
                m_textAnn.bgColor = chosen.name();
                m_textAnn.useBg = true;
            } else {
                m_textAnn.color = chosen;
                // Item #41 (3): the chosen colour becomes the brush, so the next text starts with it.
                m_color = chosen;
                emit brushPicked(chosen, m_brushSize);
            }
            syncTextOptions(); positionTextEditor();
        }
        if (isEditingText()) m_textEdit->setFocus();
    };
    connect(color, &QPushButton::clicked, this, [chooseColor] { chooseColor(false); });
    connect(bgColor, &QPushButton::clicked, this, [chooseColor] { chooseColor(true); });
    connect(done, &QPushButton::clicked, this, [this] { finishTextEdit(true); });
    connect(cancel, &QPushButton::clicked, this, [this] { finishTextEdit(false); });
    for (QWidget* w : m_textOptions->findChildren<QWidget*>()) w->installEventFilter(this);
    m_textOptions->hide();
}

void Viewport::syncTextOptions()
{
    const auto widgets = m_textOptions->findChildren<QWidget*>();
    // Block setters so opening an editor never changes the annotation.
    for (QWidget* w : widgets) w->blockSignals(true);
    m_textOptions->findChild<QFontComboBox*>("TextFontFamily")->setCurrentFont(QFont(m_textAnn.fontFamily));
    m_textOptions->findChild<QDoubleSpinBox*>("TextFontSize")->setValue(m_textAnn.fontSize);
    m_textOptions->findChild<QPushButton*>("TextBold")->setChecked(m_textAnn.bold);
    m_textOptions->findChild<QPushButton*>("TextItalic")->setChecked(m_textAnn.italic);
    m_textOptions->findChild<QSpinBox*>("TextOpacity")->setValue(qRound(m_textAnn.opacity * 100));
    m_textOptions->findChild<QPushButton*>("TextColor")->setIcon(colorChipIcon(m_textAnn.color, true));
    m_textOptions->findChild<QCheckBox*>("TextBackground")->setChecked(m_textAnn.useBg);
    QColor bg(m_textAnn.bgColor.isEmpty() ? QStringLiteral("#202020") : m_textAnn.bgColor);
    if (!bg.isValid()) bg = QColor(0x20, 0x20, 0x20);
    m_textOptions->findChild<QPushButton*>("TextBackgroundColor")->setIcon(colorChipIcon(bg, m_textAnn.useBg));
    if (auto* bgOp = m_textOptions->findChild<QSpinBox*>("TextBgOpacity")) {
        bgOp->setValue(qRound(std::clamp(m_textAnn.bgOpacity, 0.0, 1.0) * 100));
        bgOp->setEnabled(m_textAnn.useBg);
    }
    if (auto* r = m_textOptions->findChild<QSpinBox*>("TextBgRadius")) {
        r->setValue(m_textAnn.bgRadius < 0 ? -1 : qRound(std::min(m_textAnn.bgRadius, 200.0)));
        r->setEnabled(m_textAnn.useBg);
    }
    for (QWidget* w : widgets) w->blockSignals(false);
}

void Viewport::checkTextFocus()
{
    if (!isEditingText() || m_textOptionDialog) return;
    QWidget* focus = QApplication::focusWidget();
    if (focus && (focus == m_textEdit || m_textEdit->isAncestorOf(focus) ||
                  focus == m_textOptions || m_textOptions->isAncestorOf(focus))) return;
    if (QApplication::activePopupWidget()) return;
    finishTextEdit(true);
}

void Viewport::beginTextEdit(const Annotation& a, bool isNew)
{
    // The argument may point into a layer replaced by finishTextEdit's signal.
    const Annotation next = a;
    if (isEditingText()) finishTextEdit(true);
    finishShapeEdit(true);
    emit editStarted();
    if (!m_textEdit) {
        m_textEdit = new QPlainTextEdit(this);
        m_textEdit->setFrameStyle(QFrame::NoFrame);
        m_textEdit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_textEdit->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_textEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
        m_textEdit->document()->setDocumentMargin(0);
        m_textEdit->installEventFilter(this);
        connect(m_textEdit, &QPlainTextEdit::textChanged, this, &Viewport::positionTextEditor);
        createTextOptions();
    }
    m_textAnn = next;
    m_textOriginal = next;
    m_textIsNew = isNew;
    syncTextOptions();
    m_textEdit->setPlainText(next.text);
    positionTextEditor();
    m_textEdit->show();
    m_textOptions->show();
    m_textOptions->raise();
    m_textEdit->setFocus();
    m_textEdit->moveCursor(QTextCursor::End);
    update();
}

void Viewport::positionTextEditor()
{
    if (!m_textEdit) return;
    const Annotation& a = m_textAnn;
    QFont f(a.fontFamily);
    f.setBold(a.bold); f.setItalic(a.italic);
    const double px = std::max(6.0, a.fontSize * a.scale * a.stretchY * annoScale());
    f.setPixelSize(int(std::round(px)));
    // The app style sheet sets a global font size, so the size has to go into this widget's own sheet.
    QColor bg = a.useBg ? QColor(a.bgColor.isEmpty() ? QStringLiteral("#202020") : a.bgColor) : QColor(0, 0, 0, 60);
    if (a.useBg) {
        if (!bg.isValid()) bg = QColor(0x20, 0x20, 0x20);
        bg.setAlphaF(std::clamp(bg.alphaF() * a.bgOpacity * a.opacity, 0.0, 1.0));
    }
    QString familyCss = a.fontFamily;
    familyCss.replace('\\', "\\\\"); familyCss.replace('"', "\\\"");
    // The editor shows the background box with the same corner radius as the rendered text.
    const double zoom = std::abs(a.stretchY) * annoScale();
    const int cornerPx = a.useBg ? std::min(qRound(AnnotationPainter::textBackgroundRadius(a, QSizeF(1e6, 1e6)) * zoom), int(px * 0.6)) : 0;
    m_textEdit->setStyleSheet(QStringLiteral("QPlainTextEdit { font-family: \"%4\"; font-weight: %5; font-style: %6; font-size: %2px; background: %3;"
                                             " color: %1; border: 1px dashed rgba(255,255,255,150); border-radius: %7px; padding: 0;"
                                             " selection-background-color: rgba(255,255,255,70); }")
                                  .arg(QColor(a.color.red(), a.color.green(), a.color.blue(), qRound(a.opacity * 255)).name(QColor::HexArgb))
                                  .arg(f.pixelSize()).arg(bg.name(QColor::HexArgb)).arg(familyCss)
                                  .arg(a.bold ? "bold" : "normal").arg(a.italic ? "italic" : "normal")
                                  .arg(cornerPx));
    m_textEdit->setFont(f);
    const QFontMetricsF fm(f);
    double w = fm.horizontalAdvance(QStringLiteral("M")) * 2;
    const QStringList lines = m_textEdit->toPlainText().split('\n');
    for (const QString& l : lines) w = std::max(w, fm.horizontalAdvance(l) + fm.horizontalAdvance(QStringLiteral("M")));
    const double h = fm.lineSpacing() * std::max<qsizetype>(1, lines.size()) + 4;
    const QSize am = annoMedia();
    const QPointF baseOrigin((a.x * a.scale + a.tx) * am.width(), (a.y * a.scale + a.ty) * am.height());
    const QPointF c = AnnotationPainter::boundingBox(a, QSizeF(am)).center();
    const QPointF d = baseOrigin - c;
    const QPointF local(d.x()*a.stretchX, d.y()*a.stretchY);
    const QPointF origin = annoXf().map(c + QPointF(local.x()*std::cos(a.angle)-local.y()*std::sin(a.angle),
                                                 local.x()*std::sin(a.angle)+local.y()*std::cos(a.angle)));
    w *= a.stretchX / a.stretchY;
    m_textEdit->setGeometry(QRect(QPoint(int(origin.x()) - 2, int(origin.y()) - 2), QSize(int(w) + 6, int(h) + 2)));
    if (m_textOptions) {
        // Compact panel: just wide enough for both rows (the font list takes what is left).
        const int panelWidth = std::min(width(), std::max(330, m_textOptions->layout()->minimumSize().width() + 40));
        m_textOptions->setFixedWidth(panelWidth);
        m_textOptions->adjustSize();
        const int panelX = std::clamp(m_textEdit->x(), 0, std::max(0, width() - panelWidth));
        const int panelY = std::clamp(m_textEdit->y() - m_textOptions->height() - 5, 0, std::max(0, height() - m_textOptions->height()));
        m_textOptions->move(panelX, panelY);
        // Keep the controls above the editable box even at the top edge.
        if (m_textEdit->y() < panelY + m_textOptions->height() + 5)
            m_textEdit->move(m_textEdit->x(), panelY + m_textOptions->height() + 5);
    }
}

void Viewport::finishTextEdit(bool commit)
{
    if (!isEditingText()) return;
    QString text = m_textEdit->toPlainText();
    while (text.endsWith('\n') || text.endsWith(' ')) text.chop(1);
    m_textEdit->hide();
    m_textOptions->hide();
    setFocus();
    if (commit) {
        Annotation a = m_textAnn;
        a.text = text;
        if (m_textIsNew) {
            if (!text.isEmpty()) emit annotationCreated(a);
        } else if (text.isEmpty()) {
            emit annotationsRemoved({ a.id });
        } else if (a.toJson() != m_textOriginal.toJson()) {
            if (Item* i = findItem(a.id)) i->annotation = a;
            emit annotationsEdited({ a });
        }
    }
    update();
}

void Viewport::commitTextEdit() { finishTextEdit(true); }

// ================================================================== shape editing (Item #41)

bool Viewport::radiusHandle(const Gizmo& g, QPointF* at) const
{
    if (!g.valid || m_sel.size() != 1 || g.box.size() != 4 || m_drag == Drag::Scale || m_drag == Drag::Rotate || m_drag == Drag::Radius) return false;
    const Annotation* a = nullptr;
    for (const Item& i : items())
        if (m_sel.contains(i.annotation.id)) a = &i.annotation;
    if (!a || a->locked || !AnnotationPainter::hasCornerRadius(*a)) return false;
    const double s = std::max(1e-6, annoScale());
    const QPointF ex = g.box[1] - g.box[0], ey = g.box[3] - g.box[0];
    const double lx = std::hypot(ex.x(), ex.y()), ly = std::hypot(ey.x(), ey.y());
    if (std::min(lx, ly) * s < 44) return false;  // too small on screen for a separate handle
    const double pad = a->type == "rect" ? 5.0 : 0.0;
    const double inset = std::min(std::max(pad + AnnotationPainter::cornerRadiusPx(*a, QSizeF(annoMedia())), 14.0 / s),
                                  std::min(lx, ly) / 2);
    if (at) *at = g.box[0] + ex / lx * inset + ey / ly * inset;
    return true;
}

void Viewport::editShape(const QString& id)
{
    const Item* i = findItem(id);
    if (!i || i->annotation.locked) return;
    const QString type = i->annotation.type;
    if (type != "rect" && type != "circle" && type != "line" && type != "arrow") return;
    if (isEditingText()) finishTextEdit(true);
    finishShapeEdit(true);
    i = findItem(id);  // committing may have replaced the layer
    if (!i) return;
    if (!m_shapeOptions) createShapeOptions();
    m_shapeEditId = id;
    m_shapeAnn = m_shapeOriginal = i->annotation;
    if (m_sel != QSet<QString>{ id }) {
        m_sel = { id };
        emit selectionChanged(1);
    }
    syncShapeOptions();
    m_shapeOptions->show();
    m_shapeOptions->raise();
    positionShapeOptions();
    update();
}

void Viewport::shapeChanged()
{
    if (!isEditingShape()) return;
    if (Item* i = findItem(m_shapeEditId)) i->annotation = m_shapeAnn;
    syncShapeOptions();
    update();
}

void Viewport::finishShapeEdit(bool commit)
{
    if (m_shapeEditId.isEmpty()) return;
    const QString id = std::exchange(m_shapeEditId, QString());
    if (m_shapeOptions) m_shapeOptions->hide();
    Item* i = findItem(id);
    if (i && !commit) {
        i->annotation = m_shapeOriginal;
    } else if (i && m_shapeAnn.toJson() != m_shapeOriginal.toJson()) {
        i->annotation = m_shapeAnn;
        if (m_shapeAnn.type == "rect" || m_shapeAnn.type == "circle") {
            // The next shape starts with this fill and corner radius.
            QSettings s;
            s.setValue("shape/fill", m_shapeAnn.useBg);
            if (!m_shapeAnn.bgColor.isEmpty()) s.setValue("shape/fillColor", m_shapeAnn.bgColor);
            s.setValue("shape/fillOpacity", m_shapeAnn.bgOpacity);
            if (m_shapeAnn.type == "rect") s.setValue("shape/radius", std::max(0.0, m_shapeAnn.bgRadius));
        }
        // ...and with this line colour and thickness (they become the brush, as in the text editor).
        if (m_shapeAnn.color != m_shapeOriginal.color || m_shapeAnn.size != m_shapeOriginal.size) {
            m_color = m_shapeAnn.color;
            m_brushSize = m_shapeAnn.size;
            emit brushPicked(m_color, m_brushSize);
        }
        emit annotationsEdited({ m_shapeAnn });
    }
    setFocus();
    update();
}

void Viewport::createShapeOptions()
{
    // Compact two-row inspector in the style of the text inspector: row 1 = line (thickness,
    // colour, opacity), row 2 = fill (on/off, colour, opacity), corner radius, apply / cancel.
    m_shapeOptions = new QWidget(this);
    m_shapeOptions->setObjectName("ShapeOptions");
    m_shapeOptions->setAttribute(Qt::WA_StyledBackground);
    m_shapeOptions->setAttribute(Qt::WA_NoMousePropagation);
    constexpr int kH = 28;
    auto* rows = new QVBoxLayout(m_shapeOptions);
    rows->setContentsMargins(6, 6, 6, 6);
    rows->setSpacing(4);
    rows->setSizeConstraint(QLayout::SetFixedSize);
    auto* top = new QHBoxLayout;
    auto* bottom = new QHBoxLayout;
    top->setSpacing(4);
    bottom->setSpacing(4);
    rows->addLayout(top);
    rows->addLayout(bottom);
    auto glyph = [this](const char* object, const char* icon, const QString& tip) {
        auto* l = new QLabel(m_shapeOptions);
        l->setObjectName(object);
        l->setPixmap(Icons::pixmap(QString::fromLatin1(icon), Pal::textDim, 16));
        l->setFixedSize(18, kH);
        l->setAlignment(Qt::AlignCenter);
        l->setToolTip(tip);
        return l;
    };
    auto button = [this](const char* name, const QString& tip) {
        auto* b = new QPushButton(m_shapeOptions);
        b->setObjectName(name);
        b->setFixedSize(kH, kH);
        b->setToolTip(tip);
        b->setAccessibleName(tip);
        b->setIconSize(QSize(16, 16));
        return b;
    };
    auto percent = [this](const char* name, const QString& tip, const QString& accessible) {
        auto* sp = new QSpinBox(m_shapeOptions);
        sp->setObjectName(name);
        sp->setRange(0, 100);
        sp->setSuffix(" %");
        sp->setAlignment(Qt::AlignCenter);
        sp->setFixedSize(66, kH);
        sp->setToolTip(tip);
        sp->setAccessibleName(accessible);
        sp->setKeyboardTracking(false);
        return sp;
    };
    auto* thickness = new QDoubleSpinBox(m_shapeOptions);
    thickness->setObjectName("ShapeThickness");
    thickness->setRange(0, 200);
    thickness->setDecimals(1);
    thickness->setSuffix(" px");
    thickness->setAlignment(Qt::AlignCenter);
    thickness->setKeyboardTracking(false);
    thickness->setFixedSize(78, kH);
    thickness->setToolTip(L("Line thickness in media pixels (0: fill only)", "선 두께, 미디어 픽셀 단위 (0: 채우기만)"));
    thickness->setAccessibleName(L("Line thickness (px)", "선 두께 (px)"));
    auto* color = button("ShapeColor", L("Line Color", "선 색"));
    auto* opacity = percent("ShapeOpacity", L("Opacity: 0% transparent, 100% opaque", "불투명도: 0% 투명, 100% 불투명"),
                            L("Opacity (%)", "불투명도 (%)"));
    top->addWidget(glyph("ShapeThicknessLabel", "width", thickness->toolTip()));
    top->addWidget(thickness);
    top->addWidget(color);
    top->addWidget(glyph("ShapeOpacityLabel", "blend", opacity->toolTip()));
    top->addWidget(opacity);
    top->addStretch(1);

    auto* fill = new QCheckBox(m_shapeOptions);
    fill->setObjectName("ShapeFill");
    fill->setIcon(Icons::icon("background-color"));
    fill->setIconSize(QSize(16, 16));
    fill->setFixedHeight(kH);
    fill->setToolTip(L("Fill", "채우기"));
    fill->setAccessibleName(fill->toolTip());
    auto* fillColor = button("ShapeFillColor", L("Fill Color", "채우기 색"));
    auto* fillOpacity = percent("ShapeFillOpacity", L("Fill opacity: 0% transparent, 100% opaque", "채우기 불투명도: 0% 투명, 100% 불투명"),
                                L("Fill opacity (%)", "채우기 불투명도 (%)"));
    auto* radius = new QSpinBox(m_shapeOptions);
    radius->setObjectName("ShapeRadius");
    radius->setRange(0, 1000);
    radius->setSuffix(" px");
    radius->setAlignment(Qt::AlignCenter);
    radius->setFixedSize(76, kH);
    radius->setKeyboardTracking(false);
    radius->setToolTip(L("Corner radius in media pixels (0: square corners)", "모서리 반경, 미디어 픽셀 단위 (0: 직각)"));
    radius->setAccessibleName(L("Corner radius (px)", "모서리 반경 (px)"));
    auto* cornerLabel = glyph("ShapeRadiusLabel", "aspect-square", radius->toolTip());
    cornerLabel->setPixmap(cornerRadiusGlyph(Pal::textDim));
    auto* done = button("ShapeDone", L("Apply", "적용"));
    done->setIcon(QIcon(Icons::pixmap(QStringLiteral("check"), Pal::window, 16)));
    auto* cancel = button("ShapeCancel", L("Cancel", "취소"));
    cancel->setIcon(Icons::icon("close"));
    bottom->addWidget(fill);
    bottom->addWidget(fillColor);
    bottom->addWidget(glyph("ShapeFillOpacityLabel", "blend", fillOpacity->toolTip()));
    bottom->addWidget(fillOpacity);
    bottom->addWidget(cornerLabel);
    bottom->addWidget(radius);
    bottom->addStretch(1);
    bottom->addWidget(done);
    bottom->addWidget(cancel);

    connect(thickness, &QDoubleSpinBox::valueChanged, this, [this](double v) { m_shapeAnn.size = v; shapeChanged(); });
    connect(opacity, &QSpinBox::valueChanged, this, [this](int v) { m_shapeAnn.opacity = v / 100.0; shapeChanged(); });
    auto enableFill = [this] {
        if (m_shapeAnn.bgColor.isEmpty()) {
            // First fill: the line colour, see-through so the picture stays readable.
            m_shapeAnn.bgColor = m_shapeAnn.color.name();
            m_shapeAnn.bgOpacity = 0.35;
        }
        m_shapeAnn.useBg = true;
    };
    connect(fill, &QCheckBox::toggled, this, [this, enableFill](bool on) {
        if (on) enableFill();
        else m_shapeAnn.useBg = false;
        shapeChanged();
    });
    connect(fillOpacity, &QSpinBox::valueChanged, this, [this, enableFill](int v) {
        enableFill();
        m_shapeAnn.bgOpacity = std::clamp(v / 100.0, 0.0, 1.0);
        shapeChanged();
    });
    connect(radius, &QSpinBox::valueChanged, this, [this](int v) {
        m_shapeAnn.bgRadius = std::max(0, v) / std::max(1e-6, std::abs(m_shapeAnn.scale));
        shapeChanged();
    });
    auto chooseColor = [this, enableFill](bool forFill) {
        const QColor initial = forFill ? QColor::fromString(m_shapeAnn.bgColor.isEmpty() ? m_shapeAnn.color.name() : m_shapeAnn.bgColor)
                                       : m_shapeAnn.color;
        const QColor chosen = pickColor(this, initial, forFill ? L("Fill Color", "채우기 색") : L("Line Color", "선 색"));
        if (!chosen.isValid() || !isEditingShape()) return;
        if (forFill) {
            enableFill();
            m_shapeAnn.bgColor = chosen.name();
        } else {
            m_shapeAnn.color = chosen;
        }
        shapeChanged();
    };
    connect(color, &QPushButton::clicked, this, [chooseColor] { chooseColor(false); });
    connect(fillColor, &QPushButton::clicked, this, [chooseColor] { chooseColor(true); });
    connect(done, &QPushButton::clicked, this, [this] { finishShapeEdit(true); });
    connect(cancel, &QPushButton::clicked, this, [this] { finishShapeEdit(false); });
    for (QWidget* w : m_shapeOptions->findChildren<QWidget*>()) w->installEventFilter(this);
    m_shapeOptions->hide();
}

void Viewport::syncShapeOptions()
{
    if (!m_shapeOptions) return;
    const Annotation& a = m_shapeAnn;
    const bool area = a.type == "rect" || a.type == "circle";
    const bool rect = a.type == "rect";
    const auto widgets = m_shapeOptions->findChildren<QWidget*>();
    for (QWidget* w : widgets) w->blockSignals(true);
    auto* o = m_shapeOptions;
    o->findChild<QDoubleSpinBox*>("ShapeThickness")->setValue(a.size);
    o->findChild<QSpinBox*>("ShapeOpacity")->setValue(qRound(a.opacity * 100));
    o->findChild<QPushButton*>("ShapeColor")->setIcon(colorChipIcon(a.color, true));
    o->findChild<QCheckBox*>("ShapeFill")->setChecked(a.useBg);
    QColor fill = QColor::fromString(a.bgColor);
    if (!fill.isValid()) fill = a.color;
    o->findChild<QPushButton*>("ShapeFillColor")->setIcon(colorChipIcon(fill, a.useBg));
    auto* fillOpacity = o->findChild<QSpinBox*>("ShapeFillOpacity");
    fillOpacity->setValue(qRound(std::clamp(a.bgOpacity, 0.0, 1.0) * 100));
    fillOpacity->setEnabled(a.useBg);
    o->findChild<QSpinBox*>("ShapeRadius")->setValue(qRound(std::max(0.0, a.bgRadius) * std::abs(a.scale)));
    for (const char* name : { "ShapeFill", "ShapeFillColor", "ShapeFillOpacity", "ShapeFillOpacityLabel" })
        o->findChild<QWidget*>(name)->setVisible(area);
    for (const char* name : { "ShapeRadius", "ShapeRadiusLabel" }) o->findChild<QWidget*>(name)->setVisible(rect);
    for (QWidget* w : widgets) w->blockSignals(false);
}

void Viewport::positionShapeOptions()
{
    if (!m_shapeOptions || !isEditingShape()) return;
    m_shapeOptions->adjustSize();
    const QSize sz = m_shapeOptions->size();
    const QRectF r = annoXf().map(AnnotationPainter::outline(m_shapeAnn, QSizeF(annoMedia()))).boundingRect();
    // Above the shape and its rotate handle; below it when there is no room at the top.
    int y = int(r.top() - kRotateOffset - 10) - sz.height();
    if (y < 0) y = int(r.bottom()) + 10;
    y = std::clamp(y, 0, std::max(0, height() - sz.height()));
    const int x = std::clamp(int(r.left()), 0, std::max(0, width() - sz.width()));
    if (m_shapeOptions->pos() != QPoint(x, y)) m_shapeOptions->move(x, y);
}

void Viewport::commitEdits()
{
    finishTextEdit(true);
    finishShapeEdit(true);
    switch (m_drag) {
    case Drag::Draw: {
        m_drag = Drag::None;
        m_tabletStroke = false;
        if (m_draft) {
            const Annotation a = shapedDraft();
            m_draft.reset();
            const QRectF box = AnnotationPainter::boundingBox(a, QSizeF(annoMedia()));
            if (a.type == "stroke" || box.width() > 12 || box.height() > 12) emit annotationCreated(a);
        }
        break;
    }
    case Drag::Erase: case Drag::Move: case Drag::Scale: case Drag::Rotate: case Drag::Radius: case Drag::TrackMove: {
        const QPointF pos = m_hover.x() >= 0 ? m_hover : m_lastMouse;
        QMouseEvent release(QEvent::MouseButtonRelease, pos, mapToGlobal(pos.toPoint()),
                            Qt::LeftButton, Qt::NoButton, QApplication::keyboardModifiers());
        mouseReleaseEvent(&release);
        m_tabletStroke = false;
        break;
    }
    default: break;
    }
}

void Viewport::editText(const QString& id)
{
    if (const Item* i = findItem(id); i && !i->annotation.locked && i->annotation.type == "text") beginTextEdit(i->annotation, false);
}

bool Viewport::eventFilter(QObject* obj, QEvent* e)
{
    auto* widget = qobject_cast<QWidget*>(obj);
    if (m_shapeOptions && widget && m_shapeOptions->isAncestorOf(widget)) {
        if (e->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent*>(e)->key();
            if (key == Qt::Key_Escape) { finishShapeEdit(false); return true; }
            if (key == Qt::Key_Return || key == Qt::Key_Enter) { finishShapeEdit(true); return true; }
        }
        if (e->type() == QEvent::ShortcutOverride) e->accept();
    }
    if (m_textOptions && widget && m_textOptions->isAncestorOf(widget)) {
        if (e->type() == QEvent::FocusOut) QTimer::singleShot(0, this, &Viewport::checkTextFocus);
        if (e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
            finishTextEdit(false); return true;
        }
        if (e->type() == QEvent::ShortcutOverride) e->accept();
    }
    if (obj == m_textEdit) {
        if (e->type() == QEvent::KeyPress) {
            auto* k = static_cast<QKeyEvent*>(e);
            if (k->key() == Qt::Key_Escape) {
                finishTextEdit(false);
                return true;
            }
            if ((k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) && !(k->modifiers() & Qt::ShiftModifier)) {
                finishTextEdit(true);
                return true;
            }
            k->accept();  // keep single-letter tool shortcuts from firing while typing
        } else if (e->type() == QEvent::ShortcutOverride) {
            e->accept();
            return false;
        } else if (e->type() == QEvent::FocusOut) {
            QTimer::singleShot(0, this, &Viewport::checkTextFocus);
        }
    }
    return QOpenGLWidget::eventFilter(obj, e);
}

// ================================================================== mouse

Annotation Viewport::shapedDraft() const
{
    Annotation a = *m_draft;
    if (a.type == "stroke" && !m_straightStroke) PenShaping::applyTaper(a, QSizeF(annoMedia()), m_pen);
    return a;
}

void Viewport::updateDraft(const QPointF& mediaPt, Qt::KeyboardModifiers mods, bool finish)
{
    if (!m_draft) return;
    QPointF n = toNormalized(mediaPt);
    const QPointF s = toNormalized(m_draftStart);
    Annotation& a = *m_draft;
    if (a.type == "stroke") {
        m_straightStroke = m_straightStroke || bool(mods & Qt::ShiftModifier);
        if (m_straightStroke) {
            a.points = {s, n};
            if (!a.pressures.isEmpty()) a.pressures = {a.pressures.first(), a.pressures.last()};
            return;
        }
        // Stabilizer: the ink trails the cursor on a string of fixed screen length; on release
        // the line is finished to where the pen was lifted.
        if (!finish && m_pen.stabilizer > 0) {
            m_stabInk = PenShaping::stabilize(m_stabInk, mediaPt, PenShaping::stringLengthPx(m_pen.stabilizer) / std::max(1e-6, annoScale()));
            n = toNormalized(m_stabInk);
        }
        const QPointF last = a.points.isEmpty() ? QPointF(-1, -1) : a.points.last();
        const QPointF d((n.x() - last.x()) * annoMedia().width(), (n.y() - last.y()) * annoMedia().height());
        if (std::hypot(d.x(), d.y()) >= 0.75) a.points.append(n);
    } else if (a.type == "line" || a.type == "arrow") {
        a.x2 = n.x();
        a.y2 = n.y();
    } else if (a.type == "rect") {
        a.x = std::min(s.x(), n.x());
        a.y = std::min(s.y(), n.y());
        a.w = std::abs(n.x() - s.x());
        a.h = std::abs(n.y() - s.y());
    } else if (a.type == "circle") {
        // A perfect circle: one radius on both axes, compared in media pixels so it stays round on
        // screen. Shift gives a free ellipse.
        const double rx = std::abs(n.x() - s.x()) / 2;
        const double ry = std::abs(n.y() - s.y()) / 2;
        const bool freeEllipse = (mods & Qt::ShiftModifier) != 0;
        if (freeEllipse) {
            a.rx = rx;
            a.ry = ry;
        } else {
            const double radius = std::max(rx * m_media.width(), ry * m_media.height());
            a.rx = radius / m_media.width();
            a.ry = radius / m_media.height();
        }
        a.cx = (s.x() + n.x()) / 2;
        a.cy = (s.y() + n.y()) / 2;
    }
}

bool Viewport::nearWipe(const QPointF& pos) const
{
    if (m_compare != CompareMode::Wipe) return false;
    const double x = mediaToWidget().map(QPointF(m_media.width() * m_wipe, 0)).x();
    return std::abs(pos.x() - x) < 8;
}

void Viewport::mousePressEvent(QMouseEvent* e)
{
    if (m_tabletStroke) return;
    if (e->button() == Qt::LeftButton && m_compare != CompareMode::Off && m_drag == Drag::None) {
        // Item #41 (9)(10): "+" of an empty pane, or a corner / edge zone adding a compare window.
        const int hot = compareHotAt(e->position());
        if (hot == kCompareSplit) {
            emit compareSplitRequested();
            return;
        }
        if (hot >= 0) {
            emit compareSlotAddRequested(hot, mapToGlobal(e->position().toPoint()));
            return;
        }
    }
    if (isEditingText()) finishTextEdit(true);
    finishShapeEdit(true);
    setFocus();
    m_lastMouse = e->position();
    m_hover = e->position();
    if (e->button() == Qt::LeftButton && !(e->modifiers() & Qt::AltModifier) && !nearWipe(e->position())) pickSide(e->position());
    const QPointF mp = widgetToAnno(e->position());
    m_pressMedia = mp;
    m_dragChanged = false;

    if (e->button() == Qt::MiddleButton) {
        m_drag = Drag::Pan;
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (e->button() == Qt::LeftButton && (e->modifiers() & Qt::AltModifier)) {
        // Alt + drag anywhere: scrub the playhead (right = forward), like most review players.
        m_drag = Drag::Scrub;
        m_scrubAcc = 0.0;
        setCursor(Qt::SizeHorCursor);
        return;
    }
    if (e->button() != Qt::LeftButton || !m_a.frame) return;
    if (nearWipe(e->position())) {
        m_drag = Drag::Wipe;
        return;
    }

    emit editStarted();

    const QPointF n = toNormalized(mp);
    switch (m_tool) {
    case Tool::Pencil:
    case Tool::Pen:
    case Tool::Highlighter:
    case Tool::Line:
    case Tool::Arrow:
    case Tool::Rect:
    case Tool::Circle: {
        Annotation a;
        a.id = Annotation::newId();
        a.color = m_color;
        a.size = m_brushSize;
        a.opacity = m_brushOpacity;
        m_straightStroke = bool(e->modifiers() & Qt::ShiftModifier);
        m_draftStart = mp;
        m_stabInk = mp;
        switch (m_tool) {
        case Tool::Pencil:
        case Tool::Pen:
        case Tool::Highlighter:
            a.type = "stroke"; a.points = { n };
            a.penStyle = m_tool == Tool::Highlighter ? "highlighter" : m_tool == Tool::Pen ? "pen" : "pencil";
            break;
        case Tool::Line: a.type = "line"; break;
        case Tool::Arrow: a.type = "arrow"; break;
        case Tool::Rect: a.type = "rect"; break;
        default: a.type = "circle"; break;
        }
        if (a.type == "rect" || a.type == "circle") {
            // Item #41 (8): a new shape starts with the fill / corner radius last set in the shape editor.
            const QSettings s;
            a.useBg = s.value("shape/fill", false).toBool();
            a.bgColor = s.value("shape/fillColor").toString();
            a.bgOpacity = std::clamp(s.value("shape/fillOpacity", 1.0).toDouble(), 0.0, 1.0);
            if (a.type == "rect") a.bgRadius = std::max(0.0, s.value("shape/radius", 0.0).toDouble());
        }
        a.x1 = a.x2 = n.x();
        a.y1 = a.y2 = n.y();
        m_draft = a;
        m_drag = Drag::Draw;
        update();
        break;
    }
    case Tool::Text: {
        const QString hit = hitItem(mp);
        if (Item* i = hit.isEmpty() ? nullptr : findItem(hit); i && i->annotation.type == "text") {
            beginTextEdit(i->annotation, false);
            break;
        }
        Annotation a;
        a.id = Annotation::newId();
        a.type = "text";
        a.color = m_color;
        a.opacity = m_brushOpacity;
        a.fontSize = m_textSize;
        a.bgRadius = QSettings().value("text/bgRadius", -1.0).toDouble();
        if (!(a.bgRadius >= 0.0)) a.bgRadius = -1.0;
        a.x = n.x();
        a.y = n.y();
        beginTextEdit(a, true);
        break;
    }
    case Tool::Eraser:
        m_drag = Drag::Erase;
        emit eraseBegin();
        emit eraseAt(mp, (m_eraserSize / 2) / annoScale());
        break;
    case Tool::Track: {
        const QString id = hitTrack(e->position());
        if (!id.isEmpty()) {
            m_dragTrack = id;
            m_drag = Drag::TrackMove;
            m_selectedTrack = id;
            emit trackSelected(id);
        } else {
            emit trackPlaced(n);
        }
        update();
        break;
    }
    case Tool::Select: {
        const Gizmo g = gizmo();
        const QTransform xf = annoXf();
        Drag mode = Drag::None;
        m_resizeHandle = -1;
        QPointF radiusAt;
        if (g.valid) {
            if (dist(xf.map(g.rotateHandle), e->position()) < kHandle + 2) mode = Drag::Rotate;
            else if (radiusHandle(g, &radiusAt) && dist(xf.map(radiusAt), e->position()) < kHandle + 1) mode = Drag::Radius;
            else
                for (int i = 0; i < 8; ++i) {
                    const QPointF c = i < 4 ? g.box[i] : (g.box[i-4] + g.box[(i-3)%4])/2;
                    if (dist(xf.map(c), e->position()) < kHandle + 2) {
                        mode = Drag::Scale;
                        m_resizeHandle = i;
                        break;
                    }
                }
        }
        if (mode == Drag::None && m_showTracks) {
            const QString trackId = hitTrack(e->position());
            if (!trackId.isEmpty()) {
                if (!(e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier))) clearSelection();
                m_selectedTrack = trackId;
                m_dragTrack = trackId;
                m_drag = Drag::TrackMove;
                emit trackSelected(trackId);
                update();
                break;
            }
        }
        if (mode == Drag::None) {
            const QString hit = hitItem(mp);
            const bool shift = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
            if (!hit.isEmpty()) {
                if (shift) {
                    if (m_sel.contains(hit)) m_sel.remove(hit); else m_sel.insert(hit);
                } else if (!m_sel.contains(hit)) {
                    m_sel = { hit };
                }
                emit selectionChanged(m_sel.size());
                mode = m_sel.contains(hit) ? Drag::Move : Drag::None;
                if (!shift && !m_selectedTrack.isEmpty()) {
                    m_selectedTrack.clear();
                    emit trackSelected(QString());
                }
            } else if (g.valid && m_sel.size() > 1 && xf.map(g.box).containsPoint(e->position(), Qt::OddEvenFill) && !shift) {
                mode = Drag::Move;
            } else {
                if (!shift) clearSelection();
                if (!m_selectedTrack.isEmpty()) {
                    m_selectedTrack.clear();
                    emit trackSelected(QString());
                }
                m_marqueeAdd = shift;
                m_marquee = QRectF(mp, mp);
                mode = Drag::Marquee;
            }
        }
        if (mode == Drag::Move || mode == Drag::Scale || mode == Drag::Rotate || mode == Drag::Radius) {
            m_dragOrig.clear();
            for (const Item& i : items())
                if (m_sel.contains(i.annotation.id) && !i.annotation.locked) m_dragOrig.insert(i.annotation.id, i.annotation);
            m_gizmoCenter = g.valid ? g.center : mp;
            if (g.valid) {
                const QPointF dx = g.box[1] - g.box[0], dy = g.box[3] - g.box[0];
                m_scaleAxisX = dx / std::max(1e-6, std::hypot(dx.x(), dx.y()));
                m_scaleAxisY = dy / std::max(1e-6, std::hypot(dy.x(), dy.y()));
                m_anchorHandle = oppositeHandle(m_resizeHandle);
                m_scaleAnchor = m_anchorHandle >= 0 ? handlePoint(g.box, m_anchorHandle) : g.center;
            }
            if (mode != Drag::Move && !g.valid) mode = Drag::None;
        }
        m_drag = mode;
        update();
        break;
    }
    }
}

void Viewport::mouseMoveEvent(QMouseEvent* e)
{
    const QPointF pos = e->position();
    m_hover = pos;
    const QPointF mp = widgetToAnno(pos);
    switch (m_drag) {
    case Drag::Pan:
        m_pan += pos - m_lastMouse;
        m_lastMouse = pos;
        wrapCursor(pos);
        update();
        return;
    case Drag::Scrub: {
        // 6 px per frame; Shift for 1 frame per 18 px when lining up exact frames.
        const double pxPerFrame = (e->modifiers() & Qt::ShiftModifier) ? 18.0 : 6.0;
        m_scrubAcc += (pos.x() - m_lastMouse.x()) / pxPerFrame;
        m_lastMouse = pos;
        wrapCursor(pos);
        const int frames = int(m_scrubAcc);
        if (frames != 0) {
            m_scrubAcc -= frames;
            emit scrubBy(frames);
        }
        return;
    }
    case Drag::Wipe:
        m_wipe = std::clamp(widgetToMedia(pos).x() / m_media.width(), 0.0, 1.0);
        update();
        return;
    case Drag::Draw:
        updateDraft(mp, e->modifiers());
        update();
        return;
    case Drag::Erase:
        emit eraseAt(mp, (m_eraserSize / 2) / annoScale());
        update();
        return;
    case Drag::Move:
    case Drag::Scale:
    case Drag::Rotate:
    case Drag::Radius:
        applyDrag(mp, e->modifiers());
        update();
        return;
    case Drag::Marquee:
        m_marquee = QRectF(m_pressMedia, mp).normalized();
        update();
        return;
    case Drag::TrackMove:
        for (Track& t : m_tracks)
            if (t.id == m_dragTrack) t.points[m_trackFrame] = toNormalized(mp);
        m_dragChanged = true;
        update();
        return;
    case Drag::None: break;
    }
    m_lastMouse = pos;
    {
        // Item #41 (9)(10): a "+" cursor over an empty compare pane and the corner / edge zones.
        const int hot = compareHotAt(pos);
        if (hot != m_compareHot) {
            const bool was = m_compareHot >= 0;
            m_compareHot = hot;
            if (hot < 0 && was) setCursor(m_tool == Tool::Select ? Qt::ArrowCursor : m_tool == Tool::Text ? Qt::IBeamCursor : Qt::CrossCursor);
            update();
        }
        if (hot >= 0) {
            setCursor(plusCursor());
            return;
        }
    }
    if (nearWipe(pos))
        setCursor(Qt::SplitHCursor);
    else if (m_tool == Tool::Select)
        updateHoverCursor(pos);
    else if (cursor().shape() == Qt::SplitHCursor)
        setTool(m_tool);
    if (m_tool == Tool::Eraser) update();
}

// Endless drag: when the cursor reaches the edge of its screen, jump it to the opposite edge
// and continue measuring from there (like Maya / Blender value drags).
void Viewport::wrapCursor(const QPointF& localPos)
{
    if (m_drag == Drag::Scrub && !m_endlessScrubbing) return;
    const QPoint g = mapToGlobal(localPos.toPoint());
    QScreen* s = QGuiApplication::screenAt(g);
    if (!s) return;
    const QRect r = s->geometry();
    constexpr int edge = 3, inset = 40;
    QPoint ng = g;
    if (g.x() <= r.left() + edge) ng.setX(r.right() - inset);
    else if (g.x() >= r.right() - edge) ng.setX(r.left() + inset);
    if (g.y() <= r.top() + edge) ng.setY(r.bottom() - inset);
    else if (g.y() >= r.bottom() - edge) ng.setY(r.top() + inset);
    if (ng == g) return;
    QCursor::setPos(ng);
    m_lastMouse = mapFromGlobal(ng);
}

void Viewport::mouseReleaseEvent(QMouseEvent* e)
{
    const Drag drag = m_drag;
    m_drag = Drag::None;
    const QPointF mp = widgetToAnno(e->position());
    switch (drag) {
    case Drag::Pan:
    case Drag::Scrub:
        setTool(m_tool);
        break;
    case Drag::Erase:
        emit eraseEnd();
        break;
    case Drag::Draw:
        if (m_draft) {
            updateDraft(mp, e->modifiers(), true);
            Annotation a = shapedDraft();
            m_draft.reset();
            const QRectF box = AnnotationPainter::boundingBox(a, QSizeF(annoMedia()));
            const bool meaningful = a.type == "stroke" || box.width() > 12 || box.height() > 12;
            if (meaningful) {
                emit annotationCreated(a);
                // Item #41 (8): a new shape opens its editor, like a new text does.
                if (a.type != "stroke") editShape(a.id);
            }
        }
        break;
    case Drag::Move:
    case Drag::Scale:
    case Drag::Rotate:
    case Drag::Radius:
        if (m_dragChanged) {
            QVector<Annotation> changed;
            for (auto it = m_dragOrig.constBegin(); it != m_dragOrig.constEnd(); ++it)
                if (Item* i = findItem(it.key())) changed << i->annotation;
            if (!changed.isEmpty()) emit annotationsEdited(changed);
        }
        m_dragOrig.clear();
        break;
    case Drag::Marquee: {
        const QSizeF m(annoMedia());
        if (!m_marqueeAdd) m_sel.clear();
        if (m_marquee.width() * annoScale() > 3 || m_marquee.height() * annoScale() > 3)
            for (const Item& i : items())
                if (!i.annotation.locked && AnnotationPainter::outline(i.annotation, m).boundingRect().intersects(m_marquee))
                    m_sel.insert(i.annotation.id);
        emit selectionChanged(m_sel.size());
        break;
    }
    case Drag::TrackMove:
        if (m_dragChanged) emit trackMoved(m_dragTrack, toNormalized(mp));
        m_dragTrack.clear();
        break;
    default: break;
    }
    updateHoverCursor(e->position());
    update();
}

void Viewport::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || (m_tool != Tool::Select && m_tool != Tool::Text)) return;
    pickSide(e->position());
    const QString hit = hitItem(widgetToAnno(e->position()));
    if (Item* i = hit.isEmpty() ? nullptr : findItem(hit); i && i->annotation.type == "text") {
        m_drag = Drag::None;
        beginTextEdit(i->annotation, false);
    } else if (i && m_tool == Tool::Select) {
        m_drag = Drag::None;
        editShape(i->annotation.id);  // rectangles, ellipses, lines and arrows (Item #41 (8))
    }
}

bool Viewport::event(QEvent* e)
{
    switch (e->type()) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd:
    case QEvent::TouchCancel: {
        auto* te = static_cast<QTouchEvent*>(e);
        if (te->device() && te->device()->type() != QInputDevice::DeviceType::TouchScreen) break;
        handleTouch(te);
        e->accept();
        return true;
    }
    default:
        break;
    }
    return QOpenGLWidget::event(e);
}

void Viewport::cancelTouchAction()
{
    m_longPress->stop();
    // Undo what the first finger started before it turned into a gesture.
    if (m_drag == Drag::Move || m_drag == Drag::Scale || m_drag == Drag::Rotate || m_drag == Drag::Radius)
        for (auto it = m_dragOrig.begin(); it != m_dragOrig.end(); ++it)
            if (Item* item = findItem(it.key())) item->annotation = it.value();
    if (m_drag == Drag::Erase) emit eraseEnd();
    m_draft.reset();
    m_drag = Drag::None;
    m_marquee = QRectF();
    unsetCursor();
    update();
}

void Viewport::handleTouch(QTouchEvent* e)
{
    const QList<QEventPoint>& pts = e->points();
    int down = 0;
    for (const QEventPoint& p : pts)
        if (p.state() != QEventPoint::Released) ++down;
    if (e->type() == QEvent::TouchCancel) {
        if (m_touch == TouchMode::Single) cancelTouchAction();
        m_touch = TouchMode::None;
        return;
    }

    // Two or more fingers: pan and pinch-zoom around their centre; three fingers scrub.
    if (down >= 2 || m_touch == TouchMode::Gesture) {
        if (m_touch == TouchMode::Single) cancelTouchAction();
        if (m_touch != TouchMode::Gesture) {
            m_touch = TouchMode::Gesture;
            m_touchDist = 0;
            m_touchScrub = 0;
        }
        if (down >= 2) {
            const QPointF a = pts[0].position(), b = pts[1].position();
            const QPointF c = (a + b) / 2;
            const double d = std::max(1.0, QLineF(a, b).length());
            if (m_touchDist > 0) {
                if (down >= 3) {
                    m_touchScrub += (c.x() - m_touchCenter.x()) / 10.0;
                    const int frames = int(m_touchScrub);
                    if (frames != 0) {
                        m_touchScrub -= frames;
                        emit scrubBy(frames);
                    }
                } else {
                    const QPointF anchor = widgetToMedia(m_touchCenter);
                    m_zoom = std::clamp(m_zoom * d / m_touchDist, 0.02, 64.0);
                    m_pan += c - mediaToWidget().map(anchor);
                    positionTextEditor();
                    emit zoomChanged(displayScale());
                    update();
                }
            }
            m_touchDist = d;
            m_touchCenter = c;
        }
        if (down == 0) m_touch = TouchMode::None;
        return;
    }

    const QEventPoint& p = pts.first();
    const QPointF pos = p.position();
    const bool drawTool = m_tool == Tool::Pencil || m_tool == Tool::Pen || m_tool == Tool::Highlighter || m_tool == Tool::Eraser;
    if (e->type() == QEvent::TouchBegin) {
        m_touchStart = pos;
        // With a pen in use, a resting palm or finger moves the picture instead of drawing.
        m_touch = (m_penOnly && m_penSeen && drawTool) ? TouchMode::Pan : TouchMode::Single;
        if (m_touch == TouchMode::Single) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            const bool doubleTap = now - m_lastTapMs < 350 && QLineF(pos, m_lastTapPos).length() < 24;
            m_lastTapMs = now;
            m_lastTapPos = pos;
            QMouseEvent me(QEvent::MouseButtonPress, pos, p.globalPosition(), Qt::LeftButton, Qt::LeftButton, e->modifiers());
            if (doubleTap) {
                QMouseEvent dbl(QEvent::MouseButtonDblClick, pos, p.globalPosition(), Qt::LeftButton, Qt::LeftButton, e->modifiers());
                mouseDoubleClickEvent(&dbl);
            } else {
                mousePressEvent(&me);
                m_longPress->start();
            }
        }
        return;
    }
    if (m_touch == TouchMode::Pan) {
        m_pan += pos - p.lastPosition();
        positionTextEditor();
        update();
        if (e->type() == QEvent::TouchEnd) m_touch = TouchMode::None;
        return;
    }
    if (m_touch != TouchMode::Single) return;
    if (QLineF(pos, m_touchStart).length() > 12) m_longPress->stop();
    if (e->type() == QEvent::TouchUpdate) {
        QMouseEvent me(QEvent::MouseMove, pos, p.globalPosition(), Qt::NoButton, Qt::LeftButton, e->modifiers());
        mouseMoveEvent(&me);
    } else if (e->type() == QEvent::TouchEnd) {
        m_longPress->stop();
        QMouseEvent me(QEvent::MouseButtonRelease, pos, p.globalPosition(), Qt::LeftButton, Qt::NoButton, e->modifiers());
        mouseReleaseEvent(&me);
        m_touch = TouchMode::None;
    }
}

void Viewport::tabletEvent(QTabletEvent* e)
{
    m_penSeen = true;
    // All three freehand styles use pressure. Everything else falls through to the synthesized mouse events.
    if ((m_tool != Tool::Pencil && m_tool != Tool::Pen && m_tool != Tool::Highlighter) || !m_a.frame || e->pointerType() == QPointingDevice::PointerType::Eraser) {
        e->ignore();
        return;
    }
    const QPointF pos = e->position();
    if (e->type() == QEvent::TabletPress) pickSide(pos);
    const QPointF mp = widgetToAnno(pos);
    const float pressure = PenShaping::shapePressure(float(std::clamp(e->pressure(), 0.0, 1.0)), m_pen);
    m_hover = pos;
    switch (e->type()) {
    case QEvent::TabletPress: {
        if (e->button() != Qt::LeftButton) {
            e->ignore();
            return;
        }
        emit editStarted();
        if (isEditingText()) finishTextEdit(true);
        finishShapeEdit(true);
        setFocus();
        Annotation a;
        a.id = Annotation::newId();
        a.type = "stroke";
        a.penStyle = m_tool == Tool::Highlighter ? "highlighter" : m_tool == Tool::Pen ? "pen" : "pencil";
        a.color = m_color;
        a.size = m_brushSize;
        a.opacity = m_brushOpacity;
        a.points = { toNormalized(mp) };
        a.pressures = { pressure };
        m_straightStroke = bool(e->modifiers() & Qt::ShiftModifier);
        m_draftStart = mp;
        m_stabInk = mp;
        m_draft = a;
        m_drag = Drag::Draw;
        m_tabletStroke = true;
        update();
        break;
    }
    case QEvent::TabletMove:
        if (m_drag == Drag::Draw && m_tabletStroke && m_draft) {
            m_straightStroke = m_straightStroke || bool(e->modifiers() & Qt::ShiftModifier);
            QPointF n = toNormalized(mp);
            if (m_pen.stabilizer > 0 && !m_straightStroke) {
                m_stabInk = PenShaping::stabilize(m_stabInk, mp, PenShaping::stringLengthPx(m_pen.stabilizer) / std::max(1e-6, annoScale()));
                n = toNormalized(m_stabInk);
            }
            if (m_straightStroke) {
                m_draft->points = {toNormalized(m_draftStart), n};
                m_draft->pressures = {m_draft->pressures.first(), pressure};
                update(); break;
            }
            const QPointF last = m_draft->points.last();
            const double d = std::hypot((n.x() - last.x()) * annoMedia().width(), (n.y() - last.y()) * annoMedia().height());
            if (d >= 0.6) {
                m_draft->points.append(n);
                m_draft->pressures.append(pressure);
            } else {
                m_draft->pressures.last() = std::max(m_draft->pressures.last(), pressure);
            }
            update();
        }
        break;
    case QEvent::TabletRelease:
        if (m_drag == Drag::Draw && m_tabletStroke && m_draft) {
            if (m_straightStroke || (e->modifiers() & Qt::ShiftModifier)) {
                m_straightStroke = true;
                m_draft->points = {toNormalized(m_draftStart), toNormalized(mp)};
                m_draft->pressures = {m_draft->pressures.first(), m_draft->pressures.last()};
            } else if (m_pen.stabilizer > 0) {
                // Finish the stabilized line where the pen was lifted.
                const QPointF n = toNormalized(mp);
                const QPointF last = m_draft->points.last();
                if (std::hypot((n.x() - last.x()) * annoMedia().width(), (n.y() - last.y()) * annoMedia().height()) >= 0.6) {
                    m_draft->points.append(n);
                    m_draft->pressures.append(m_draft->pressures.last());
                }
            }
            Annotation a = shapedDraft();
            m_draft.reset();
            m_drag = Drag::None;
            m_tabletStroke = false;
            emit annotationCreated(a);
            update();
        }
        break;
    default: break;
    }
    e->accept();
}

void Viewport::contextMenuEvent(QContextMenuEvent* e)
{
    if (m_drag != Drag::None || !m_a.frame) return;
    if (isEditingText()) finishTextEdit(true);
    finishShapeEdit(true);
    const QPointF pos = e->pos();
    pickSide(pos);
    QString track = m_showTracks ? hitTrack(pos) : QString();
    QString note;
    if (track.isEmpty() && m_showAnnotations) {
        note = hitItem(widgetToAnno(pos), true);
        // Right-clicking an unselected note selects just that note, as in most editors.
        if (!note.isEmpty() && !m_sel.contains(note)) {
            const Item* i = findItem(note);
            if (i && !i->annotation.locked) setSelection({ note });
        }
    }
    if (!track.isEmpty()) {
        m_selectedTrack = track;
        emit trackSelected(track);
        update();
    }
    emit contextMenuAt(e->globalPos(), note, track);
}

void Viewport::wheelEvent(QWheelEvent* e)
{
    const QPointF pos = e->position();
    const QPointF anchor = widgetToMedia(pos);
    const double factor = std::pow(1.0015, e->angleDelta().y());
    m_zoom = std::clamp(m_zoom * factor, 0.02, 64.0);
    m_pan += pos - mediaToWidget().map(anchor);
    positionTextEditor();
    emit zoomChanged(displayScale());
    update();
}

void Viewport::keyPressEvent(QKeyEvent* e)
{
    if (isEditingShape() && (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)) {
        finishShapeEdit(e->key() != Qt::Key_Escape);
        return;
    }
    if (e->key() == Qt::Key_Escape) {
        m_draft.reset();
        clearSelection();
        update();
        return;
    }
    QOpenGLWidget::keyPressEvent(e);
}

void Viewport::dragEnterEvent(QDragEnterEvent* e)
{
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void Viewport::dropEvent(QDropEvent* e)
{
    QStringList paths;
    for (const QUrl& url : e->mimeData()->urls())
        if (url.isLocalFile()) paths << url.toLocalFile();
    if (!paths.isEmpty()) { e->acceptProposedAction(); emit filesDropped(paths); }
}

QRectF Viewport::compareSlotWidgetRect(int slot) const
{
    const QTransform xf = mediaToWidget();
    const QSizeF cell(m_media);
    switch (m_compare) {
    case CompareMode::Off: return slot == 0 ? xf.mapRect(QRectF(QPointF(0, 0), cell)) : QRectF();
    case CompareMode::Grid:
        return xf.mapRect(QRectF(QPointF(slot % 2 ? cell.width() : 0, slot / 2 ? cell.height() : 0), cell));
    case CompareMode::SideBySide:
    case CompareMode::TopBottom:
        if (slot > 1) return {};
        return xf.mapRect(slot == 0 ? QRectF(QPointF(0, 0), cell) : compareRect());
    case CompareMode::Wipe:
        if (slot == 1) return xf.mapRect(QRectF(QPointF(cell.width() * m_wipe, 0), QPointF(cell.width(), cell.height())));
        return slot == 0 ? xf.mapRect(QRectF(QPointF(0, 0), cell)) : QRectF();
    case CompareMode::Blend: return slot <= 1 ? xf.mapRect(QRectF(QPointF(0, 0), cell)) : QRectF();
    }
    return {};
}

bool Viewport::compareSlotEmpty(int slot) const
{
    if (m_compare == CompareMode::Off) return false;
    switch (slot) {
    case 0: return !m_a.frame;
    case 1: return !m_b.frame && (m_a.frame || m_compare != CompareMode::Blend);
    case 2: case 3: return m_compare == CompareMode::Grid && !m_extra[slot - 2].frame;
    }
    return false;
}

int Viewport::compareHotAt(const QPointF& pos) const
{
    if (m_compare == CompareMode::Off) return -1;
    const bool wholeCell = m_compare == CompareMode::SideBySide || m_compare == CompareMode::TopBottom || m_compare == CompareMode::Grid;
    for (int slot = 0; slot < 4; ++slot) {
        if (!compareSlotEmpty(slot)) continue;
        const QRectF cell = compareSlotWidgetRect(slot);
        if (cell.isEmpty()) continue;
        if (wholeCell ? cell.adjusted(8, 8, -8, -8).contains(pos) : dist(cell.center(), pos) <= 30) return slot;
    }
    // Blender-like: the corners of the viewer and the outer right / bottom edges of the layout add
    // one more compare window (the 2 x 2 grid), while it still has room for one.
    if (m_compare == CompareMode::Grid) return -1;
    const QRectF all = mediaToWidget().mapRect(QRectF(QPointF(0, 0), virtualSize()));
    constexpr double corner = 28, band = 7;
    const QRectF w(rect());
    for (const QPointF& c : { w.topLeft(), w.topRight(), w.bottomLeft(), w.bottomRight() })
        if (std::abs(pos.x() - c.x()) < corner && std::abs(pos.y() - c.y()) < corner) return kCompareSplit;
    if (std::abs(pos.x() - all.right()) < band && pos.y() > all.top() && pos.y() < all.bottom()) return kCompareSplit;
    if (std::abs(pos.y() - all.bottom()) < band && pos.x() > all.left() && pos.x() < all.right()) return kCompareSplit;
    return -1;
}

void Viewport::leaveEvent(QEvent*)
{
    if (m_compareHot >= 0) {
        m_compareHot = -1;
        setCursor(m_tool == Tool::Select ? Qt::ArrowCursor : m_tool == Tool::Text ? Qt::IBeamCursor : Qt::CrossCursor);
    }
    m_hover = { -1, -1 };
    update();
}
