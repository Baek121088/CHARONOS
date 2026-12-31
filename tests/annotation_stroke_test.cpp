// annotation_stroke_test: the outline-fill stroke (AnnotationPainter::paint, anti-aliased)
// must cover the same pixels as a QPen RoundJoin/RoundCap stroke of the same Chaikin-smoothed
// polyline (the rendering before 1.2.8) on the raster engine, for pen, pencil and highlighter.
#include "model/AnnotationPainter.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <cmath>
#include <cstdio>

static QVector<QPointF> chaikin(QVector<QPointF> pts, int it)
{
    for (int k = 0; k < it && pts.size() > 2; ++k) {
        QVector<QPointF> out;
        out.append(pts.first());
        for (int i = 0; i + 1 < pts.size(); ++i) {
            out.append(pts[i] * 0.75 + pts[i + 1] * 0.25);
            out.append(pts[i] * 0.25 + pts[i + 1] * 0.75);
        }
        out.append(pts.last());
        pts = out;
    }
    return pts;
}

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    const QSizeF media(1920, 1080);
    struct Case { const char* name; QVector<QPointF> pts; QString style; double size; };
    QVector<Case> cases;
    QVector<QPointF> sine, zig, loop, dup;
    for (int i = 0; i <= 60; ++i) sine << QPointF(0.1 + i * 0.012, 0.5 + 0.15 * std::sin(i * 0.2));
    for (int i = 0; i <= 8; ++i) zig << QPointF(0.1 + i * 0.08, (i % 2) ? 0.3 : 0.7);
    for (int i = 0; i <= 80; ++i) loop << QPointF(0.5 + 0.2 * std::cos(i * 0.1), 0.5 + 0.3 * std::sin(i * 0.1));
    for (int i = 0; i <= 30; ++i) { dup << QPointF(0.2 + i * 0.02, 0.4); dup << QPointF(0.2 + i * 0.02, 0.4); }
    for (const char* style : { "pen", "pencil", "highlighter" }) {
        cases.append({ "sine", sine, style, 12 });
        cases.append({ "zigzag", zig, style, 16 });
        cases.append({ "loop", loop, style, 8 });
        cases.append({ "dup", dup, style, 10 });
    }
    int fails = 0;
    for (const Case& c : cases) {
        Annotation a;
        a.type = "stroke";
        a.penStyle = c.style;
        a.size = c.size;
        a.color = Qt::white;
        a.points = c.pts;
        QImage now(960, 540, QImage::Format_ARGB32_Premultiplied), old(960, 540, QImage::Format_ARGB32_Premultiplied);
        now.fill(Qt::transparent);
        old.fill(Qt::transparent);
        {
            QPainter p(&now);
            p.scale(0.5, 0.5);
            AnnotationPainter::paint(p, a, media, 1.0, false);
        }
        {
            QPainter p(&old);
            p.setRenderHint(QPainter::Antialiasing);
            p.scale(0.5, 0.5);
            const bool hi = a.penStyle == "highlighter";
            p.setOpacity(hi ? 0.35 : a.penStyle == "pencil" ? 0.8 : 1.0);
            QPen pen(QBrush(Qt::white, a.penStyle == "pencil" ? Qt::Dense1Pattern : Qt::SolidPattern), hi ? a.size * 2 : a.size,
                     Qt::SolidLine, hi ? Qt::FlatCap : Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            QVector<QPointF> mp;
            for (const QPointF& q : a.points) mp << QPointF(q.x() * media.width(), q.y() * media.height());
            mp = chaikin(mp, 2);
            QPainterPath path(mp[0]);
            for (int i = 1; i < mp.size(); ++i) path.lineTo(mp[i]);
            p.drawPath(path);
        }
        // Coverage comparison on alpha (pencil's dither pattern is compared on a 4x4 box average).
        const int box = a.penStyle == "pencil" ? 4 : 1;
        double maxDiff = 0, sumDiff = 0;
        int inter = 0, uni = 0, n = 0;
        for (int y = 0; y + box <= now.height(); y += box)
            for (int x = 0; x + box <= now.width(); x += box) {
                double an = 0, ao = 0;
                for (int dy = 0; dy < box; ++dy)
                    for (int dx = 0; dx < box; ++dx) {
                        an += qAlpha(now.pixel(x + dx, y + dy));
                        ao += qAlpha(old.pixel(x + dx, y + dy));
                    }
                an /= box * box * 255.0;
                ao /= box * box * 255.0;
                const double d = std::abs(an - ao);
                maxDiff = std::max(maxDiff, d);
                sumDiff += d;
                ++n;
                const double full = a.penStyle == "highlighter" ? 0.3 : a.penStyle == "pencil" ? 0.3 : 0.5;
                inter += (an > full && ao > full);
                uni += (an > full || ao > full);
            }
        const double iou = uni ? double(inter) / uni : 1.0;
        const bool ok = iou > 0.97;
        fails += !ok;
        std::printf("%-12s %-6s IoU %.4f  maxDiff %.3f  meanDiff %.5f %s\n", c.style.toUtf8().constData(), c.name, iou,
                    maxDiff, sumDiff / n, ok ? "OK" : "FAIL");
    }
    if (fails) std::printf("annotation_stroke_test: %d FAIL\n", fails);
    else std::printf("annotation_stroke_test: PASS\n");
    return fails ? 1 : 0;
}
