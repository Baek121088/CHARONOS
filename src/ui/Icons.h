#pragma once

#include <QIcon>
#include <QRectF>
#include <QString>
#include <QStringList>

// Lucide icons (https://lucide.dev) drawn from inline SVG on a 24x24 grid with rounded 1.6px
// strokes. Icons are tinted from the palette and rendered through a QIconEngine at the exact
// device pixel ratio, so they stay sharp at every Windows display scale.
//
// Every glyph is normalised when it is first drawn: its ink box is measured and the glyph is
// scaled and centred so the larger side is the same for all icons (17 of 24 units), with the
// stroke width compensated so lines keep one weight. Glyphs that replace each other in one
// button (play/pause, volume/mute, ...) share a scale.
namespace Icons {

QIcon icon(const QString& name);
QPixmap pixmap(const QString& name, const QColor& color, int size, qreal dpr = 0.0);
QRectF inkBounds(const QString& name);  // normalised ink box on the 24 grid (QA)
QStringList names();

} // namespace Icons
