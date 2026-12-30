#pragma once
#include <algorithm>
#include <cmath>

namespace switchu::hero {

// The GPU truncates the clip origin and size independently. Move the entire
// card by whole pixels, sharing one edge even at negative half-pixel offsets.
inline float pixels(double fraction, float extent) {
    return static_cast<float>(std::floor(fraction * extent + .5));
}
struct Slide {
    float outgoing, incoming;
};
inline Slide slide(float direction, float progress, float extent) {
    const float out = pixels(-direction * progress, extent);
    return {out, out + direction * extent};
}
inline float stripPixels(int slot, float offset, float extent) {
    return pixels(static_cast<double>(slot) - offset, extent);
}

// Let the wallpaper show through a quarter of the theme wash while a
// blank tile is exposed. Preserve both resting states and lock-screen fades.
inline float wallpaperReveal(float fade, bool crossing) {
    return crossing ? .25f + .75f * std::clamp(fade, 0.f, 1.f) : fade;
}
// Both the exposed background and the moving card use the active preset.
// Scale RGB together so even unusually bright dark-theme accents keep their hue.
template<typename Color>
inline Color maskColor(Color c, bool dark, float amount = 1.f) {
    if (!dark) return c;
    const float luma = .2126f*c.r + .7152f*c.g + .0722f*c.b;
    if (luma > .32f) {
        const float factor = 1.f - (1.f - .32f/luma) * amount;
        c.r *= factor; c.g *= factor; c.b *= factor;
    }
    return c;
}
inline constexpr float slideSeconds = .34f;
inline float gapWidth(float speed) { return .10f - .06f * std::clamp(speed, 0.f, 1.f); }
inline float ease(float t) {
    const float r = 1.f - std::clamp(t, 0.f, 1.f);
    return 1.f - r * r * r;
}

// Small initial displacement keeps a quick pass compact, with a continuous
// velocity through the hand-off to wallpaper instead of a hard stop at 10%.
inline float slideOut(float t) {
    t = std::clamp(t, 0.f, 1.f);
    const float u = t * (0.48f + 0.52f * t);
    return u * (0.65f + u * (1.70f - 1.35f * u));
}

// Tile coordinates remain untouched. Compress only the artwork strip while
// passing empty tiles, then expose the full wallpaper if focus actually stops.
inline float handoffDuration(float speed, float distance) {
    return std::max(.07f, (.23f - .09f * std::clamp(speed, 0.f, 1.f)) * distance);
}
struct Strip {
    bool blank = false;
    bool joining = false;
    bool reversing = false;
    float since = 0.f;
    float start = 0.f;
    float remaining = 0.f;
    float direction = 1.f;
    float gap = 0.f;
    float duration = .15f;
    int target = -1;

    void pass(float now) {
        if (blank) return;
        blank = true;
        joining = false;
        since = now;
    }
    float exitDistance(float raw, float now) const {
        const float limit = slideOut((now - since) / slideSeconds);
        return std::min(std::abs(raw), limit);
    }
    void arrive(int from, int to, float offset, float now, float speed) {
        joining = false;
        if (!blank) return;
        blank = false;
        reversing = from == to;
        if (from < 0 || to < 0 || std::abs(to - from) == 1) return;
        start = exitDistance(from - offset, now);
        start = std::min(1.f, start);
        target = to;
        direction = to > (reversing ? offset : static_cast<float>(from)) ? 1.f : -1.f;
        remaining = (to - offset) * direction;
        gap = gapWidth(speed);
        duration = handoffDuration(speed, reversing ? start : (start >= .999f ? 1.f : 1.f + gap - start));
        since = now;
        joining = true;
    }
    float position(int slot, bool current, float offset, float now) const {
        const float raw = slot - offset;
        if (blank && current) return std::copysign(exitDistance(raw, now), raw);
        if (!joining) return raw;
        // Track the live tile tween; a late SD read can arrive after it settles.
        const float timed = ease((now - since) / duration);
        const float follow = remaining > 0.08f
            ? 1.f - direction * (target - offset) / remaining : 0.f;
        // Once centered, keep the pair attached until the tile itself settles.
        const float p = std::clamp(std::max(timed, follow), 0.f, 1.f);
        if (reversing) return current ? direction * start * (1.f - p) : raw;
        if (start >= .999f) return current ? direction * (1.f - p) : -direction;
        const float u = start + (1.f + gap - start) * p;
        return direction * (current ? 1.f + gap - u : -u);
    }
};

} // namespace switchu::hero
