#pragma once

#include <cstdint>
#include <string>
#include <vector>

/// Persists a half-resolution snapshot of HOME for fast AppletReturn paint,
/// plus lightweight session state (page / folder / focus) so the live UI can
/// land on the same view as the splash.
struct LeaveFrameSession {
    bool valid = false;
    int page = 0;
    std::uint32_t openFolderId = 0;
    // Title focused / launched when this frame was captured. Resume always
    // recaptures when this diverges from the title being resumed.
    std::uint64_t focusTitleId = 0;
    // Captured HOME chrome — resume also recaptures when these diverge.
    std::uint32_t appLayoutMode = 0;     // AppLayoutMode
    std::uint32_t homeOrientation = 0;  // HomeOrientation
    // Tile arrangement (slots / sort / sizes). Resume recaptures on mismatch.
    std::uint64_t layoutFingerprint = 0;
    // Last grid/carousel tile the cursor rested on when captured. Kept even
    // when focusTitleId is a side-rail pin so HOME return restores the browsed
    // page / single-row position while focusing the rail pin.
    std::uint64_t gridFocusTitleId = 0;
};

struct LeaveFrameImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
    bool valid() const {
        return width > 0 && height > 0
            && rgba.size() == static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    }
};

namespace LeaveFrameCache {

inline constexpr const char* kPath = "sdmc:/config/SwitchU/leave_frame.bin";
// Last Lock view paint — used when wake relaunches into LockScreen so the
// initial frame matches Lock instead of a blank plate.
inline constexpr const char* kLockPath = "sdmc:/config/SwitchU/lock_frame.bin";
// Last Lock view paint — used when wake relaunches into LockScreen so the
// crossfade matches Lock instead of the stale HOME grid capture.
bool save(const LeaveFrameSession& session,
          const std::uint8_t* rgba, int width, int height);

bool saveToPath(const char* path, const LeaveFrameSession& session,
                const std::uint8_t* rgba, int width, int height,
                bool frost = true);

/// Soft-blur + light chroma (HOME leave / Lock wake covers).
/// radius≈2 suits 640×360; use ~4 for full 1280×720 so softness matches.
void frostRgbaInPlace(std::uint8_t* rgba, int width, int height, int radius = 2);

bool load(LeaveFrameSession& session, LeaveFrameImage& image);

// Lock images contain a game's identity. Reject untagged and mismatched
// frames before reading their pixel data. HOME session restore is separate.
bool loadLock(std::uint64_t suspendedTitleId, LeaveFrameImage& image);

bool loadSessionOnly(LeaveFrameSession& session);

} // namespace LeaveFrameCache
