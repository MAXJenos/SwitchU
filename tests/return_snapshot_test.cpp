#include "core/ReturnSnapshot.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <thread>

namespace snap = switchu::return_snapshot;
namespace fs = std::filesystem;

int main() {
    // The CI runner executes this in an empty disposable working directory.
    const fs::path file = "sdmc:/config/SwitchU/return_snapshot.bin";
    if (fs::exists("sdmc:") || !fs::create_directories(file.parent_path()))
        return 1;
    snap::Blob result;
    snap::Rgba ui{64, 64, 3, 0.5f, snap::Blob(64*64*4, 42), {8, 9}};
    snap::Rgba cached;
    auto gen = snap::begin();
    assert(snap::active() && !snap::get("art", 10, result));
    snap::prefetch(gen);
    snap::put("art", 10, {7, 8});
    snap::putRgba("ui", 33, ui);
    assert(snap::finish() && snap::savePending());
    snap::save();
    assert(fs::exists(file) && !snap::savePending());

    gen = snap::begin();
    assert(!snap::get("art", 10, result));
    snap::prefetch(gen);
    assert(!snap::get("art", 11, result));
    assert(snap::get("art", 10, result) && result[0] == 7);
    assert(snap::getRgba("ui", 33, cached));
    assert(cached.pixels == ui.pixels && cached.extra == ui.extra && cached.flags == 3);
    assert(snap::diskHits() == 2 && !snap::finish());

    // A new decode with identical size and stamp wins against a late worker.
    gen = snap::begin();
    snap::put("art", 10, {3, 4});
    snap::prefetch(gen);
    assert(snap::get("art", 10, result) && result[0] == 3 && !snap::diskHits());
    assert(snap::finish());
    snap::save();
    gen = snap::begin();
    snap::prefetch(gen - 1);
    assert(!snap::get("art", 10, result));
    snap::prefetch(gen);
    assert(snap::get("art", 10, result) && result[0] == 3);
    snap::invalidate("art");
    assert(!snap::get("art", 10, result) && !fs::exists(file));
    snap::put("art", 10, {5, 6});
    assert(snap::finish());
    snap::save();

    gen = snap::begin();
    snap::put("late", 1, {1});
    assert(!snap::finish());
    snap::prefetch(gen);
    assert(!snap::active() && !snap::savePending());
    gen = snap::begin();
    snap::prefetch(gen);
    snap::put("art", 10, {9, 9});
    assert(snap::finish());
    snap::cancelSave();
    snap::save();
    gen = snap::begin();
    snap::prefetch(gen);
    assert(snap::get("art", 10, result) && result[0] == 5);
    assert(!snap::finish());

    // Exercise reads racing with a publish, replacement and invalidation.
    for (int i = 0; i < 50; ++i) {
        gen = snap::begin();
        std::thread worker([gen]() { snap::prefetch(gen); });
        snap::put("art", 10, {2, 2});
        assert(snap::get("art", 10, result) && result[0] == 2);
        if (i == 49) snap::invalidate("");
        worker.join();
        if (i == 49) assert(!snap::get("art", 10, result));
        snap::finish();
        snap::cancelSave();
    }
    for (int damage = 0; damage < 2; ++damage) {
        gen = snap::begin();
        snap::prefetch(gen);
        snap::put("art", 10, {1, 2});
        assert(snap::finish());
        snap::save();
        if (damage == 0) {
            std::fstream corrupt(file, std::ios::binary | std::ios::in | std::ios::out);
            corrupt.seekp(-1, std::ios::end);
            corrupt.put('X');
        } else {
            fs::resize_file(file, 7);
        }
        gen = snap::begin();
        snap::prefetch(gen);
        assert(!snap::get("art", 10, result));
        assert(!snap::finish());
    }
}
