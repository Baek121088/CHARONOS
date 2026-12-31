#include "Icons.h"

#include "Palette.h"

#include <QGuiApplication>
#include <QHash>
#include <QIconEngine>
#include <QImage>
#include <QPainter>
#include <QRegularExpression>
#include <QScreen>
#include <QSvgRenderer>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace {

// Lucide (https://lucide.dev) inner markup on the 24x24 design grid. The table is generated;
// see scripts/fetch_lucide_icons.py. Keeping the artwork inline means every glyph follows the
// palette and can be rendered at the exact device pixel ratio instead of being upscaled.
// Lucide is ISC licensed; see res/icons/LUCIDE-LICENSE.txt.
const QHash<QString, QString>& shapes()
{
    static const QHash<QString, QString> s =
#include "LucideIcons.inc"
        ;
    return s;
}

// Glyphs that swap with each other in one button keep one shared scale.
const QHash<QString, QString>& families()
{
    static const QHash<QString, QString> f = {
        { "play", "transport" }, { "pause", "transport" },
        { "volume", "audio" }, { "mute", "audio" },
        { "start", "ends" }, { "end", "ends" },
        { "step-back", "step" }, { "step-fwd", "step" },
        { "prev-mark", "marks" }, { "next-mark", "marks" },
        { "undo", "history" }, { "redo", "history" },
        { "up", "order" }, { "down", "order" },
        { "zoom", "zoom" }, { "zoom-in", "zoom" }, { "zoom-out", "zoom" },
    };
    return f;
}

constexpr double kStroke = 1.6;
constexpr double kTarget = 17.0;  // larger side of every glyph's ink box, on the 24 grid
constexpr double kMinScale = 0.8, kMaxScale = 1.8;

qreal screenDpr()
{
    if (const QScreen* screen = QGuiApplication::primaryScreen())
        return std::max<qreal>(1.0, screen->devicePixelRatio());
    return 1.0;
}

QColor engineColor(QIcon::Mode mode, QIcon::State state)
{
    if (mode == QIcon::Disabled) return Pal::textFaint;
    if (state == QIcon::On) return Pal::textStrong;
    if (mode == QIcon::Active || mode == QIcon::Selected) return Pal::text;
    return Pal::iconIdle;
}

QString rawSvg(const QString& body, const QColor& color, double strokeWidth)
{
    const QString c = color.name(QColor::HexRgb);
    QString b = body;
    b.replace(QStringLiteral("currentColor"), c);
    b.replace(QStringLiteral("class=\"F\""), QStringLiteral("fill=\"%1\" stroke=\"none\"").arg(c));
    return QStringLiteral(
               "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"%1\" "
               "stroke-width=\"%2\" stroke-linecap=\"round\" stroke-linejoin=\"round\">%3</svg>")
        .arg(c)
        .arg(strokeWidth, 0, 'f', 3)
        .arg(b);
}

// Ink bounding box of a glyph on the 24 grid (strokes included), measured once.
QRectF inkBox(const QString& name)
{
    static QHash<QString, QRectF> cache;
    auto it = cache.find(name);
    if (it != cache.end()) return *it;
    constexpr int kSize = 96;  // 4 px per grid unit
    QImage img(kSize, kSize, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QSvgRenderer renderer(rawSvg(shapes().value(name), Qt::black, kStroke).toUtf8());
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        renderer.render(&p);
    }
    int left = kSize, top = kSize, right = -1, bottom = -1;
    for (int y = 0; y < kSize; ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < kSize; ++x)
            if (qAlpha(line[x]) > 24) {
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
    }
    const QRectF box = right < 0 ? QRectF(0, 0, 24, 24) : QRectF(left / 4.0, top / 4.0, (right - left + 1) / 4.0, (bottom - top + 1) / 4.0);
    cache.insert(name, box);
    return box;
}

double scaleFor(const QString& name)
{
    // The stroke keeps its width when the geometry scales, so only the geometry part counts.
    auto own = [](const QString& n) {
        const QRectF b = inkBox(n);
        const double side = std::max({ b.width(), b.height(), kStroke + 1.0 }) - kStroke;
        return std::clamp((kTarget - kStroke) / side, kMinScale, kMaxScale);
    };
    const QString family = families().value(name);
    if (family.isEmpty()) return own(name);
    double s = kMaxScale;
    for (auto it = families().begin(); it != families().end(); ++it)
        if (it.value() == family) s = std::min(s, own(it.key()));
    return s;
}

QByteArray svgFor(const QString& name, const QColor& color)
{
    const QRectF box = inkBox(name);
    const double s = scaleFor(name);
    QString body = shapes().value(name);
    if (body.isEmpty()) body = QStringLiteral("<circle cx=\"12\" cy=\"12\" r=\"8\"/>");
    // Strokes keep their on-screen weight after scaling.
    static const QRegularExpression strokeAttr(QStringLiteral("stroke-width=\"([0-9.]+)\""));
    QString scaled;
    qsizetype last = 0;
    for (auto m = strokeAttr.globalMatch(body); m.hasNext();) {
        const auto match = m.next();
        scaled += body.mid(last, match.capturedStart() - last);
        scaled += QStringLiteral("stroke-width=\"%1\"").arg(match.captured(1).toDouble() / s, 0, 'f', 3);
        last = match.capturedEnd();
    }
    scaled += body.mid(last);
    const QPointF c = box.center();
    const QString group = QStringLiteral("<g transform=\"translate(12 12) scale(%1) translate(%2 %3)\">%4</g>")
                              .arg(s, 0, 'f', 4)
                              .arg(-c.x(), 0, 'f', 3)
                              .arg(-c.y(), 0, 'f', 3)
                              .arg(scaled);
    return rawSvg(group, color, kStroke / s).toUtf8();
}

QSvgRenderer* rendererFor(const QString& name, const QColor& color)
{
    // One parsed renderer per glyph/colour. Icons are drawn by QIcon on every repaint, so the
    // parse is done once instead of on every paint event.
    static QHash<QString, std::shared_ptr<QSvgRenderer>> cache;
    const QString key = name + QLatin1Char('|') + color.name(QColor::HexArgb);
    auto it = cache.find(key);
    if (it != cache.end()) return it->get();
    auto renderer = std::make_shared<QSvgRenderer>(svgFor(name, color));
    if (!renderer->isValid()) return nullptr;
    cache.insert(key, renderer);
    return renderer.get();
}

QPixmap renderPixmap(const QString& name, const QColor& color, const QSize& logical, qreal dpr)
{
    dpr = dpr > 0 ? dpr : screenDpr();
    const int w = std::max(1, qRound(logical.width() * dpr));
    const int h = std::max(1, qRound(logical.height() * dpr));
    QPixmap pm(w, h);
    pm.fill(Qt::transparent);
    if (QSvgRenderer* renderer = rendererFor(name, color)) {
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        renderer->render(&p, QRectF(0, 0, w, h));
    }
    pm.setDevicePixelRatio(dpr);
    return pm;
}

// Renders the inline SVG at the exact physical size the target device asks for. This keeps
// glyphs crisp at 125%, 150% and 200% Windows scaling, where a fixed pixmap set would be
// resampled and look soft.
class LucideIconEngine final : public QIconEngine {
public:
    explicit LucideIconEngine(QString name)
        : m_name(std::move(name))
    {
    }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override
    {
        if (!painter || rect.isEmpty()) return;
        if (QSvgRenderer* renderer = rendererFor(m_name, engineColor(mode, state)))
            renderer->render(painter, QRectF(rect));
    }

    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override { return size; }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        return renderPixmap(m_name, engineColor(mode, state), size, screenDpr());
    }

    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state, qreal scale) override
    {
        return renderPixmap(m_name, engineColor(mode, state), size, scale);
    }

    QIconEngine* clone() const override { return new LucideIconEngine(m_name); }

    QString key() const override { return QStringLiteral("charonos-lucide:") + m_name; }

    bool isNull() override { return m_name.isEmpty() || shapes().value(m_name).isEmpty(); }

private:
    QString m_name;
};

} // namespace

namespace Icons {

QPixmap pixmap(const QString& name, const QColor& color, int size, qreal dpr)
{
    return renderPixmap(name, color, QSize(std::max(1, size), std::max(1, size)), dpr);
}

QRectF inkBounds(const QString& name)
{
    // Ink box after normalisation, on the 24 grid.
    const QRectF b = inkBox(name);
    const double s = scaleFor(name);
    const double w = (b.width() - kStroke) * s + kStroke, h = (b.height() - kStroke) * s + kStroke;
    return QRectF(12 - w / 2, 12 - h / 2, w, h);
}

QStringList names()
{
    QStringList n = shapes().keys();
    n.sort();
    return n;
}

QIcon icon(const QString& name)
{
    static QHash<QString, QIcon> cache;
    auto it = cache.find(name);
    if (it != cache.end()) return *it;

    QIcon ic(new LucideIconEngine(name));
    cache.insert(name, ic);
    return ic;
}

} // namespace Icons
