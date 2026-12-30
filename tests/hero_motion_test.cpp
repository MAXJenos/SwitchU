#include "widgets/HeroMotion.hpp"
#include <cassert>

int main() {
    using switchu::hero::Strip;
    for (int sign : {-1, 1}) {
        for (float speed : {0.f, 0.5f, 1.f}) {
            Strip s;
            s.pass(0.f);
            const int from = 5, to = from + sign * 2;
            const float mid = from + sign;
            assert(std::abs(s.position(from, true, mid, .15f)) <= .101f);
            s.arrive(from, to, mid, .15f, speed);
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
            assert(!s.joining);
            s.pass(2.f);
            s.arrive(from, from, mid, 2.1f, speed);
            assert(std::abs(s.position(from, true, mid, 2.1f)) <= .101f);
        }
    }
}
