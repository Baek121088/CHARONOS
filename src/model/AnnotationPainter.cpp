#include "AnnotationPainter.h"

#include <QBuffer>
#include <QFontMetricsF>
#include <QImage>
#include <QImageReader>
#include <QPainter>
#include <QPainterPath>
#include <QTransform>
#include <QtMath>

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace {

std::atomic<bool> g_annotationAntialiasing{ true };

std::mutex imageCacheMutex;
std::unordered_map<std::string, QImage> imageCache;

constexpr int kMaxImageCache = 64;
constexpr int kMaxEncodedChars = 8 * 1024 * 1024;
constexpr int kMaxImageBytes = 32 * 1024 * 1024;
constexpr qint64 kMaxPixels = 64 * 1024 * 1024;

int imageCacheCount()
{
    std::lock_guard lock(imageCacheMutex);
    return int(imageCache.size());
}

QPointF mapPt(const Annotation& a, double nx, double ny, const QSizeF& m)
{
    return QPointF((nx * a.scale + a.tx) * m.width(), (ny * a.scale + a.ty) * m.height());
}

QFont textFont(const Annotation& a)
{
    QFont f(a.fontFamily);
    f.setBold(a.bold);
    f.setItalic(a.italic);
    f.setPixelSize(std::max(1, int(std::round(a.fontSize * a.scale))));
    return f;
}

const QImage& imageFor(const QString& src)
{
    std::lock_guard lock(imageCacheMutex);
    const std::string key = src.toStdString();
    auto it = imageCache.find(key);
    if (it != imageCache.end()) return it->second;
    QImage img;
    // Only embedded images are allowed: a project must never make the renderer read an arbitrary
    // local path. The encoded and decoded sizes and the pixel count are bounded.
    if (src.startsWith(QStringLiteral("data:")) && src.size() <= kMaxEncodedChars) {
        const int comma = src.indexOf(QLatin1Char(','));
        if (comma > 0) {
            const QByteArray bytes = QByteArray::fromBase64(src.mid(comma + 1).toLatin1());
            if (bytes.size() <= kMaxImageBytes) {
                QBuffer buffer;
                buffer.setData(bytes);
                if (buffer.open(QIODevice::ReadOnly)) {
                    QImageReader reader(&buffer);
                    reader.setAutoTransform(true);
                    const QSize size = reader.size();
                    if (!size.isValid() || qint64(size.width()) * size.height() <= kMaxPixels) {
                        if (!reader.read(&img)) img = QImage();
                        if (qint64(img.width()) * img.height() > kMaxPixels) img = QImage();
                    }
                }
            }
        }
    }
    if (imageCache.size() >= kMaxImageCache) imageCache.clear();  // bounded cache
    return imageCache.emplace(key, img).first->second;
}

double segmentDistance(const QPointF& p, const QPointF& a, const QPointF& b)
{
    const QPointF ab = b - a;
    const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
    double t = len2 > 0 ? ((p.x() - a.x()) * ab.x() + (p.y() - a.y()) * ab.y()) / len2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    const QPointF q = a + ab * t;
    return std::hypot(p.x() - q.x(), p.y() - q.y());
}

// Undo the annotation's rotation so a point can be compared against unrotated geometry.
QPointF toLocal(const Annotation& a, const QSizeF& m, const QPointF& pt)
{
    const QPointF c = AnnotationPainter::boundingBox(a, m).center();
    const double s = std::sin(-a.angle), co = std::cos(-a.angle);
    const QPointF d = pt - c;
    return c + QPointF((d.x() * co - d.y() * s) / a.stretchX, (d.x() * s + d.y() * co) / a.stretchY);
}

struct StrokePt {
    QPointF p;
    double w;  // full width in media px
};

// Chaikin corner cutting: rounds the polyline the mouse/pen produced without moving its ends.
QVector<StrokePt> smooth(QVector<StrokePt> pts, int iterations)
{
    for (int it = 0; it < iterations && pts.size() > 2; ++it) {
        QVector<StrokePt> out;
        out.reserve(pts.size() * 2);
        out.append(pts.first());
        for (qsizetype i = 0; i + 1 < pts.size(); ++i) {
            const StrokePt& a = pts[i];
            const StrokePt& b = pts[i + 1];
            out.append({ a.p * 0.75 + b.p * 0.25, a.w * 0.75 + b.w * 0.25 });
            out.append({ a.p * 0.25 + b.p * 0.75, a.w * 0.25 + b.w * 0.75 });
        }
        out.append(pts.last());
        pts = std::move(out);
    }
    return pts;
}

// Pen pressure -> width factor. Light touches still leave a visible line.
double pressureWidth(float pressure) { return 0.12 + 0.88 * std::pow(std::clamp(double(pressure), 0.0, 1.0), 0.85); }

void paintStroke(QPainter& p, const Annotation& a, const QSizeF& m, const QColor& color, const QTransform& post)
{
    if (a.points.isEmpty()) return;
    const bool pressure = a.pressures.size() == a.points.size();
    const QBrush ink(color, a.penStyle == "pencil" ? Qt::Dense1Pattern : Qt::SolidPattern);
    const double hiScale = a.penStyle == "highlighter" ? 2.0 : 1.0;
    QVector<StrokePt> pts;
    pts.reserve(a.points.size());
    for (qsizetype i = 0; i < a.points.size(); ++i)
        pts.append({ post.map(mapPt(a, a.points[i].x(), a.points[i].y(), m)), std::max(0.1, a.size) * hiScale * (pressure ? pressureWidth(a.pressures[i]) : 1.0) });

    if (pts.size() == 1) {
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawEllipse(pts[0].p, pts[0].w / 2, pts[0].w / 2);
        return;
    }
    pts = smooth(pts, 2);
    // Drop points that coincide (repeated mouse samples) so every tangent is well defined.
    {
        QVector<StrokePt> unique;
        unique.reserve(pts.size());
        for (const StrokePt& s : pts)
            if (unique.isEmpty() || std::hypot(s.p.x() - unique.last().p.x(), s.p.y() - unique.last().p.y()) > 1e-6)
                unique.append(s);
        if (unique.size() < 2) {
            p.setPen(Qt::NoPen);
            p.setBrush(ink);
            p.drawEllipse(pts[0].p, pts[0].w / 2, pts[0].w / 2);
            return;
        }
        pts = std::move(unique);
    }

    // Every stroke (constant or pressure width) is drawn as filled outlines in ONE fill call, so a
    // translucent stroke never darkens where its parts overlap; filling is ~25x faster in the
    // raster (anti-aliased) engine than stroking the path with round joins. The polyline is split
    // into runs at sharp turns (> 15 deg); each run is an outline (left edge forward, right edge
    // back) and every split point gets a round-join disc, which reproduces a round-joined stroke.
    // All parts are wound the same way (negative shoelace area, y down) so the winding fill unites
    // them instead of cancelling overlaps.
    const qsizetype n = pts.size();
    const bool roundTips = a.penStyle != "highlighter";  // highlighter: flat chisel tips, round joins
    auto segDir = [&](qsizetype i) {  // unit direction of segment i -> i+1
        const QPointF d = pts[i + 1].p - pts[i].p;
        const double len = std::hypot(d.x(), d.y());
        return len > 1e-9 ? d / len : QPointF(1, 0);
    };
    auto nrm = [](const QPointF& t) { return QPointF(-t.y(), t.x()); };
    QPainterPath shape;
    shape.setFillRule(Qt::WindingFill);
    auto addDisc = [&](const QPointF& c, double r) {
        QPolygonF disc;
        const int segs = std::clamp(int(r * 1.5), 12, 48);
        for (int k = 0; k < segs; ++k) {
            const double th = -2.0 * M_PI * k / segs;
            disc << c + QPointF(r * std::cos(th), r * std::sin(th));
        }
        shape.addPolygon(disc);
        shape.closeSubpath();
    };
    auto addCap = [&](QPolygonF& poly, const QPointF& c, const QPointF& t, double h, double dir) {
        if (!roundTips) return;
        const QPointF nn = nrm(t);
        for (int k = 1; k < 8; ++k) {
            const double th = M_PI * k / 8;
            poly << c + nn * (dir * h * std::cos(th)) + t * (dir * h * std::sin(th));
        }
    };
    QPolygonF left, right;
    QPointF runStartTangent;
    auto flushRun = [&](bool endCap, const QPointF& endTangent, qsizetype endIndex) {
        QPolygonF outline = left;
        if (endCap) addCap(outline, pts[endIndex].p, endTangent, pts[endIndex].w / 2, 1.0);
        for (auto it = right.crbegin(); it != right.crend(); ++it) outline << *it;
        shape.addPolygon(outline);
        shape.closeSubpath();
        left.clear();
        right.clear();
    };
    bool firstRun = true;
    for (qsizetype i = 0; i < n; ++i) {
        const double h = pts[i].w / 2;
        if (i == 0) {
            const QPointF t = segDir(0);
            runStartTangent = t;
            left << pts[0].p + nrm(t) * h;
            right << pts[0].p - nrm(t) * h;
            continue;
        }
        const QPointF tin = segDir(i - 1);
        if (i == n - 1) {
            left << pts[i].p + nrm(tin) * h;
            right << pts[i].p - nrm(tin) * h;
            // start cap goes on the run's back side (right edge returns to the start point)
            if (firstRun) {
                QPolygonF startCap;
                addCap(startCap, pts[0].p, runStartTangent, pts[0].w / 2, -1.0);
                for (const QPointF& q : startCap) right.prepend(q);  // reversed on output: right0, cap1..cap7
            }
            flushRun(true, tin, i);
            break;
        }
        const QPointF tout = segDir(i);
        const double cosTurn = tin.x() * tout.x() + tin.y() * tout.y();
        if (cosTurn < 0.966) {  // sharp turn: end this run with the incoming edge normal
            left << pts[i].p + nrm(tin) * h;
            right << pts[i].p - nrm(tin) * h;
            if (firstRun) {
                QPolygonF startCap;
                addCap(startCap, pts[0].p, runStartTangent, pts[0].w / 2, -1.0);
                for (const QPointF& q : startCap) right.prepend(q);  // reversed on output: right0, cap1..cap7
                firstRun = false;
            }
            flushRun(false, tin, i);
            addDisc(pts[i].p, h);
            left << pts[i].p + nrm(tout) * h;
            right << pts[i].p - nrm(tout) * h;
        } else {
            QPointF t = tin + tout;
            const double len = std::hypot(t.x(), t.y());
            t = len > 1e-9 ? t / len : tout;
            left << pts[i].p + nrm(t) * h;
            right << pts[i].p - nrm(t) * h;
        }
    }
    p.setPen(Qt::NoPen);
    p.setBrush(ink);
    p.drawPath(shape);
}

} // namespace

namespace AnnotationPainter {

int cachedImageCount()
{
    return imageCacheCount();
}

QStringList textLines(const Annotation& a) { return a.text.split('\n'); }
double textLineHeight(const Annotation& a) { return a.fontSize * 1.2 * a.scale; }

double textBackgroundRadius(const Annotation& a, const QSizeF& rectSize)
{
    const double r = a.bgRadius >= 0.0 ? a.bgRadius * std::abs(a.scale)
                                       : std::clamp(a.fontSize * 0.14 * a.scale, 2.0, 10.0);
    const double cap = std::max(0.0, std::min(rectSize.width(), rectSize.height()) / 2.0);
    return std::clamp(std::isfinite(r) ? r : 0.0, 0.0, cap);
}

QColor shapeFillColor(const Annotation& a)
{
    if (!a.useBg || a.bgColor.isEmpty() || (a.type != "rect" && a.type != "circle")) return {};
    QColor c = QColor::fromString(a.bgColor);
    if (!c.isValid()) return {};
    c.setAlphaF(std::clamp(c.alphaF() * a.bgOpacity, 0.0, 1.0));
    return c;
}

double shapeCornerRadius(const Annotation& a, const QSizeF& rectSize)
{
    if (a.type != "rect" || !(a.bgRadius > 0.0)) return 0.0;
    const double r = a.bgRadius * std::abs(a.scale);
    const double cap = std::max(0.0, std::min(std::abs(rectSize.width()), std::abs(rectSize.height())) / 2.0);
    return std::clamp(std::isfinite(r) ? r : 0.0, 0.0, cap);
}

bool hasCornerRadius(const Annotation& a)
{
    return a.type == "rect" || (a.type == "text" && a.useBg && !a.bgColor.isEmpty());
}

double cornerRadiusPx(const Annotation& a, const QSizeF& m)
{
    if (a.type == "rect")
        return shapeCornerRadius(a, QSizeF(a.w * a.scale * m.width() * a.stretchX, a.h * a.scale * m.height() * a.stretchY));
    if (a.type == "text" && a.useBg && !a.bgColor.isEmpty()) {
        Annotation base = a;
        base.stretchX = base.stretchY = 1;
        return textBackgroundRadius(a, textBackgroundRect(base, m).size());
    }
    return 0.0;
}

QRectF textBackgroundRect(const Annotation& a, const QSizeF& m)
{
    const QPointF o = mapPt(a, a.x, a.y, m);
    const QFontMetricsF fm(textFont(a));
    const QStringList lines = textLines(a);
    const double lh = textLineHeight(a);
    double maxAdvance = 0.0;
    double minLeft = 0.0;
    double maxRight = 0.0;
    bool haveInk = false;
    double inkTop = 0.0;
    double inkBottom = 0.0;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString& line = lines[i];
        const double adv = fm.horizontalAdvance(line);
        maxAdvance = std::max(maxAdvance, adv);
        maxRight = std::max(maxRight, adv);
        if (!line.trimmed().isEmpty()) {
            const double baseline = o.y() + i * lh + fm.ascent();
            const QRectF tb = fm.tightBoundingRect(line);
            if (tb.isValid() && tb.height() > 0.0) {
                const double top = baseline + tb.top();
                const double bottom = baseline + tb.bottom();
                if (!haveInk) {
                    inkTop = top;
                    inkBottom = bottom;
                    haveInk = true;
                } else {
                    inkTop = std::min(inkTop, top);
                    inkBottom = std::max(inkBottom, bottom);
                }
                minLeft = std::min(minLeft, tb.left());
                maxRight = std::max(maxRight, tb.right());
            }
        }
    }
    if (!haveInk) {
        const double firstBase = o.y() + fm.ascent();
        const double lastBase = o.y() + std::max<qsizetype>(0, lines.size() - 1) * lh + fm.ascent();
        const double cap = fm.capHeight() > 0.0 ? fm.capHeight() : fm.ascent() * 0.72;
        inkTop = firstBase - cap;
        inkBottom = lastBase + fm.descent() * 0.35;
    }
    const double padX = std::max(8.0, a.fontSize * 0.28) * a.scale;
    const double padY = std::max(6.0, a.fontSize * 0.22) * a.scale;
    const double left = o.x() + minLeft - padX;
    const double right = o.x() + std::max(maxAdvance, maxRight) + padX;
    return QRectF(left, inkTop - padY, std::max(1.0, right - left), std::max(1.0, (inkBottom - inkTop) + padY * 2.0));
}

QRectF boundingBox(const Annotation& a, const QSizeF& m)
{
    if (a.stretchX != 1 || a.stretchY != 1) {
        Annotation base = a;
        base.stretchX = base.stretchY = 1;
        const QRectF r = boundingBox(base, m);
        const QSizeF size(r.width() * a.stretchX, r.height() * a.stretchY);
        return QRectF(r.center() - QPointF(size.width()/2, size.height()/2), size);
    }
    if (a.type == "stroke") {
        if (a.points.isEmpty()) return {};
        double minX = 1e18, minY = 1e18, maxX = -1e18, maxY = -1e18;
        for (const QPointF& p : a.points) {
            const QPointF q = mapPt(a, p.x(), p.y(), m);
            minX = std::min(minX, q.x()); maxX = std::max(maxX, q.x());
            minY = std::min(minY, q.y()); maxY = std::max(maxY, q.y());
        }
        return QRectF(minX - 5, minY - 5, maxX - minX + 10, maxY - minY + 10);
    }
    if (a.type == "line" || a.type == "arrow") {
        const QPointF p1 = mapPt(a, a.x1, a.y1, m), p2 = mapPt(a, a.x2, a.y2, m);
        return QRectF(std::min(p1.x(), p2.x()) - 10, std::min(p1.y(), p2.y()) - 10,
                      std::abs(p1.x() - p2.x()) + 20, std::abs(p1.y() - p2.y()) + 20);
    }
    if (a.type == "rect" || a.type == "image") {
        const QPointF o = mapPt(a, a.x, a.y, m);
        const double w = (a.type == "image" && a.w == 0 ? 0.25 : a.w) * a.scale * m.width();
        const double h = (a.type == "image" && a.h == 0 ? 0.25 : a.h) * a.scale * m.height();
        return QRectF(o.x() - 5, o.y() - 5, w + 10, h + 10).normalized();
    }
    if (a.type == "circle") {
        const QPointF c = mapPt(a, a.cx, a.cy, m);
        const double rx = std::abs(a.rx * a.scale * m.width()), ry = std::abs(a.ry * a.scale * m.height());
        return QRectF(c.x() - rx - 5, c.y() - ry - 5, rx * 2 + 10, ry * 2 + 10);
    }
    if (a.type == "text") {
        if (a.useBg && !a.bgColor.isEmpty()) return textBackgroundRect(a, m);
        const QPointF o = mapPt(a, a.x, a.y, m);
        const QFontMetricsF fm(textFont(a));
        double w = 0;
        const QStringList lines = textLines(a);
        for (const QString& l : lines) w = std::max(w, fm.horizontalAdvance(l));
        const double h = textLineHeight(a) * std::max<qsizetype>(1, lines.size());
        return QRectF(o.x() - 5, o.y() - 5, w + 10, h + 10);
    }
    return {};
}

QPolygonF outline(const Annotation& a, const QSizeF& m)
{
    const QRectF box = boundingBox(a, m);
    QPolygonF poly(box);
    poly.removeLast();  // QPolygonF(QRectF) closes the polygon with a 5th point
    if (a.angle == 0.0) return poly;
    QTransform t;
    t.translate(box.center().x(), box.center().y());
    t.rotateRadians(a.angle);
    t.translate(-box.center().x(), -box.center().y());
    return t.map(poly);
}

void paint(QPainter& p, const Annotation& a, const QSizeF& m, double globalOpacity, bool dimmed, const QColor& tint)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, antialiasing());
    p.setRenderHint(QPainter::TextAntialiasing, antialiasing());
    p.setRenderHint(QPainter::SmoothPixmapTransform, antialiasing());
    p.setOpacity((dimmed ? 0.45 : 1.0) * a.opacity * globalOpacity);

    if (a.angle != 0.0) {
        const QPointF c = boundingBox(a, m).center();
        p.translate(c);
        p.rotate(qRadiansToDegrees(a.angle));
        p.translate(-c);
    }
    const QPointF center = boundingBox(a, m).center();
    // Item #41 (7): shapes, lines and strokes take the stretch in their geometry, not in the
    // painter, so the pen keeps one width on every side (a stretched painter made the corners
    // and the stretched sides thinner or thicker). Text and pictures still stretch as a whole.
    QTransform st;
    st.translate(center.x(), center.y());
    st.scale(a.stretchX, a.stretchY);
    st.translate(-center.x(), -center.y());
    if (a.type == "text" || a.type == "image") {
        p.setTransform(st, true);
        st.reset();
    }
    if (a.type == "stroke") {
        if (a.penStyle == "highlighter") p.setOpacity(p.opacity() * 0.35);
        else if (a.penStyle == "pencil") p.setOpacity(p.opacity() * 0.8);
    }

    const QColor color = tint.isValid() ? tint : a.color;
    // Highlighter is 2x wider than pen/pencil, with a flat chisel tip like a real marker.
    const double penW = a.penStyle == "highlighter" ? a.size * 2.0 : std::max(0.1, a.size);
    QPen pen(color, penW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    // Fill of a rectangle / ellipse (onion-skin ghosts fill with their tint).
    QColor fill = shapeFillColor(a);
    if (fill.isValid() && tint.isValid()) {
        const double alpha = fill.alphaF();
        fill = tint;
        fill.setAlphaF(alpha * 0.4);
    }
    // Thickness 0 draws only the fill (a shape without fill keeps a hairline so it stays visible).
    const bool outlineShape = a.size > 0.0 || !fill.isValid();

    if (a.type == "stroke") {
        paintStroke(p, a, m, color, st);
    } else if (a.type == "line" || a.type == "arrow") {
        const QPointF p1 = st.map(mapPt(a, a.x1, a.y1, m)), p2 = st.map(mapPt(a, a.x2, a.y2, m));
        p.drawLine(p1, p2);
        if (a.type == "arrow") {
            const double ang = std::atan2(p2.y() - p1.y(), p2.x() - p1.x());
            const double len = 15 * a.scale + a.size * 1.2;
            QPolygonF head;
            head << p2 << QPointF(p2.x() - len * std::cos(ang - M_PI / 6), p2.y() - len * std::sin(ang - M_PI / 6))
                 << QPointF(p2.x() - len * std::cos(ang + M_PI / 6), p2.y() - len * std::sin(ang + M_PI / 6));
            p.setBrush(color);
            p.drawPolygon(head);
        }
    } else if (a.type == "rect") {
        const QPointF o = mapPt(a, a.x, a.y, m);
        const QRectF r = st.mapRect(QRectF(o.x(), o.y(), a.w * a.scale * m.width(), a.h * a.scale * m.height()).normalized());
        const double radius = shapeCornerRadius(a, r.size());
        if (fill.isValid()) {
            p.save();
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawRoundedRect(r, radius, radius);
            p.restore();
        }
        if (outlineShape) {
            if (radius > 0.0) p.drawRoundedRect(r, radius, radius);
            else p.drawRect(r);
        }
    } else if (a.type == "circle") {
        const QPointF c = st.map(mapPt(a, a.cx, a.cy, m));
        const double rx = std::abs(a.rx * a.scale * m.width() * a.stretchX), ry = std::abs(a.ry * a.scale * m.height() * a.stretchY);
        if (fill.isValid()) {
            p.save();
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawEllipse(c, rx, ry);
            p.restore();
        }
        if (outlineShape) p.drawEllipse(c, rx, ry);
    } else if (a.type == "text") {
        const QPointF o = mapPt(a, a.x, a.y, m);
        const QFont font = textFont(a);
        p.setFont(font);
        const QFontMetricsF fm(font);
        const QStringList lines = textLines(a);
        const double lh = textLineHeight(a);
        if (a.useBg && !a.bgColor.isEmpty() && !tint.isValid()) {
            QColor bg = QColor::fromString(a.bgColor);
            if (bg.isValid()) {
                bg.setAlphaF(std::clamp(bg.alphaF() * a.bgOpacity, 0.0, 1.0));
                if (bg.alpha() > 0) {
                    const QRectF bgRect = textBackgroundRect(a, m);
                    const double radius = textBackgroundRadius(a, bgRect.size());
                    p.save();
                    p.setPen(Qt::NoPen);
                    p.setBrush(bg);
                    p.drawRoundedRect(bgRect, radius, radius);
                    p.restore();
                }
            }
        }
        for (qsizetype i = 0; i < lines.size(); ++i) p.drawText(QPointF(o.x(), o.y() + i * lh + fm.ascent()), lines[i]);
    } else if (a.type == "image") {
        const QPointF o = mapPt(a, a.x, a.y, m);
        const QRectF r(o.x(), o.y(), (a.w ? a.w : 0.25) * a.scale * m.width(), (a.h ? a.h : 0.25) * a.scale * m.height());
        const QImage& img = imageFor(a.src);
        if (!img.isNull())
            p.drawImage(r, img);
        else
            p.fillRect(r, QColor(127, 127, 127, 90));
    }
    p.restore();
}

void setAntialiasing(bool on)
{
    g_annotationAntialiasing.store(on, std::memory_order_relaxed);
}

bool antialiasing()
{
    return g_annotationAntialiasing.load(std::memory_order_relaxed);
}

bool hit(const Annotation& a, const QSizeF& m, const QPointF& pt, double radius)
{
    Annotation base = a;
    base.stretchX = base.stretchY = 1;
    const QRectF box = boundingBox(base, m);
    const QPointF local = toLocal(a, m, pt);
    const double dx = std::max({ box.left() - local.x(), 0.0, local.x() - box.right() });
    const double dy = std::max({ box.top() - local.y(), 0.0, local.y() - box.bottom() });
    return std::hypot(dx * a.stretchX, dy * a.stretchY) <= radius;
}

bool hitShape(const Annotation& a, const QSizeF& m, const QPointF& pt, double tol)
{
    const QPointF local = toLocal(a, m, pt);
    const double reach = a.size / 2 + tol;
    if (a.type == "stroke") {
        if (a.points.size() == 1) return QLineF(local, mapPt(a, a.points[0].x(), a.points[0].y(), m)).length() <= reach;
        for (qsizetype i = 1; i < a.points.size(); ++i) {
            const QPointF p0 = mapPt(a, a.points[i - 1].x(), a.points[i - 1].y(), m);
            const QPointF p1 = mapPt(a, a.points[i].x(), a.points[i].y(), m);
            if (segmentDistance(local, p0, p1) <= reach) return true;
        }
        return false;
    }
    if (a.type == "line" || a.type == "arrow")
        return segmentDistance(local, mapPt(a, a.x1, a.y1, m), mapPt(a, a.x2, a.y2, m)) <= reach;
    Annotation base = a;
    base.stretchX = base.stretchY = 1;
    return boundingBox(base, m).adjusted(-tol, -tol, tol, tol).contains(local);
}

} // namespace AnnotationPainter

namespace AnnotationTransform {

void translate(Annotation& a, const QPointF& d, const QSizeF& m)
{
    a.tx += d.x() / m.width();
    a.ty += d.y() / m.height();
}

void scaleAbout(Annotation& a, double k, const QPointF& c, const QSizeF& m)
{
    // point = (n*s + t) * W ; want c + (point - c) * k  =>  t' = c/W * (1-k) + t*k, s' = s*k
    a.tx = c.x() / m.width() * (1 - k) + a.tx * k;
    a.ty = c.y() / m.height() * (1 - k) + a.ty * k;
    a.scale *= k;
}

void rotateAbout(Annotation& a, double rad, const QPointF& g, const QSizeF& m)
{
    // Rendering rotates around the annotation's own bbox centre, so move that centre around g first.
    const QPointF c = AnnotationPainter::boundingBox(a, m).center();
    const QPointF d = c - g;
    const QPointF c2 = g + QPointF(d.x() * std::cos(rad) - d.y() * std::sin(rad), d.x() * std::sin(rad) + d.y() * std::cos(rad));
    translate(a, c2 - c, m);
    a.angle += rad;
}

void stretchAbout(Annotation& a, double x, double y, const QPointF& g, const QSizeF& m)
{
    const QPointF c = AnnotationPainter::boundingBox(a, m).center();
    const QPointF d = c - g;
    // Stretch along the annotation's local axes, including after rotation.
    const double co = std::cos(a.angle), si = std::sin(a.angle);
    const QPointF local(d.x()*co + d.y()*si, -d.x()*si + d.y()*co);
    const QPointF scaled(local.x()*x, local.y()*y);
    translate(a, QPointF(scaled.x()*co - scaled.y()*si, scaled.x()*si + scaled.y()*co) - d, m);
    a.stretchX *= x;
    a.stretchY *= y;
}

} // namespace AnnotationTransform
