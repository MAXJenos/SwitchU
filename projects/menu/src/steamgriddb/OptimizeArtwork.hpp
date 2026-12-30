#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace switchu::optimize {
struct Job {
    std::atomic<bool> busy{}, stop{};
    std::atomic<unsigned> total{}, done{}, changed{}, errors{};
    std::atomic<std::uint64_t> saved{};
    bool begin();
    void run(const std::string& root, const std::string& token = {});
    void poll(const std::string& root);
    std::string summary() const;
};
// One operation per menu. Only a fixed request file is accepted, never paths.
inline Job job;
inline constexpr auto root = "sdmc:/config/SwitchU";
}
