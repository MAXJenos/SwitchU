#pragma once

#include <nxui/core/Types.hpp>
#include <algorithm>
#include <cmath>

namespace switchu::folders {

// Shared by the folder icon, the folder options screen and the page indicator.
inline constexpr int kFolderColorTransparent = 10;
inline constexpr int kFolderColorFrosted = 11;
inline constexpr int kFolderColorStandardCount = 10;

inline nxui::Color colorForIndex(int index) {
    if (index == kFolderColorTransparent)
        return nxui::Color(1.f, 1.f, 1.f, 0.08f);
    if (index == kFolderColorFrosted)
        return nxui::Color(0.82f, 0.88f, 0.97f, 0.42f);
    static const nxui::Color kColors[] = {
        {0.22f, 0.68f, 0.86f, 1.f}, // light blue
        {0.28f, 0.82f, 0.31f, 1.f}, // green
        {0.98f, 0.77f, 0.12f, 1.f}, // yellow
        {1.00f, 0.49f, 0.13f, 1.f}, // orange
        {0.93f, 0.28f, 0.30f, 1.f}, // red
        {0.94f, 0.30f, 0.64f, 1.f}, // pink
        {0.57f, 0.29f, 0.88f, 1.f}, // purple
        {0.38f, 0.40f, 0.43f, 1.f}, // grey
        {0.10f, 0.70f, 0.64f, 1.f}, // teal
        {0.68f, 0.46f, 0.28f, 1.f}, // brown
    };
    constexpr int kCount = static_cast<int>(sizeof(kColors) / sizeof(kColors[0]));
    return kColors[std::clamp(index, 0, kCount - 1)];
}

constexpr int kFolderColorCount = 12;
constexpr int kFolderColorMaxIndex = kFolderColorCount - 1;

inline nxui::Color colorFromHsl(int hueDeg, int satPct, int lightPct) {
    return nxui::Color::fromHSL(
        static_cast<float>(std::clamp(hueDeg, 0, 360)) / 360.f,
        static_cast<float>(std::clamp(satPct, 0, 100)) / 100.f,
        static_cast<float>(std::clamp(lightPct, 0, 100)) / 100.f,
        1.f);
}

// Converts an existing palette preset to hue (0–360°), saturation and
// lightness (0–100%). Used when loading folders saved before HSL colors.
inline void presetColorHsl(int index, int& hueDeg, int& satPct, int& lightPct) {
    const nxui::Color c = colorForIndex(index);
    float h = 0.f, s = 0.f, l = 0.f;
    c.toHSL(h, s, l);
    hueDeg = static_cast<int>(std::lround(h * 360.f)) % 360;
    satPct = static_cast<int>(std::lround(s * 100.f));
    lightPct = static_cast<int>(std::lround(l * 100.f));
}

// Resolved folder accent: transparent/frosted keep their special rendering;
// otherwise the HSL values win (hue < 0 falls back to the legacy preset).
inline nxui::Color resolveColor(int colorIndex, int hueDeg, int satPct, int lightPct) {
    if (colorIndex == kFolderColorTransparent || colorIndex == kFolderColorFrosted)
        return colorForIndex(colorIndex);
    if (hueDeg >= 0)
        return colorFromHsl(hueDeg, satPct, lightPct);
    return colorForIndex(colorIndex);
}

} // namespace switchu::folders
