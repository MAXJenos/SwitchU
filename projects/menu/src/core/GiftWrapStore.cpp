#include "GiftWrapStore.hpp"

#include "DebugLog.hpp"
#include <switchu/sd_commit.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <algorithm>

namespace switchu::gifts {
namespace {

std::string titleIdString(std::uint64_t titleId) {
    std::ostringstream stream;
    stream << std::uppercase << std::hex << std::setw(16) << std::setfill('0')
           << titleId;
    return stream.str();
}

bool parseTitleId(const nlohmann::json& value, std::uint64_t& titleId) {
    try {
        if (value.is_string()) {
            const std::string text = value.get<std::string>();
            std::size_t consumed = 0;
            titleId = std::stoull(text, &consumed, 16);
            return consumed == text.size() && titleId != 0;
        }
        if (value.is_number_unsigned()) {
            titleId = value.get<std::uint64_t>();
            return titleId != 0;
        }
    } catch (...) {
    }
    return false;
}

void readIdSet(const nlohmann::json& root, const char* key,
               std::unordered_set<std::uint64_t>& out) {
    const auto it = root.find(key);
    if (it == root.end() || !it->is_array())
        return;
    for (const auto& item : *it) {
        std::uint64_t titleId = 0;
        if (parseTitleId(item, titleId))
            out.insert(titleId);
    }
}

nlohmann::json writeIdSet(const std::unordered_set<std::uint64_t>& ids) {
    nlohmann::json arr = nlohmann::json::array();
    for (const std::uint64_t id : ids)
        arr.push_back(titleIdString(id));
    return arr;
}

} // namespace

bool GiftWrapStore::load() {
    m_seen.clear();
    m_gifted.clear();
    m_records.clear();
    m_seeded = false;
    m_recordsPresent = false;

    std::ifstream file(kPath);
    if (!file.is_open()) {
        DebugLog::log("[gifts] no store yet");
        return true;
    }

    nlohmann::json root;
    try {
        file >> root;
    } catch (const std::exception& error) {
        DebugLog::log("[gifts] parse failed: %s", error.what());
        return false;
    }

    m_seeded = root.value("seeded", false);
    readIdSet(root, "seen", m_seen);
    readIdSet(root, "gifted", m_gifted);
    // Gifted must also count as seen.
    for (const std::uint64_t id : m_gifted)
        m_seen.insert(id);

    const auto recIt = root.find("records");
    if (recIt != root.end() && recIt->is_object()) {
        m_recordsPresent = true;
        for (auto it = recIt->begin(); it != recIt->end(); ++it) {
            std::uint64_t titleId = 0;
            try {
                std::size_t consumed = 0;
                titleId = std::stoull(it.key(), &consumed, 16);
                if (consumed != it.key().size() || titleId == 0 || !it->is_object())
                    continue;
            } catch (...) {
                continue;
            }
            TitleRecordStamp stamp;
            stamp.updated = (*it).value("updated", std::uint64_t{0});
            stamp.lastEvent = static_cast<std::uint8_t>(
                std::clamp((*it).value("event", 0), 0, 255));
            m_records[titleId] = stamp;
        }
    }

    DebugLog::log("[gifts] loaded seen=%zu gifted=%zu records=%zu seeded=%d",
                  m_seen.size(), m_gifted.size(), m_records.size(), m_seeded ? 1 : 0);
    return true;
}

bool GiftWrapStore::save() const {
    nlohmann::json root;
    root["seeded"] = m_seeded;
    root["seen"] = writeIdSet(m_seen);
    root["gifted"] = writeIdSet(m_gifted);
    nlohmann::json records = nlohmann::json::object();
    for (const auto& entry : m_records) {
        nlohmann::json rec;
        rec["updated"] = entry.second.updated;
        rec["event"] = static_cast<int>(entry.second.lastEvent);
        records[titleIdString(entry.first)] = std::move(rec);
    }
    root["records"] = std::move(records);

    {
        std::ofstream out(kTempPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            DebugLog::log("[gifts] save open failed");
            return false;
        }
        out << root.dump(2);
        if (!out.good()) {
            DebugLog::log("[gifts] save write failed");
            return false;
        }
    }

    std::error_code ec;
    std::filesystem::remove(kBackupPath, ec);
    ec.clear();
    if (std::filesystem::exists(kPath, ec)) {
        ec.clear();
        std::filesystem::rename(kPath, kBackupPath, ec);
    }
    ec.clear();
    std::filesystem::rename(kTempPath, kPath, ec);
    if (ec) {
        DebugLog::log("[gifts] save rename failed: %s", ec.message().c_str());
        return false;
    }
    switchu::commitSdCard("gifts.save");
    return true;
}

bool GiftWrapStore::isGifted(std::uint64_t titleId) const {
    return titleId != 0 && m_gifted.find(titleId) != m_gifted.end();
}

bool GiftWrapStore::noteCatalogTitles(const std::vector<std::uint64_t>& titleIds,
                                      bool wrapNew,
                                      const std::unordered_map<std::uint64_t, TitleRecordStamp>* records,
                                      bool* outGiftStateChanged) {
    bool changed = false;
    bool giftChanged = false;

    std::unordered_set<std::uint64_t> live;
    live.reserve(titleIds.size());
    for (const std::uint64_t id : titleIds) {
        if (id != 0)
            live.insert(id);
    }

    auto noteGift = [&](std::uint64_t id, const char* reason) {
        if (!m_gifted.insert(id).second)
            return;
        giftChanged = true;
        DebugLog::log("[gifts] %s %016lX", reason,
                      static_cast<unsigned long>(id));
    };

    if (!m_seeded) {
        for (const std::uint64_t id : live)
            m_seen.insert(id);
        m_gifted.clear();
        m_records.clear();
        if (records) {
            for (const std::uint64_t id : live) {
                const auto it = records->find(id);
                if (it != records->end())
                    m_records[id] = it->second;
            }
            m_recordsPresent = true;
        }
        m_seeded = true;
        changed = true;
        DebugLog::log("[gifts] seeded library seen=%zu (no wrap)", m_seen.size());
        save();
        if (outGiftStateChanged)
            *outGiftStateChanged = false;
        return changed;
    }

    // Upgrading an older gifts.json without record stamps: seed the current
    // snapshots without wrapping anything, so only future changes count.
    const bool seedRecordsOnly = records != nullptr && !m_recordsPresent;
    if (seedRecordsOnly) {
        for (const std::uint64_t id : live) {
            const auto it = records->find(id);
            if (it != records->end()) {
                m_records[id] = it->second;
                changed = true;
            }
        }
        m_recordsPresent = true;
    }

    for (const std::uint64_t id : live) {
        const bool wasSeen = m_seen.find(id) != m_seen.end();
        if (!wasSeen) {
            m_seen.insert(id);
            changed = true;
            if (wrapNew)
                noteGift(id, "wrap new install");
            if (records) {
                const auto it = records->find(id);
                if (it != records->end()) {
                    m_records[id] = it->second;
                    changed = true;
                }
            }
            continue;
        }

        if (!records || seedRecordsOnly)
            continue;
        const auto sit = records->find(id);
        if (sit == records->end())
            continue;
        const TitleRecordStamp stamp = sit->second;
        const auto pit = m_records.find(id);
        if (pit == m_records.end()) {
            m_records[id] = stamp;
            changed = true;
            continue;
        }
        const bool stampChanged = pit->second.updated != stamp.updated
            || pit->second.lastEvent != stamp.lastEvent;
        if (stampChanged) {
            // NS ApplicationEvent 1 = LocalInstalled: updates and reinstalls.
            // A normal launch/touch only refreshes the stored snapshot.
            const bool localInstalled = stamp.lastEvent == 1;
            if (localInstalled && wrapNew)
                noteGift(id, "rewrap after update/reinstall");
            pit->second = stamp;
            changed = true;
        }
    }

    // A full NS record snapshot lets us forget titles that truly left the
    // catalog (uninstalled), so reinstalling one counts as a fresh install.
    if (records) {
        for (auto it = m_gifted.begin(); it != m_gifted.end();) {
            if (live.find(*it) == live.end()) {
                it = m_gifted.erase(it);
                giftChanged = true;
                changed = true;
            } else {
                ++it;
            }
        }
        for (auto it = m_seen.begin(); it != m_seen.end();) {
            if (live.find(*it) == live.end()) {
                it = m_seen.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        for (auto it = m_records.begin(); it != m_records.end();) {
            if (live.find(it->first) == live.end()) {
                it = m_records.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
    }

    if (changed)
        save();
    if (outGiftStateChanged)
        *outGiftStateChanged = giftChanged;
    return changed;
}

bool GiftWrapStore::unwrap(std::uint64_t titleId) {
    if (titleId == 0)
        return false;
    const bool erased = m_gifted.erase(titleId) > 0;
    if (erased) {
        m_seen.insert(titleId);
        save();
        DebugLog::log("[gifts] unwrap %016lX", static_cast<unsigned long>(titleId));
    }
    return erased;
}

bool GiftWrapStore::unwrapAll() {
    if (m_gifted.empty())
        return false;
    const std::size_t n = m_gifted.size();
    for (const std::uint64_t id : m_gifted)
        m_seen.insert(id);
    m_gifted.clear();
    save();
    DebugLog::log("[gifts] unwrap all count=%zu", n);
    return true;
}

bool GiftWrapStore::wrap(std::uint64_t titleId) {
    if (titleId == 0)
        return false;
    m_seen.insert(titleId);
    const bool inserted = m_gifted.insert(titleId).second;
    if (inserted) {
        save();
        DebugLog::log("[gifts] wrap %016lX", static_cast<unsigned long>(titleId));
    }
    return inserted;
}

bool GiftWrapStore::clearGifts() {
    if (m_gifted.empty())
        return false;
    m_gifted.clear();
    save();
    DebugLog::log("[gifts] cleared wraps (feature off)");
    return true;
}

bool GiftWrapStore::forget(std::uint64_t titleId) {
    if (titleId == 0)
        return false;
    const bool forgotSeen = m_seen.erase(titleId) > 0;
    const bool forgotGift = m_gifted.erase(titleId) > 0;
    const bool forgotRecord = m_records.erase(titleId) > 0;
    if (!forgotSeen && !forgotGift && !forgotRecord)
        return false;
    save();
    DebugLog::log("[gifts] forget %016lX", static_cast<unsigned long>(titleId));
    return true;
}

} // namespace switchu::gifts
