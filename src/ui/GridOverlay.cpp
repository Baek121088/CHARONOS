#include "GridOverlay.h"

#include <QPainter>
#include <QPen>
#include <QRectF>
#include <QSettings>
#include <QtMath>

#include <algorithm>
#include <cmath>

GridOverlay::GridOverlay() = default;

void GridOverlay::setActive(Overlay o, bool on)
{
    if (o == None) return;
    if (on) m_active |= o; else m_active &= ~o;
}

void GridOverlay::toggle(Overlay o)
{
    if (o == None) return;
    m_active ^= o;
}

void GridOverlay::setOpacity(double v) { m_opacity = std::clamp(v, 0.0, 1.0); }
void GridOverlay::setColor(const QColor& c) { if (c.isValid()) m_color = c; }
void GridOverlay::setThickness(double px) { m_thickness = std::clamp(px, 1.0, 4.0); }
void GridOverlay::setHorizonPosition(double v) { m_horizon = std::clamp(v, 0.0, 1.0); }

void GridOverlay::load()
{
    QSettings s;
    m_active = quint32(s.value(QStringLiteral("grid/overlay"), 0).toUInt()) & ~(1u << 8);  // ignore obsolete Custom bit
    m_opacity = std::clamp(s.value(QStringLiteral("grid/opacity"), 0.5).toDouble(), 0.0, 1.0);
    m_color = QColor(s.value(QStringLiteral("grid/color"), QStringLiteral("#ffffff")).toString());
    if (!m_color.isValid()) m_color = QColor(255, 255, 255);
    m_thickness = std::clamp(s.value(QStringLiteral("grid/thickness"), 1.0).toDouble(), 1.0, 4.0);
    m_horizon = std::clamp(s.value(QStringLiteral("grid/horizon"), 0.5).toDouble(), 0.0, 1.0);
}

void GridOverlay::save() const
{
    QSettings s;
    s.setValue(QStringLiteral("grid/overlay"), quint32(m_active));
    s.setValue(QStringLiteral("grid/opacity"), m_opacity);
    s.setValue(QStringLiteral("grid/color"), m_color.name());
    s.setValue(QStringLiteral("grid/thickness"), m_thickness);
    s.setValue(QStringLiteral("grid/horizon"), m_horizon);
}

// ------------------------------------------------------------------ painting

void GridOverlay::paint(QPainter& p, const QRectF& videoRect) const
{
    if (m_active == None || m_opacity <= 0.0 || videoRect.isEmpty()) return;

    QColor c = m_color;
    c.setAlphaF(m_opacity);
    QPen pen(c, m_thickness);
    pen.setCosmetic(true);
    pen.setCapStyle(Qt::FlatCap);
    pen.setJoinStyle(Qt::MiterJoin);

    p.save();
    p.setClipRect(videoRect);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    if (m_active & Thirds)      drawThirds(p, videoRect, pen);
    if (m_active & CenterCross) drawCenterCross(p, videoRect, pen);
    if (m_active & Uniform)     drawUniform(p, videoRect, pen);
    if (m_active & Diagonal)    drawDiagonal(p, videoRect, pen);
    if (m_active & Golden)      drawGolden(p, videoRect, pen);
    if (m_active & SafeArea)    drawSafeArea(p, videoRect, pen);
    if (m_active & Perspective) drawPerspective(p, videoRect, pen);
    if (m_active & Horizon)     drawHorizon(p, videoRect, pen);

    p.restore();
}

void GridOverlay::drawThirds(QPainter& p, const QRectF& r, const QPen& pen) const
{
    p.setPen(pen);
    for (int i = 1; i < 3; ++i) {
        const double x = r.left() + r.width() * i / 3.0;
        const double y = r.top() + r.height() * i / 3.0;
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
    }
}

void GridOverlay::drawCenterCross(QPainter& p, const QRectF& r, const QPen& pen) const
{
    p.setPen(pen);
    const QPointF c = r.center();
    p.drawLine(QPointF(r.left(), c.y()), QPointF(r.right(), c.y()));
    p.drawLine(QPointF(c.x(), r.top()), QPointF(c.x(), r.bottom()));
    // Small center marker.
    const double rr = std::max(3.0, m_thickness * 2.5);
    p.drawEllipse(c, rr, rr);
}

void GridOverlay::drawUniform(QPainter& p, const QRectF& r, const QPen& pen) const
{
    p.setPen(pen);
    const int divisions = 10;
    for (int i = 1; i < divisions; ++i) {
        const double x = r.left() + r.width() * i / double(divisions);
        const double y = r.top() + r.height() * i / double(divisions);
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
    }
}

void GridOverlay::drawDiagonal(QPainter& p, const QRectF& r, const QPen& pen) const
{
    p.setPen(pen);
    // Corner to corner diagonals.
    p.drawLine(r.topLeft(), r.bottomRight());
    p.drawLine(r.topRight(), r.bottomLeft());
    // 45 degree lines through the center, clipped by the rectangle.
    const QPointF c = r.center();
    const double half = std::max(r.width(), r.height());
    p.drawLine(c + QPointF(-half, -half), c + QPointF(half, half));
    p.drawLine(c + QPointF(-half, half), c + QPointF(half, -half));
}

void GridOverlay::drawGolden(QPainter& p, const QRectF& r, const QPen& pen) const
{
    const double phi = 0.6180339887498949;
    p.setPen(pen);
    // Golden section lines on both axes.
    const double gx1 = r.left() + r.width() * (1.0 - phi);
    const double gx2 = r.left() + r.width() * phi;
    const double gy1 = r.top() + r.height() * (1.0 - phi);
    const double gy2 = r.top() + r.height() * phi;
    p.drawLine(QPointF(gx1, r.top()), QPointF(gx1, r.bottom()));
    p.drawLine(QPointF(gx2, r.top()), QPointF(gx2, r.bottom()));
    p.drawLine(QPointF(r.left(), gy1), QPointF(r.right(), gy1));
    p.drawLine(QPointF(r.left(), gy2), QPointF(r.right(), gy2));

    // Golden spiral: quarter arcs through the squares of the golden rectangle.
    QRectF rect = r;
    bool horizontal = r.width() >= r.height();  // cut a square off the right/bottom edge first
    for (int i = 0; i < 9; ++i) {
        const double side = std::min(rect.width(), rect.height());
        QRectF square;
        int corner;  // which corner of the remaining rect the arc bulges from
        if (horizontal) {
            square = QRectF(rect.right() - side, rect.top(), side, side);
            corner = (i % 4 == 0) ? 0 : (i % 4 == 1) ? 1 : (i % 4 == 2) ? 2 : 3;
            rect.setRight(rect.right() - side);
            horizontal = !horizontal;
        } else {
            square = QRectF(rect.left(), rect.bottom() - side, side, side);
            corner = (i % 4 == 0) ? 3 : (i % 4 == 1) ? 0 : (i % 4 == 2) ? 1 : 2;
            rect.setBottom(rect.bottom() - side);
            horizontal = !horizontal;
        }
        // Arc across the square, alternating sweep direction to spiral inward.
        QRectF arc = square;
        p.drawArc(arc, corner * 90 + 90, 90);
    }
}

void GridOverlay::drawSafeArea(QPainter& p, const QRectF& r, const QPen& pen) const
{
    auto inset = [](const QRectF& b, double margin) {
        return b.adjusted(b.width() * margin, b.height() * margin,
                          -b.width() * margin, -b.height() * margin);
    };
    // Action safe (93%) solid, title safe (90%) dashed.
    p.setPen(pen);
    p.drawRect(inset(r, 0.035));
    QPen dashed = pen;
    dashed.setStyle(Qt::DashLine);
    dashed.setDashPattern({ 5, 4 });
    p.setPen(dashed);
    p.drawRect(inset(r, 0.05));
}

void GridOverlay::drawPerspective(QPainter& p, const QRectF& r, const QPen& pen) const
{
    p.setPen(pen);
    const QPointF top = r.topLeft(), bottom = r.bottomRight();
    auto spokes = [&](const QPointF& vp) {
        const QPointF corners[] = { r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight() };
        for (const QPointF& c : corners) p.drawLine(vp, c);
    };
    // One point: a single vanishing point on the horizon.
    spokes(QPointF(r.center().x(), r.top() + r.height() * 0.5));
    // Two point: left and right vanishing points.
    spokes(QPointF(r.left() + r.width() * 0.15, r.top() + r.height() * 0.5));
    spokes(QPointF(r.left() + r.width() * 0.85, r.top() + r.height() * 0.5));
    // Three point: vertical vanishing points above and below.
    spokes(QPointF(r.center().x(), r.top() - r.height() * 0.35));
    spokes(QPointF(r.center().x(), r.bottom() + r.height() * 0.35));
    // Horizontals tying the one/two point grids together.
    for (int i = 1; i <= 3; ++i) {
        const double y = r.top() + r.height() * (0.5 + i * 0.12);
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        p.drawLine(QPointF(r.left(), 2 * r.center().y() - y), QPointF(r.right(), 2 * r.center().y() - y));
    }
}

void GridOverlay::drawHorizon(QPainter& p, const QRectF& r, const QPen& pen) const
{
    p.setPen(pen);
    const double y = r.top() + r.height() * m_horizon;
    p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
}
