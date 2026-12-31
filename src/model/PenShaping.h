#pragma once

#include "Annotation.h"

#include <QPointF>
#include <QSizeF>

// Freehand stroke shaping for the Pencil / Pen / Highlighter tools (Item #29).
//
// Everything here runs while a stroke is captured, so the saved annotation already holds the
// final points and pressures: projects open the same everywhere and the painter stays unchanged.
// The defaults reproduce the strokes of earlier versions exactly.
struct PenSettings {
    enum Curve { Soft = 0, Linear = 1, Firm = 2 };
    enum Taper { TaperOff = 0, TaperBoth = 1, TaperStart = 2, TaperEnd = 3 };

    bool usePressure = true;  // tablet pressure changes the width (off: constant width)
    int pressureCurve = Linear;
    int minPressure = 0;      // 0..100 %: floor for light touches
    int stabilizer = 0;       // 0..100: pulled-string smoothing, 100 = 30 screen px string
    int taper = TaperOff;     // tapered ends (Pen / Pencil; the highlighter keeps flat tips)
    int taperLength = 6;      // 1..40 brush widths

    static PenSettings load();  // QSettings "pen/..."
    void save() const;
    PenSettings normalized() const;
    bool operator==(const PenSettings& o) const = default;
};

namespace PenShaping {

// Raw tablet pressure (0..1) -> stored pressure: response curve, then the minimum floor.
float shapePressure(float raw, const PenSettings& s);

// Pulled-string stabilizer: the ink follows the cursor on a string of `stringLength` (same units
// as the points). Movement inside the string is ignored, so hand jitter disappears and curves
// come out smooth without depending on the mouse / tablet event rate.
QPointF stabilize(const QPointF& ink, const QPointF& input, double stringLength);

// String length in screen pixels for a stabilizer value 0..100.
double stringLengthPx(int stabilizer);

// Tapers the ends of a finished stroke by scaling its pressures (a mouse stroke gets pressures).
// Lengths are measured in media pixels along the stroke. Highlighter strokes are left alone.
void applyTaper(Annotation& a, const QSizeF& media, const PenSettings& s);

} // namespace PenShaping
