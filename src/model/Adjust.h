#pragma once
// Non-destructive picture adjustments of a timeline clip (1.2.9), stacked like layer styles (fx):
// each one can be switched off on its own, has an overall amount (0..1) and its own values, and
// they apply top to bottom. The source file is never changed.
//
// The same maths runs on the GPU (Viewport's fragment shader, applyAdjust) and on the CPU
// (export, tests): keep adjust::applyRgb and the shader in step.
//
// Saved in the clip's JSON as  "adjust": { "bypass": false, "stack": [ { "id", "kind", "on",
// "amount", <values>, "amountKeys": [[sourceFrame, amount], ...] } ] }. Kinds are strings; a kind
// this version does not know is kept as it was read (round trip) and ignored.
//
// Amount keyframes (stage 3) are in source frames, so they stay with the picture when the clip is
// trimmed, split or moved; between keys the amount is interpolated linearly, outside them held.
//
// Stage 4: a source can have its own stack too (applied first, then the clip's: combined()), and
// three layer styles draw around the picture's rectangle, behind it: drop shadow, outer glow and
// stroke. The viewer draws every picture as an opaque rectangle, so the styles are worked out from
// the signed distance to that rectangle, in canvas pixels; styleCoverage is mirrored by the
// viewer's style shader (Viewport.cpp, kStyleFragmentShader). Styles use `amount` as their opacity.

#include <QColor>
#include <QImage>
#include <QPainter>
#include <QRectF>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <QSettings>
#include <QStringList>
#include <QString>
#include <QUuid>
#include <QVector>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <climits>

struct Adjustment {
    enum class Kind { Unknown = 0, Exposure = 1, BrightnessContrast = 2, Saturation = 3, Opacity = 4,
                      Levels = 5, Gamma = 6, Hue = 7, ColorBalance = 8, Invert = 9, Grayscale = 10,
                      DropShadow = 11, Stroke = 12, OuterGlow = 13 };
    QString id;
    Kind kind = Kind::Unknown;
    bool enabled = true;
    double amount = 1.0;                   // how much of the effect is used, 0..1
    std::array<double, 4> p{ 0, 0, 0, 0 };  // values, see adjust::paramInfo
    QJsonObject unknown;                   // as read, for a kind this version does not know
    std::map<int, double> amountKeys;      // source frame -> amount; empty = `amount` everywhere
    QColor color;                          // layer styles only
    bool operator==(const Adjustment&) const = default;
};

struct AdjustStack {
    bool bypass = false;  // every adjustment off at once (before / after)
    QVector<Adjustment> items;
    bool operator==(const AdjustStack&) const = default;
    bool isEmpty() const { return items.isEmpty(); }
};

namespace adjust {

constexpr int kMaxItems = 8;   // per stack (a source's, a clip's)
constexpr int kMaxSlots = 16;  // the shader's slot count: a source's stack + its clip's

struct ParamInfo {
    const char* key;      // JSON name
    const char* en;
    const char* ko;
    double min, max, def;
    double uiScale;       // shown value = value * uiScale (percent sliders)
    int decimals = 0;     // decimals of the shown value
};

inline QString kindKey(Adjustment::Kind k)
{
    switch (k) {
    case Adjustment::Kind::Exposure: return QStringLiteral("exposure");
    case Adjustment::Kind::BrightnessContrast: return QStringLiteral("brightnessContrast");
    case Adjustment::Kind::Saturation: return QStringLiteral("saturation");
    case Adjustment::Kind::Opacity: return QStringLiteral("opacity");
    case Adjustment::Kind::Levels: return QStringLiteral("levels");
    case Adjustment::Kind::Gamma: return QStringLiteral("gamma");
    case Adjustment::Kind::Hue: return QStringLiteral("hue");
    case Adjustment::Kind::ColorBalance: return QStringLiteral("colorBalance");
    case Adjustment::Kind::Invert: return QStringLiteral("invert");
    case Adjustment::Kind::Grayscale: return QStringLiteral("grayscale");
    case Adjustment::Kind::DropShadow: return QStringLiteral("dropShadow");
    case Adjustment::Kind::Stroke: return QStringLiteral("stroke");
    case Adjustment::Kind::OuterGlow: return QStringLiteral("outerGlow");
    default: return QString();
    }
}

inline Adjustment::Kind kindOf(const QString& key)
{
    for (int i = 1; i <= int(Adjustment::Kind::OuterGlow); ++i)
        if (kindKey(Adjustment::Kind(i)) == key) return Adjustment::Kind(i);
    return Adjustment::Kind::Unknown;
}

inline QVector<Adjustment::Kind> kinds()
{
    return { Adjustment::Kind::BrightnessContrast, Adjustment::Kind::Exposure, Adjustment::Kind::Levels,
             Adjustment::Kind::Gamma, Adjustment::Kind::Saturation, Adjustment::Kind::Hue,
             Adjustment::Kind::ColorBalance, Adjustment::Kind::Grayscale, Adjustment::Kind::Invert,
             Adjustment::Kind::Opacity,
             Adjustment::Kind::DropShadow, Adjustment::Kind::OuterGlow, Adjustment::Kind::Stroke };
}

// Layer styles: drawn around the picture, behind it (not a change of its pixels).
inline bool isStyle(Adjustment::Kind k)
{
    return k == Adjustment::Kind::DropShadow || k == Adjustment::Kind::Stroke || k == Adjustment::Kind::OuterGlow;
}

inline QVector<ParamInfo> paramInfo(Adjustment::Kind k)
{
    switch (k) {
    case Adjustment::Kind::Exposure: return { { "stops", "Exposure (stops)", "노출 (스톱)", -4, 4, 0, 1, 2 } };
    case Adjustment::Kind::BrightnessContrast:
        return { { "brightness", "Brightness", "밝기", -1, 1, 0, 100 }, { "contrast", "Contrast", "대비", -1, 1, 0, 100 } };
    case Adjustment::Kind::Saturation: return { { "saturation", "Saturation", "채도", -1, 1, 0, 100 } };
    case Adjustment::Kind::Opacity: return { { "opacity", "Opacity", "불투명도", 0, 1, 1, 100 } };
    case Adjustment::Kind::Levels:
        return { { "inBlack", "Input black", "입력 검정", 0, 1, 0, 255 }, { "inWhite", "Input white", "입력 흰색", 0, 1, 1, 255 },
                 { "outBlack", "Output black", "출력 검정", 0, 1, 0, 255 }, { "outWhite", "Output white", "출력 흰색", 0, 1, 1, 255 } };
    case Adjustment::Kind::Gamma: return { { "gamma", "Gamma", "감마", 0.2, 5, 1, 1, 2 } };
    case Adjustment::Kind::Hue: return { { "hue", "Hue (degrees)", "색조 (도)", -180, 180, 0, 1 } };
    case Adjustment::Kind::ColorBalance:
        return { { "red", "Red", "빨강", -1, 1, 0, 100 }, { "green", "Green", "초록", -1, 1, 0, 100 }, { "blue", "Blue", "파랑", -1, 1, 0, 100 } };
    case Adjustment::Kind::DropShadow:
        return { { "distance", "Distance (px)", "거리 (px)", 0, 400, 16, 1 }, { "angle", "Angle (light, degrees)", "각도 (빛, 도)", -180, 180, 120, 1 },
                 { "size", "Size (px)", "크기 (px)", 0, 200, 20, 1 }, { "spread", "Spread", "스프레드", 0, 1, 0, 100 } };
    case Adjustment::Kind::Stroke: return { { "size", "Size (px)", "크기 (px)", 1, 100, 4, 1 } };
    case Adjustment::Kind::OuterGlow:
        return { { "size", "Size (px)", "크기 (px)", 0, 200, 30, 1 }, { "spread", "Spread", "스프레드", 0, 1, 0, 100 } };
    default: return {};  // invert, grayscale: amount only
    }
}

inline Adjustment make(Adjustment::Kind k)
{
    Adjustment a;
    a.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    a.kind = k;
    const QVector<ParamInfo> info = paramInfo(k);
    for (int i = 0; i < info.size() && i < 4; ++i) a.p[size_t(i)] = info[i].def;
    if (k == Adjustment::Kind::DropShadow) { a.amount = 0.75; a.color = QColor(0, 0, 0); }
    if (k == Adjustment::Kind::OuterGlow) { a.amount = 0.75; a.color = QColor(255, 255, 190); }
    if (k == Adjustment::Kind::Stroke) a.color = QColor(255, 255, 255);
    return a;
}

inline bool isColour(Adjustment::Kind k)
{
    return k != Adjustment::Kind::Unknown && k != Adjustment::Kind::Opacity && !isStyle(k);
}

// A source's stack, then its clip's: what a timeline picture gets. Each side's bypass switches
// off only its own adjustments.
inline AdjustStack combined(const AdjustStack& source, const AdjustStack& clip)
{
    AdjustStack out;
    if (!source.bypass) out.items += source.items;
    if (!clip.bypass) out.items += clip.items;
    return out;
}

// Amount at a source frame: keys interpolated linearly, held before the first / after the last.
inline double amountAt(const Adjustment& a, int64_t frame)
{
    if (a.amountKeys.empty()) return a.amount;
    auto hi = a.amountKeys.lower_bound(int(std::clamp<int64_t>(frame, INT_MIN, INT_MAX)));
    if (hi == a.amountKeys.end()) return a.amountKeys.rbegin()->second;
    if (hi == a.amountKeys.begin() || hi->first == frame) return hi->second;
    const auto lo = std::prev(hi);
    const double k = double(frame - lo->first) / double(hi->first - lo->first);
    return lo->second + (hi->second - lo->second) * k;
}

// The stack as it applies at one source frame: keyed amounts resolved, keys dropped.
inline AdjustStack at(const AdjustStack& s, int64_t frame)
{
    AdjustStack out = s;
    for (Adjustment& a : out.items) {
        if (a.amountKeys.empty()) continue;
        a.amount = std::clamp(amountAt(a, frame), 0.0, 1.0);
        a.amountKeys.clear();
    }
    return out;
}

inline bool keyed(const AdjustStack& s)
{
    return std::any_of(s.items.cbegin(), s.items.cend(), [](const Adjustment& a) { return !a.amountKeys.empty(); });
}

// What actually changes the picture: not bypassed, switched on, amount > 0, a known kind.
inline bool live(const AdjustStack& s, const Adjustment& a)
{
    return !s.bypass && a.enabled && (a.amount > 0.0 || !a.amountKeys.empty()) && a.kind != Adjustment::Kind::Unknown;
}

// Opacity adjustments multiply the clip's own opacity (they change how it is composited).
inline double opacityFactor(const AdjustStack& s)
{
    double f = 1.0;
    for (const Adjustment& a : s.items)
        if (live(s, a) && a.kind == Adjustment::Kind::Opacity)
            f *= 1.0 + (std::clamp(a.p[0], 0.0, 1.0) - 1.0) * std::clamp(a.amount, 0.0, 1.0);
    return f;
}

inline bool changesColour(const AdjustStack& s)
{
    return std::any_of(s.items.cbegin(), s.items.cend(), [&](const Adjustment& a) { return live(s, a) && isColour(a.kind); });
}

// Shader slots: the live colour adjustments in order. kind = Kind as int, p = values, amount.
struct Slot {
    int kind = 0;
    float p[4] = { 0, 0, 0, 0 };
    float amount = 0;
};
inline QVector<Slot> shaderSlots(const AdjustStack& s)
{
    QVector<Slot> out;
    for (const Adjustment& a : s.items) {
        if (!live(s, a) || !isColour(a.kind) || out.size() >= kMaxSlots) continue;
        Slot slot;
        slot.kind = int(a.kind);
        for (int i = 0; i < 4; ++i) slot.p[i] = float(a.p[size_t(i)]);
        slot.amount = float(std::clamp(a.amount, 0.0, 1.0));
        out << slot;
    }
    return out;
}

// One step on linear 0..1 RGB (display-referred, like the shader). Same formulas as applyAdjust.
inline void applyStep(const Slot& s, float& r, float& g, float& b)
{
    float o[3] = { r, g, b };
    if (s.kind == int(Adjustment::Kind::Exposure)) {
        const float k = std::exp2(s.p[0]);
        for (float& c : o) c *= k;
    } else if (s.kind == int(Adjustment::Kind::BrightnessContrast)) {
        const float k = std::clamp(s.p[1], -1.0f, 1.0f);
        const float f = k >= 0.f ? 1.f / (1.f - 0.95f * k) : 1.f + k;
        for (float& c : o) c = (c - 0.5f) * f + 0.5f + s.p[0];
    } else if (s.kind == int(Adjustment::Kind::Saturation)) {
        const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        for (float& c : o) c = y + (c - y) * (1.f + s.p[0]);
    } else if (s.kind == int(Adjustment::Kind::Levels)) {
        const float span = std::max(s.p[1] - s.p[0], 0.001f);
        for (float& c : o) c = s.p[2] + std::clamp((c - s.p[0]) / span, 0.f, 1.f) * (s.p[3] - s.p[2]);
    } else if (s.kind == int(Adjustment::Kind::Gamma)) {
        const float inv = 1.f / std::max(s.p[0], 0.01f);
        for (float& c : o) c = std::pow(std::max(c, 0.f), inv);
    } else if (s.kind == int(Adjustment::Kind::Hue)) {
        // Rotation about the grey axis (1, 1, 1).
        const float a = s.p[0] * 3.14159265f / 180.f, cs = std::cos(a), sn = std::sin(a);
        const float t = (1.f - cs) / 3.f, q = std::sqrt(1.f / 3.f) * sn;
        o[0] = (cs + t) * r + (t - q) * g + (t + q) * b;
        o[1] = (t + q) * r + (cs + t) * g + (t - q) * b;
        o[2] = (t - q) * r + (t + q) * g + (cs + t) * b;
    } else if (s.kind == int(Adjustment::Kind::ColorBalance)) {
        for (int i = 0; i < 3; ++i) o[i] *= 1.f + s.p[i];
    } else if (s.kind == int(Adjustment::Kind::Invert)) {
        for (float& c : o) c = 1.f - c;
    } else if (s.kind == int(Adjustment::Kind::Grayscale)) {
        const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        for (float& c : o) c = y;
    }
    r = std::clamp(r + (o[0] - r) * s.amount, 0.f, 1.f);
    g = std::clamp(g + (o[1] - g) * s.amount, 0.f, 1.f);
    b = std::clamp(b + (o[2] - b) * s.amount, 0.f, 1.f);
}

inline QRgb applyRgb(const QVector<Slot>& stack, QRgb px)
{
    float r = qRed(px) / 255.f, g = qGreen(px) / 255.f, b = qBlue(px) / 255.f;
    for (const Slot& s : stack) applyStep(s, r, g, b);
    return qRgba(int(std::lround(r * 255.f)), int(std::lround(g * 255.f)), int(std::lround(b * 255.f)), qAlpha(px));
}

// CPU path (export): the colour adjustments of `s` applied to an opaque picture.
inline QImage applied(const QImage& image, const AdjustStack& s)
{
    const QVector<Slot> sl = shaderSlots(s);
    if (sl.isEmpty() || image.isNull()) return image;
    QImage out = image.convertToFormat(QImage::Format_RGB32);
    for (int y = 0; y < out.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < out.width(); ++x) row[x] = applyRgb(sl, row[x]);
    }
    return out;
}

// ---------------------------------------------------------------- layer styles (stage 4)
inline bool hasStyles(const AdjustStack& s)
{
    return std::any_of(s.items.cbegin(), s.items.cend(), [&](const Adjustment& a) { return live(s, a) && isStyle(a.kind); });
}

// The live styles in drawing order (bottom first, like Photoshop): shadows, glows, strokes.
inline QVector<Adjustment> styles(const AdjustStack& s)
{
    QVector<Adjustment> out;
    for (Adjustment::Kind k : { Adjustment::Kind::DropShadow, Adjustment::Kind::OuterGlow, Adjustment::Kind::Stroke })
        for (const Adjustment& a : s.items)
            if (a.kind == k && live(s, a) && a.amount > 0.0) out << a;
    return out;
}

// Where a drop shadow is moved: `angle` is where the light comes from (90 = above).
inline QPointF shadowOffset(const Adjustment& a)
{
    const double rad = a.p[1] * 3.14159265358979 / 180.0;
    return QPointF(-std::cos(rad) * a.p[0], std::sin(rad) * a.p[0]);
}

// How far outside the picture's rectangle a style draws (canvas pixels).
inline QRectF styleBounds(const Adjustment& a, const QRectF& rect)
{
    if (a.kind == Adjustment::Kind::Stroke) return rect.adjusted(-a.p[0] - 1, -a.p[0] - 1, a.p[0] + 1, a.p[0] + 1);
    if (a.kind == Adjustment::Kind::OuterGlow) return rect.adjusted(-a.p[0] - 1, -a.p[0] - 1, a.p[0] + 1, a.p[0] + 1);
    if (a.kind == Adjustment::Kind::DropShadow) {
        const double reach = a.p[2] + 1;
        return rect.translated(shadowOffset(a)).adjusted(-reach, -reach, reach, reach);
    }
    return {};
}

// Signed distance from p to the rectangle's edge: negative inside.
inline float boxDistance(float px, float py, float cx, float cy, float hw, float hh)
{
    const float qx = std::abs(px - cx) - hw, qy = std::abs(py - cy) - hh;
    const float ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f);
}
inline float falloff(float d, float edge, float width)
{
    const float t = std::clamp((d - edge) / width, 0.f, 1.f);
    return 1.f - t * t * (3.f - 2.f * t);
}

// Coverage (0..1) of a style at canvas point (px, py) for a picture filling `rect`. Mirrored in
// kStyleFragmentShader: keep both in step. The picture itself knocks the style out (it is drawn
// on top, but may be see-through).
inline float styleCoverage(int kind, const float p[4], float offX, float offY, float px, float py,
                           float cx, float cy, float hw, float hh)
{
    const float d = boxDistance(px, py, cx, cy, hw, hh);
    const float knock = d >= 0.f ? 1.f : 0.f;  // the picture's own edge is hard: no see-through seam
    float cov = 0.f;
    if (kind == int(Adjustment::Kind::Stroke)) {
        cov = std::clamp(p[0] - d + 0.5f, 0.f, 1.f);
    } else if (kind == int(Adjustment::Kind::OuterGlow)) {
        const float e = p[0] * p[1], b = std::max(p[0] - e, 1.f);
        cov = p[0] > 0.f ? falloff(d, e, b) : 0.f;
    } else if (kind == int(Adjustment::Kind::DropShadow)) {
        const float ds = boxDistance(px - offX, py - offY, cx, cy, hw, hh);
        const float e = p[2] * p[3], b = std::max(p[2] - e, 1.f);
        cov = falloff(ds, e - b * 0.5f, b);
    }
    return cov * knock;
}

// CPU path (export): the styles of `s` for a picture at `rect` (canvas pixels), painted with `p`
// (whose transform maps canvas pixels to the output; `scale` = output pixels per canvas pixel),
// only inside `clip`. `opacity` is the picture's own.
inline void paintStyles(QPainter& p, const QRectF& rect, const AdjustStack& s, double opacity,
                        const QRectF& clip, double scale)
{
    if (rect.isEmpty() || opacity <= 0.0) return;
    const float cx = float(rect.center().x()), cy = float(rect.center().y());
    const float hw = float(rect.width() / 2), hh = float(rect.height() / 2);
    for (const Adjustment& a : styles(s)) {
        const QRectF area = styleBounds(a, rect) & clip;
        if (area.isEmpty()) continue;
        const QSize px(std::max(1, int(std::ceil(area.width() * scale))), std::max(1, int(std::ceil(area.height() * scale))));
        if (qint64(px.width()) * px.height() > 64ll * 1024 * 1024) continue;  // absurd sizes
        QImage img(px, QImage::Format_ARGB32_Premultiplied);
        float pr[4];
        for (int i = 0; i < 4; ++i) pr[i] = float(a.p[size_t(i)]);
        const QPointF off = shadowOffset(a);
        const QColor c = a.color.isValid() ? a.color : QColor(0, 0, 0);
        const float alpha = float(std::clamp(a.amount, 0.0, 1.0) * std::clamp(opacity, 0.0, 1.0));
        const double sx = area.width() / px.width(), sy = area.height() / px.height();
        for (int y = 0; y < px.height(); ++y) {
            auto* row = reinterpret_cast<QRgb*>(img.scanLine(y));
            const float cyp = float(area.top() + (y + 0.5) * sy);
            for (int x = 0; x < px.width(); ++x) {
                const float cxp = float(area.left() + (x + 0.5) * sx);
                const float k = alpha * styleCoverage(int(a.kind), pr, float(off.x()), float(off.y()), cxp, cyp, cx, cy, hw, hh);
                const int a8 = int(std::lround(std::clamp(k, 0.f, 1.f) * 255.f));
                row[x] = qRgba(c.red() * a8 / 255, c.green() * a8 / 255, c.blue() * a8 / 255, a8);
            }
        }
        p.drawImage(area, img);
    }
}

// Changes whenever what is drawn changes (viewer layer cache key).
inline QString signature(const AdjustStack& s)
{
    QString out;
    if (s.bypass) return out;
    for (const Adjustment& a : s.items)
        if (live(s, a))
            out += QStringLiteral("%1:%2,%3,%4,%5,%6,%7;").arg(int(a.kind)).arg(a.amount).arg(a.p[0]).arg(a.p[1]).arg(a.p[2]).arg(a.p[3])
                       .arg(a.color.isValid() ? a.color.name() : QString());
    return out;
}

inline QJsonObject toJson(const AdjustStack& s)
{
    QJsonArray stack;
    for (const Adjustment& a : s.items) {
        if (a.kind == Adjustment::Kind::Unknown) {
            stack.append(a.unknown);
            continue;
        }
        QJsonObject o{ { "id", a.id }, { "kind", kindKey(a.kind) }, { "on", a.enabled }, { "amount", a.amount } };
        const QVector<ParamInfo> info = paramInfo(a.kind);
        for (int i = 0; i < info.size(); ++i) o[QLatin1String(info[i].key)] = a.p[size_t(i)];
        if (a.color.isValid()) o["color"] = a.color.name();
        if (!a.amountKeys.empty()) {
            QJsonArray keys;
            for (const auto& [f, v] : a.amountKeys) keys.append(QJsonArray{ f, v });
            o["amountKeys"] = keys;
        }
        stack.append(o);
    }
    QJsonObject o{ { "stack", stack } };
    if (s.bypass) o["bypass"] = true;
    return o;
}

inline AdjustStack fromJson(const QJsonObject& o)
{
    AdjustStack s;
    s.bypass = o.value("bypass").toBool(false);
    const QJsonArray stack = o.value("stack").toArray();
    for (const QJsonValue& v : stack) {
        if (s.items.size() >= 64) break;  // bounded, like every other list in a project file
        const QJsonObject j = v.toObject();
        Adjustment a;
        a.kind = kindOf(j.value("kind").toString());
        a.id = j.value("id").toString().left(64);
        if (a.id.isEmpty()) a.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
        if (a.kind == Adjustment::Kind::Unknown) {
            a.unknown = j;
            s.items << a;
            continue;
        }
        a.enabled = j.value("on").toBool(true);
        a.amount = std::clamp(j.value("amount").toDouble(1.0), 0.0, 1.0);
        for (const QJsonValue& k : j.value("amountKeys").toArray()) {
            if (a.amountKeys.size() >= 10000) break;
            const QJsonArray pair = k.toArray();
            const double v = pair.at(1).toDouble(-1);
            if (pair.size() == 2 && pair.at(0).isDouble() && std::isfinite(v) && v >= 0)
                a.amountKeys[int(std::clamp(pair.at(0).toDouble(), 0.0, 1e9))] = std::min(v, 1.0);
        }
        const QVector<ParamInfo> info = paramInfo(a.kind);
        for (int i = 0; i < info.size(); ++i) {
            const double v = j.value(QLatin1String(info[i].key)).toDouble(info[i].def);
            a.p[size_t(i)] = std::isfinite(v) ? std::clamp(v, info[i].min, info[i].max) : info[i].def;
        }
        if (isStyle(a.kind)) {
            const QColor c(j.value("color").toString().left(16));
            a.color = c.isValid() ? QColor(c.red(), c.green(), c.blue()) : make(a.kind).color;
        }
        s.items << a;
    }
    return s;
}

// Presets: named stacks kept in the user's settings ("adjust/presets/<name>" = JSON), shared by
// every project. Applying one replaces a clip's stack (new ids, keys kept).
namespace presets {
inline QString settingsKey(const QString& name) { return QStringLiteral("adjust/presets/") + name; }
inline QStringList names()
{
    QSettings s;
    s.beginGroup(QStringLiteral("adjust/presets"));
    QStringList out = s.childKeys();
    s.endGroup();
    out.sort(Qt::CaseInsensitive);
    return out;
}
inline void save(const QString& name, const AdjustStack& stack)
{
    QSettings().setValue(settingsKey(name.trimmed().left(80).replace('/', '-')),
                         QString::fromUtf8(QJsonDocument(toJson(stack)).toJson(QJsonDocument::Compact)));
}
inline std::optional<AdjustStack> load(const QString& name)
{
    const QString text = QSettings().value(settingsKey(name)).toString();
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
    if (!doc.isObject()) return std::nullopt;
    AdjustStack s = fromJson(doc.object());
    for (Adjustment& a : s.items) a.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    return s;
}
inline void remove(const QString& name) { QSettings().remove(settingsKey(name)); }
} // namespace presets

} // namespace adjust
