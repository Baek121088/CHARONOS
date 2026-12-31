#pragma once

// Application design tokens. The widgets still use Qt layouts, but spacing, control heights,
// type sizes and the icon grid are named here so new UI and the global stylesheet share one
// scale instead of accumulating one-off pixel values.
namespace Ui {

// 4px spacing rhythm.
constexpr int space1 = 4;
constexpr int space2 = 8;
constexpr int space3 = 12;
constexpr int space4 = 16;
constexpr int space5 = 24;

// Corner radii.
constexpr int radiusSm = 4;
constexpr int radiusMd = 6;
constexpr int radiusLg = 8;

// Controls.
constexpr int controlSm = 28;
constexpr int controlMd = 32;
constexpr int controlLg = 36;
constexpr int iconSm = 14;
constexpr int iconMd = 16;
constexpr int iconLg = 18;
constexpr int iconXl = 20;

// Chrome.
constexpr int panelHeaderHeight = 32;
constexpr int bottomBarHeight = 48;
constexpr int dialogSidebarWidth = 152;
constexpr int dialogMargin = 20;
constexpr int dialogFooterHeight = 64;

// Type scale, logical pixels (13px base).
constexpr int fontMicro = 11;
constexpr int fontSmall = 12;
constexpr int fontBody = 13;
constexpr int fontTitle = 16;
constexpr int fontDisplay = 20;

} // namespace Ui
