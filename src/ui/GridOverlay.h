#pragma once

#include <QColor>
#include <QMetaType>
#include <QString>

class QPainter;
class QRectF;

// Analysis grid overlays drawn over the video picture in the viewport. Eight
// independent overlays (rule of thirds, center crosshair, uniform, diagonal,
// golden ratio, safe area, perspective, horizon). Appearance (opacity, colour, line thickness) is global and applies
// to every active overlay at once. State persists via QSettings.
//
// The overlay draws in widget coordinates: the caller passes the video rectangle
// in widget pixels (the same rect the video texture is drawn into) and the grid
// is clipped to exactly that rectangle, so it stays aligned with the picture at
// any zoom, letterboxing or window size.
class GridOverlay {
public:
    enum Overlay : quint32 {
        None        = 0,
        Thirds      = 1u << 0,  // rule of thirds, 3x3 composition grid
        CenterCross = 1u << 1,  // horizontal + vertical center lines
        Uniform     = 1u << 2,  // equally spaced horizontal and vertical lines
        Diagonal    = 1u << 3,  // diagonals + 45 degree lines
        Golden      = 1u << 4,  // golden ratio divisions + golden spiral
        SafeArea    = 1u << 5,  // action safe + title safe rectangles
        Perspective = 1u << 6,  // one/two/three point perspective guides
        Horizon     = 1u << 7,  // adjustable horizontal reference line
    };

    GridOverlay();

    // ---- overlay state (independent toggles, simultaneous activation) ----
    bool isActive(Overlay o) const { return (m_active & o) != 0; }
    void setActive(Overlay o, bool on);
    void toggle(Overlay o);
    quint32 active() const { return m_active; }

    // ---- global appearance (Settings > Grid Settings) ----
    double opacity() const { return m_opacity; }          // 0..1
    void setOpacity(double v);                            // 0..1, clamps
    QColor color() const { return m_color; }
    void setColor(const QColor& c);
    double thickness() const { return m_thickness; }      // device px
    void setThickness(double px);                         // 1..4, clamps

    // ---- horizon line position, 0..1 of the video height ----
    double horizonPosition() const { return m_horizon; }
    void setHorizonPosition(double v);

    // Paint every active overlay into `videoRect` (widget pixels). The painter
    // must be in widget coordinates (identity world transform). Nothing is drawn
    // outside the rectangle.
    void paint(QPainter& p, const QRectF& videoRect) const;

    // Persistence (QSettings).
    void load();
    void save() const;

private:
    void drawThirds(QPainter& p, const QRectF& r, const QPen& pen) const;
    void drawCenterCross(QPainter& p, const QRectF& r, const QPen& pen) const;
    void drawUniform(QPainter& p, const QRectF& r, const QPen& pen) const;
    void drawDiagonal(QPainter& p, const QRectF& r, const QPen& pen) const;
    void drawGolden(QPainter& p, const QRectF& r, const QPen& pen) const;
    void drawSafeArea(QPainter& p, const QRectF& r, const QPen& pen) const;
    void drawPerspective(QPainter& p, const QRectF& r, const QPen& pen) const;
    void drawHorizon(QPainter& p, const QRectF& r, const QPen& pen) const;

    quint32 m_active = None;
    double m_opacity = 0.5;
    QColor m_color{ 255, 255, 255 };
    double m_thickness = 1.0;
    double m_horizon = 0.5;
};