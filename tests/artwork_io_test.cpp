#include "net/RemotePoll.hpp"
#include "steamgriddb/ArtworkCleanup.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

int main() {
    const auto root = fs::temp_directory_path() / ("switchu-artwork-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 1;
    const auto art = root / "steamgriddb";
    switchu::remote::RemotePoll poll;
    assert(!poll.check(root.string(), 0));
    std::ofstream(root / "folders.json") << "{}";
    assert(poll.check(root.string(), 0));
    assert(!poll.check(root.string(), 0));
    fs::create_directory(root / "customize");
    assert(poll.check(root.string(), 0));
    std::ofstream(root / "customize/wallpaper.json") << "{}";
    assert(poll.check(root.string(), 0));
    const auto focused = art / "010000000000000A";
    fs::create_directories(focused);
    assert(!poll.check(root.string(), 0x010000000000000AULL));
    fs::remove(focused);
    assert(poll.check(root.string(), 0x010000000000000AULL));
    assert(!poll.check(root.string(), 0));

    const char* protectedNames[] = {"010000000000000a", "F100000000000001",
        "F200000000000002", "f300000000000001", "0000000000000000",
        "not-a-title", "ABCDEF012345678X", "thumb-cache"};
    for (const auto* name : protectedNames) fs::create_directory(art / name);
    const auto orphan = art / "010000000000000B";
    fs::create_directory(orphan);
    std::ofstream(orphan / "widehero.img") << "test";
    std::ofstream(art / "010000000000000C") << "file";
    const std::vector<std::uint64_t> keep{0x010000000000000AULL,
        0xF100000000000001ULL, 0xF200000000000002ULL};
    assert(steamgriddb::removeUnusedArtwork(art, keep) == 1);
    assert(!fs::exists(orphan));
    for (const auto* name : protectedNames) assert(fs::exists(art / name));
    assert(fs::is_regular_file(art / "010000000000000C"));
    assert(steamgriddb::removeUnusedArtwork(art, keep) == 0);
    fs::remove_all(root);
}
