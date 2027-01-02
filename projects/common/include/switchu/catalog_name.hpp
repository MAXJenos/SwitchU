#pragma once
#include <cstdint>
#include <string_view>

namespace switchu::catalog {
// A temporary ID in applist.bin or a legacy .meta is not a resolved name.
// Only match this title's own ID. Keep other hexadecimal-looking names.
inline bool missingName(std::string_view name, std::uint64_t id) {
    if (name.empty()) return true;
    if (name.size() != 16) return false;
    for (auto it = name.rbegin(); it != name.rend(); ++it, id >>= 4) {
        char c = *it;
        if (c >= 'a' && c <= 'f') c -= 'a' - 'A';
        if (c != "0123456789ABCDEF"[id & 15u]) return false;
    }
    return true;
}

// Prefer a localized title. A late catalog refresh containing a placeholder
// must not undo a name already resolved by this menu session.
inline std::string_view chooseName(std::uint64_t id, std::string_view incoming,
                                   std::string_view previous, std::string_view english) {
    if (!missingName(incoming, id)) return incoming;
    if (!missingName(previous, id)) return previous;
    if (!missingName(english, id)) return english;
    return incoming;
}

inline bool needsMeta(std::string_view name, std::uint64_t id, bool lean,
                      bool prefetchIcons, bool userKnown) {
    return missingName(name, id) || (!lean && (prefetchIcons || !userKnown));
}
} // namespace switchu::catalog
