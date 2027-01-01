#pragma once
#include <switch.h>
#include <cstdio>

// One HOME attempt per boot. The two processes never contend for a log file.
// No persistent descriptors, game IDs, per-frame writes or worker threads.
namespace switchu::home_trace {
inline constexpr const char* armPath = "sdmc:/config/SwitchU/home_probe.tmp";
inline constexpr const char* menuPath = "sdmc:/config/SwitchU/home_menu.txt";
inline constexpr const char* hostPath = "sdmc:/config/SwitchU/home_daemon.txt";
inline const char* path = nullptr;
inline void mark(const char* stage, unsigned result = 0, bool reset = false) {
    if (!path) return;
    const auto ms = armTicksToNs(armGetSystemTick()) / 1000000ULL;
    if (auto* f = std::fopen(path, reset ? "wb" : "ab")) {
        std::fprintf(f, "%llu %s 0x%X\n", static_cast<unsigned long long>(ms), stage, result);
        std::fclose(f);
    }
}
inline void beginHost() {
    static bool attempted = false;
    if (attempted) return;
    attempted = true;
    path = hostPath;
    mark("home-request", 0, true);
    std::remove(menuPath);
    if (auto* f = std::fopen(armPath, "wb")) std::fclose(f);
}
inline void beginMenu() {
    if (std::remove(armPath) == 0) {
        path = menuPath;
        mark("sd-mounted", 0, true);
    }
}
inline void end() { path = nullptr; }
} // namespace switchu::home_trace
