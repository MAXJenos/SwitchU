#pragma once
#include <algorithm>
#include <cmath>

namespace switchu::hero {

inline float ease(float t) {
    const float r = 1.f - std::clamp(t, 0.f, 1.f);
    return 1.f - r * r * r;
}

// Tile coordinates remain untouched. Compress only the artwork strip while
// passing empty tiles, then expose the full wallpaper if focus actually stops.
struct Strip {
    bool blank = false;
    bool joining = false;
    bool reversing = false;
    float since = 0.f;
    float start = 0.f;
    float remaining = 0.f;
    float direction = 1.f;
    float gap = 0.f;
    int target = -1;

    void pass(float now) {
        if (blank) return;
        blank = true;
        joining = false;
        since = now;
    }
    float exitDistance(float raw, float now) const {
        const float t = std::clamp((now - since - 0.18f) / 0.20f, 0.f, 1.f);
        const float limit = 0.10f + 0.90f * t * t * (3.f - 2.f * t);
        return std::min(std::abs(raw), limit);
    }
    void arrive(int from, int to, float offset, float now, float speed) {
        joining = false;
        if (!blank) return;
        blank = false;
        reversing = from == to;
        if (from < 0 || to < 0 || std::abs(to - from) == 1) return;
        start = exitDistance(from - offset, now);
        if (start >= 0.999f) return;
        target = to;
        direction = to > (reversing ? offset : static_cast<float>(from)) ? 1.f : -1.f;
        remaining = (to - offset) * direction;
        gap = 0.10f - 0.06f * speed;
        since = now;
        joining = true;
    }
    float position(int slot, bool current, float offset, float now) const {
        const float raw = slot - offset;
        if (blank && current) return std::copysign(exitDistance(raw, now), raw);
        if (!joining) return raw;
        // Track the live tile tween; a late SD read can arrive after it settles.
        const float timed = ease((now - since) / 0.15f);
        const float follow = remaining > 0.08f
            ? 1.f - direction * (target - offset) / remaining : 0.f;
        const float p = std::clamp(std::max(timed, follow), 0.f, 1.f);
        if (reversing) return current ? direction * start * (1.f - p) : raw;
        const float u = start + (1.f + gap - start) * p;
        return direction * (current ? 1.f + gap - u : -u);
    }
};

} // namespace switchu::hero
