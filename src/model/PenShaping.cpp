#include "PenShaping.h"

#include <QSettings>

#include <algorithm>
#include <cmath>

PenSettings PenSettings::load()
{
    const QSettings q;
    PenSettings s;
    s.usePressure = q.value(QStringLiteral("pen/usePressure"), s.usePressure).toBool();
    s.pressureCurve = q.value(QStringLiteral("pen/pressureCurve"), s.pressureCurve).toInt();
    s.minPressure = q.value(QStringLiteral("pen/minPressure"), s.minPressure).toInt();
    s.stabilizer = q.value(QStringLiteral("pen/stabilizer"), s.stabilizer).toInt();
    s.taper = q.value(QStringLiteral("pen/taper"), s.taper).toInt();
    s.taperLength = q.value(QStringLiteral("pen/taperLength"), s.taperLength).toInt();
    return s.normalized();
}

void PenSettings::save() const
{
    const PenSettings s = normalized();
    QSettings q;
    q.setValue(QStringLiteral("pen/usePressure"), s.usePressure);
    q.setValue(QStringLiteral("pen/pressureCurve"), s.pressureCurve);
    q.setValue(QStringLiteral("pen/minPressure"), s.minPressure);
    q.setValue(QStringLiteral("pen/stabilizer"), s.stabilizer);
    q.setValue(QStringLiteral("pen/taper"), s.taper);
    q.setValue(QStringLiteral("pen/taperLength"), s.taperLength);
}

PenSettings PenSettings::normalized() const
{
    PenSettings s = *this;
    s.pressureCurve = std::clamp(s.pressureCurve, int(Soft), int(Firm));
    s.minPressure = std::clamp(s.minPressure, 0, 100);
    s.stabilizer = std::clamp(s.stabilizer, 0, 100);
    s.taper = std::clamp(s.taper, int(TaperOff), int(TaperEnd));
    s.taperLength = std::clamp(s.taperLength, 1, 40);
    return s;
}

namespace PenShaping {

float shapePressure(float raw, const PenSettings& settings)
{
    const PenSettings s = settings.normalized();
    if (!s.usePressure) return 1.0f;
    double p = std::isfinite(raw) ? std::clamp(double(raw), 0.0, 1.0) : 1.0;
    // Soft: light touches already give a wide line. Firm: it takes pressure to get width.
    if (s.pressureCurve == PenSettings::Soft) p = std::pow(p, 0.55);
    else if (s.pressureCurve == PenSettings::Firm) p = std::pow(p, 1.8);
    const double floor = s.minPressure / 100.0;
    return float(floor + (1.0 - floor) * p);
}

double stringLengthPx(int stabilizer)
{
    return std::clamp(stabilizer, 0, 100) * 0.3;
}

QPointF stabilize(const QPointF& ink, const QPointF& input, double stringLength)
{
    if (!(stringLength > 0.0)) return input;
    const QPointF d = input - ink;
    const double dist = std::hypot(d.x(), d.y());
    if (dist <= stringLength) return ink;
    return ink + d * ((dist - stringLength) / dist);
}

void applyTaper(Annotation& a, const QSizeF& media, const PenSettings& settings)
{
    const PenSettings s = settings.normalized();
    if (s.taper == PenSettings::TaperOff || a.type != QLatin1String("stroke") || a.penStyle == QLatin1String("highlighter"))
        return;
    const qsizetype n = a.points.size();
    if (n < 3) return;
    QVector<double> along(n, 0.0);
    for (qsizetype i = 1; i < n; ++i) {
        const QPointF d = a.points[i] - a.points[i - 1];
        along[i] = along[i - 1] + std::hypot(d.x() * media.width(), d.y() * media.height());
    }
    const double total = along.last();
    const double width = std::max(0.1, a.size);
    if (total < width * 2.0) return;  // a dot or a tiny tick: nothing to taper
    const bool start = s.taper == PenSettings::TaperBoth || s.taper == PenSettings::TaperStart;
    const bool end = s.taper == PenSettings::TaperBoth || s.taper == PenSettings::TaperEnd;
    const double length = std::min(s.taperLength * width, total * (start && end ? 0.5 : 0.9));
    if (!(length > 0.0)) return;
    const bool hadPressure = a.pressures.size() == n;
    if (!hadPressure) a.pressures = QVector<float>(n, 1.0f);
    auto ease = [](double t) { return t >= 1.0 ? 1.0 : std::sin(std::max(0.0, t) * 1.5707963267948966); };
    for (qsizetype i = 0; i < n; ++i) {
        double f = 1.0;
        if (start) f = std::min(f, ease(along[i] / length));
        if (end) f = std::min(f, ease((total - along[i]) / length));
        a.pressures[i] = float(a.pressures[i] * f);
    }
}

} // namespace PenShaping
