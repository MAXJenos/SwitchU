#include "widgets/HeroMotion.hpp"
#include <cassert>

int main() {
    for (int size : {720, 1280, 1080, 1920}) {
        for (int i = 0; i <= size * 8; ++i) {
            const float t = float(i) / (size * 8);
            for (int dir : {-1, 1}) {
                auto pair = switchu::hero::slide(dir, t, size);
                const float left = std::min(pair.outgoing, pair.incoming);
                const float right = std::max(pair.outgoing, pair.incoming);
                assert(left <= 0 && right >= 0 && left + size == right);
                assert(int(left + size) + int(size - right) == size);
                assert(std::abs(pair.outgoing + dir*t*size) <= .501f);
                const float offset = dir * t;
                const float a = switchu::hero::stripPixels(0, offset, size);
                const float b = switchu::hero::stripPixels(dir, offset, size);
                assert(b - a == dir * size && a == pair.outgoing);
            }
        }
        assert(switchu::hero::slide(1, 1.f - 1.f/size, size).incoming == 1);
    }
    using switchu::hero::Strip;
    using switchu::hero::wallpaperReveal;
    assert(wallpaperReveal(0.f,false)==0.f && wallpaperReveal(1.f,true)==1.f);
    assert(wallpaperReveal(0.f,true)==.25f && wallpaperReveal(.5f,true)==.625f);
    struct RGB {float r,g,b;};
    using switchu::hero::maskColor;
    assert(maskColor(RGB{1,1,1},true).r < .321f);
    assert(maskColor(RGB{1,1,1},false).r == 1.f);
    assert(maskColor(RGB{.1f,.2f,.3f},true).g == .2f);
    float value=0;
    for(int frame=0;frame<80;++frame) {
        float target=wallpaperReveal(std::min(1.f,frame/20.f),frame<20);
        float next=value+(target-value)*(8.f/60);
        assert(next>=value && next-value<.08f);
        value=next;
    }
    assert(value>.999f);
    for (int sign : {-1, 1}) {
        for (float speed : {0.f, 0.5f, 1.f}) {
            Strip s;
            s.pass(0.f);
            const int from = 5, to = from + sign * 2;
            const float mid = from + sign;
            float prior = 0.f;
            for (int frame = 1; frame <= 20; ++frame) {
                const float d = std::abs(s.position(from, true, mid, frame / 60.f));
                const float grid = switchu::hero::slideOut((frame / 60.f) / switchu::hero::slideSeconds);
                assert(std::abs(grid - d) < .0001f);
                assert(d > prior && d - prior < .11f);
                prior = d;
            }
            const float before = s.position(from, true, mid, .15f);
            s.arrive(from, to, mid, .15f, speed);
            assert(std::abs(s.position(from, false, mid, .15f) - before) < .001f);
            for (int i = 0; i <= 20; ++i) {
                const float offset = mid + sign * i / 20.f;
                const float time = .15f + i * .008f;
                const float old = s.position(from, false, offset, time);
                const float next = s.position(to, true, offset, time);
                const float width = std::abs(next - old) - 1.f;
                assert(width >= .039f && width <= .101f);
                assert(std::abs(next) < 1.001f || std::abs(old) < 1.f);
            }
            assert(std::abs(s.position(to, true, to, .31f)) < .001f);
            s.pass(1.f);
            assert(std::abs(s.position(to, true, mid, 1.45f)) >= .999f);
            s.arrive(to, from, mid, 1.45f, speed);
            assert(s.joining);
            assert(std::abs(s.position(from, true, mid, 1.45f)) > .999f);
            assert(std::abs(s.position(from, true, from, 1.75f)) < .001f);
            s.pass(2.f);
            const float back = s.position(from, true, mid, 2.1f);
            s.arrive(from, from, mid, 2.1f, speed);
            assert(std::abs(s.position(from, true, mid, 2.1f) - back) < .001f);
        }
    }
}
