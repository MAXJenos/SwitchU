#include <switchu/catalog_name.hpp>
#include "core/LeaveFrameCache.hpp"
#include <cassert>
#include <filesystem>

int main() {
    constexpr std::uint64_t a = 0x0100abcdef001000ULL, b = a + 0x1000;
    constexpr auto tid = "0100ABCDEF001000";
    using namespace switchu::catalog;
    assert(missingName(tid, a) && missingName("0100abcdef001000", a));
    assert(missingName("", a) && !missingName(tid, b));
    for (bool lean : {false, true}) {
        assert(needsMeta(tid, a, lean, false, true));
        assert(needsMeta("", a, lean, false, false));
        assert(!needsMeta("测试游戏", a, lean, false, true));
    }
    assert(!needsMeta("测试游戏", a, true, true, false));
    assert(chooseName(a, tid, "测试游戏", "Game") == "测试游戏");
    assert(chooseName(a, "新游戏", tid, "Game") == "新游戏");
    assert(chooseName(a, tid, "", "Game") == "Game");
    assert(chooseName(a, tid, "", "") == tid);

    namespace cache = LeaveFrameCache;
    if (std::filesystem::exists("sdmc:")) return 1;
    LeaveFrameImage image;
    LeaveFrameSession session;
    session.valid = true;
    const std::vector<std::uint8_t> pixelsA(4*4*4, 1), pixelsB(4*4*4, 2);
    assert(!cache::loadLock(a, image));
    assert(cache::saveToPath(cache::kLockPath, session, pixelsA.data(), 4, 4, false));
    assert(!cache::loadLock(a, image)); // untagged frame from earlier build
    session.focusTitleId = a;
    assert(cache::saveToPath(cache::kLockPath, session, pixelsA.data(), 4, 4, false));
    assert(cache::loadLock(a, image) && image.rgba == pixelsA);
    assert(!cache::loadLock(b, image) && image.rgba.empty());
    assert(!cache::loadLock(0, image));
    session.focusTitleId = b;
    assert(cache::saveToPath(cache::kLockPath, session, pixelsB.data(), 4, 4, false));
    assert(cache::loadLock(b, image) && image.rgba == pixelsB);
    assert(!cache::loadLock(a, image) && !image.valid());
    assert(cache::saveToPath(cache::kPath, session, pixelsB.data(), 4, 4, false));
    assert(cache::load(session, image) && session.focusTitleId == b && image.rgba == pixelsB);
    std::filesystem::resize_file(cache::kLockPath, 57);
    assert(!cache::loadLock(b, image) && image.rgba.empty());
}
