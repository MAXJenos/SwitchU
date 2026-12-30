#pragma once

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

namespace steamgriddb {

inline int removeUnusedArtwork(const std::filesystem::path& root,
                               const std::vector<std::uint64_t>& keepIds) {
    const std::unordered_set<std::uint64_t> keep(keepIds.begin(), keepIds.end());
    int removed = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(root, ec), end;
         !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (name.size() != 16) continue;
        std::uint64_t id = 0;
        const auto* last = name.data() + name.size();
        const auto parsed = std::from_chars(name.data(), last, id, 16);
        // F3 is reserved for system shortcuts, outside the installed catalog.
        if (parsed.ec != std::errc{} || parsed.ptr != last || id == 0
            || (id >> 32) == 0xF3000000ULL || keep.count(id)) continue;
        std::error_code entryError;
        if (!it->is_directory(entryError) || entryError) continue;
        const auto count = std::filesystem::remove_all(it->path(), entryError);
        if (!entryError && count > 0) ++removed;
    }
    return removed;
}

} // namespace steamgriddb
