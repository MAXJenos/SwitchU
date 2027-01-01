#pragma once

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace switchu::gifts {

struct TitleRecordStamp {
    std::uint64_t updated = 0;
    std::uint8_t lastEvent = 0;
};

// Persists which title IDs HOME has already seen, and which are still wrapped.
// First catalog seed grandfathers the current library (seen, not gifted) so
// enabling "Gift wrap new installs" only wraps titles that appear afterward.
class GiftWrapStore final {
public:
    static constexpr const char* kPath = "sdmc:/config/SwitchU/gifts.json";
    static constexpr const char* kTempPath = "sdmc:/config/SwitchU/gifts.tmp";
    static constexpr const char* kBackupPath = "sdmc:/config/SwitchU/gifts.bak";

    bool load();
    bool save() const;

    bool isGifted(std::uint64_t titleId) const;
    std::size_t giftedCount() const { return m_gifted.size(); }
    const std::unordered_set<std::uint64_t>& gifted() const { return m_gifted; }

    // Diff catalog against seen. First call seeds all as seen (no gifts).
    // Later: brand-new IDs become gifted when wrapNew is true; always marked seen.
    // records: NS application record stamps; a LocalInstalled event with a
    // changed stamp re-wraps updated/reinstalled titles (also when wrapNew).
    // Returns true if the store changed.
    bool noteCatalogTitles(const std::vector<std::uint64_t>& titleIds, bool wrapNew,
                           const std::unordered_map<std::uint64_t, TitleRecordStamp>* records = nullptr,
                           bool* outGiftStateChanged = nullptr);

    bool unwrap(std::uint64_t titleId);
    bool unwrapAll();
    // Manual re-wrap for an already-seen title (Data Management / hold Plus).
    bool wrap(std::uint64_t titleId);
    // Drop wrap state without forgetting seen (feature toggled off).
    bool clearGifts();
    bool forget(std::uint64_t titleId);

private:
    std::unordered_set<std::uint64_t> m_seen;
    std::unordered_set<std::uint64_t> m_gifted;
    std::unordered_map<std::uint64_t, TitleRecordStamp> m_records;
    bool m_seeded = false;
    bool m_recordsPresent = false;
};

} // namespace switchu::gifts
