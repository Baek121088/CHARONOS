#pragma once

#include <QList>
#include <QSize>
#include <QString>

#include <algorithm>
#include <cmath>

// Pure helpers shared by the playback resolution selector and the renderer. Keeping the choice
// and the output geometry in one place prevents offering downsample steps the renderer cannot
// produce, and keeps portrait / unusual aspect ratios aligned.
namespace PlaybackResolution {

inline constexpr int Steps[] = { 2160, 1440, 1080, 720, 480, 360 };

// Only genuine reductions of the source height are meaningful; upscaling is never offered.
inline QList<int> available(int sourceHeight)
{
    QList<int> out;
    if (sourceHeight <= 0) return out;
    for (int h : Steps)
        if (h < sourceHeight) out << h;
    return out;
}

// A selection that the newly displayed source cannot support falls back to the original size.
inline int clampSelection(int height, int sourceHeight)
{
    return (height > 0 && (sourceHeight <= 0 || height >= sourceHeight)) ? 0 : height;
}

// Output picture size for a selected height. 0 (or an unsupported height) keeps the native size.
// Width follows the source aspect, rounded to an even pixel so chroma subsampling stays exact.
inline QSize outputSize(QSize src, int height)
{
    if (height < 2 || src.width() < 2 || src.height() <= height) return src;
    int w = int(std::lround(double(src.width()) * height / double(src.height())));
    w = std::max(2, std::min(src.width(), w & ~1));
    return QSize(w, height);
}

// Label for the toolbar control when the original (unscaled) picture is shown. Derived from the
// source media height only; the viewport size and playback downsample step are never used.
inline QString sourceLabel(QSize source)
{
    return source.height() > 0 ? QStringLiteral("%1p").arg(source.height()) : QStringLiteral("Unknown");
}

// Label for a selected downsample step.
inline QString stepLabel(int height) { return QStringLiteral("%1p").arg(height); }

} // namespace PlaybackResolution
