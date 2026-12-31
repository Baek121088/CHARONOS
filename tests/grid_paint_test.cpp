#include "ui/GridOverlay.h"

#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QRectF>
#include <cstdio>

// Exercises every overlay: all eight render into an image and must leave visible
// pixels behind (nothing may be drawn outside the clip rect either). Run with `grid_paint_test`.
int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    GridOverlay grid;
    const GridOverlay::Overlay all[] = {
        GridOverlay::Thirds,      GridOverlay::CenterCross, GridOverlay::Uniform,
        GridOverlay::Diagonal,    GridOverlay::Golden,      GridOverlay::SafeArea,
        GridOverlay::Perspective, GridOverlay::Horizon,
    };
    for (GridOverlay::Overlay o : all) grid.setActive(o, true);

    const int W = 1280, H = 720;
    QImage img(W, H, QImage::Format_ARGB32);
    img.fill(Qt::black);
    {
        QPainter p(&img);
        // The viewport passes the video rectangle in widget pixels; emulate a
        // letterboxed video inside the widget.
        const QRectF video(60, 40, W - 120, H - 80);
        grid.paint(p, video);
    }

    // Count lit pixels inside the video rect (grid lines) and outside it (must be 0).
    qint64 inside = 0, outside = 0;
    const QRectF video(60, 40, W - 120, H - 80);
    for (int y = 0; y < H; y += 2) {
        for (int x = 0; x < W; x += 2) {
            if (qGray(img.pixel(x, y)) < 30) continue;
            if (video.contains(QPointF(x, y))) ++inside; else ++outside;
        }
    }
    std::printf("inside=%lld outside=%lld\n", inside, outside);
    const bool pass = inside > 100 && outside == 0;
    std::printf("grid paint test: %s\n", pass ? "PASS" : "FAIL");
    img.save(QStringLiteral("grid-overlay-test.png"));
    return pass ? 0 : 1;
}