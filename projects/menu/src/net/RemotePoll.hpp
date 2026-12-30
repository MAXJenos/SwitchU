#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

namespace switchu::remote {

// Owned by one menu instance. Only the one outstanding worker accesses the
// timestamps. Compare independent files separately (summing clock ticks can
// overflow and can also hide simultaneous changes).
struct RemotePoll {
    using Time = std::filesystem::file_time_type;
    Time layout{}, folders{}, customize{}, wallpaper{}, art{};
    std::uint64_t artId = 0;
    bool initialized = false;

    bool check(const std::string& root, std::uint64_t focus) {
        auto read = [&](const std::string& path) {
            std::error_code ec;
            const auto time = std::filesystem::last_write_time(root + path, ec);
            return ec ? Time::min() : time;
        };
        RemotePoll next;
        next.layout = read("/layout.json");
        next.folders = read("/folders.json");
        next.customize = read("/customize");
        next.wallpaper = read("/customize/wallpaper.json");
        next.artId = focus;
        if (focus != 0) {
            char path[48];
            std::snprintf(path, sizeof(path), "/steamgriddb/%016llX",
                          static_cast<unsigned long long>(focus));
            next.art = read(path);
        }
        const bool changed = initialized && (layout != next.layout || folders != next.folders
            || customize != next.customize || wallpaper != next.wallpaper
            || (focus == artId && art != next.art));
        next.initialized = true;
        *this = next;
        return changed;
    }
};

} // namespace switchu::remote
