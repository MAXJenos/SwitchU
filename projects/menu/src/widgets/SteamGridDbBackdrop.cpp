#include "SteamGridDbBackdrop.hpp"

#include "steamgriddb/ArtworkCache.hpp"
#include "steamgriddb/SteamGridDbManager.hpp"
#include "core/DebugLog.hpp"

#include <nxui/core/Renderer.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

namespace {

bool presentationEqual(const SteamGridDbManager::HeroPresentation& a,
                       const SteamGridDbManager::HeroPresentation& b) {
    constexpr float kEps = 0.0005f;
    return a.fill == b.fill
        && std::abs(a.focusX - b.focusX) <= kEps
        && std::abs(a.focusY - b.focusY) <= kEps
        && std::abs(a.activeZoom() - b.activeZoom()) <= kEps;
}

} // namespace

SteamGridDbBackdrop::SteamGridDbBackdrop(nxui::GpuDevice& gpu,
                                         nxui::Renderer& renderer,
                                         nxui::ThreadPool* threadPool)
    : m_gpu(gpu), m_renderer(renderer), m_threadPool(threadPool) {
    setRect({0.f, 0.f, 1280.f, 720.f});
    setFocusable(false);
    setFrameworkTouchEnabled(false);
    m_fade.setImmediate(1.f);
}

void SteamGridDbBackdrop::setEnabled(bool enabled) {
    m_enabled = enabled;
    if (!enabled && m_pendingDecode && m_pendingDecode->state)
        m_pendingDecode->state->cancelled.store(true);
    setVisible(enabled);
}

void SteamGridDbBackdrop::setHeroCanvas(int width, int height) {
    // 0×0 means Off: keep logos, skip hero decode and GPU hero slots.
    const int w = (width > 0 && height > 0) ? std::max(1, width) : 0;
    const int h = (width > 0 && height > 0) ? std::max(1, height) : 0;
    if (w == m_heroW && h == m_heroH)
        return;
    const bool hadDisplay = hasDisplayedHero() || m_sets[m_current].hasLogo;
    m_heroW = w;
    m_heroH = h;
    if (w == 0 || h == 0) {
        // Off: drop heroes entirely.
        releaseGpuArtwork();
        m_waitForGpuBeforeUpload = true;
        return;
    }
    // Aspect / quality change: cancel the wrong-size job and forget warm CPU
    // caches, but keep the last GPU hero on screen until the new decode
    // uploads (Flip-Grip used to flash the theme background here).
    if (m_pendingDecode && m_pendingDecode->state)
        m_pendingDecode->state->cancelled.store(true);
    m_pendingDecode.reset();
    m_readyArtwork.reset();
    m_uploadStage = 0;
    invalidateArtworkCaches();
    m_requestedTitleId = 0;
    m_requestedLogoTitleId = 0;
    m_waitForGpuBeforeUpload = true;
    m_holdDisplayedHero = hadDisplay;
}

void SteamGridDbBackdrop::setHeroBlur(int amount) {
    const int next = std::clamp(amount, 0, 100);
    if (m_heroBlur == next)
        return;
    m_heroBlur = next;
    invalidateArtworkCaches();
}

void SteamGridDbBackdrop::setPortraitBackdrop(bool portrait) {
    if (m_portraitBackdrop == portrait)
        return;
    const std::uint64_t titleId = m_requestedTitleId;
    const bool prevPortrait = m_portraitBackdrop;
    m_portraitBackdrop = portrait;

    // Cancel work baked for the previous slot; keep GPU/CPU warms so a
    // prefetched opposite crop can swap in on the same frame as the rotate.
    if (m_pendingDecode && m_pendingDecode->state)
        m_pendingDecode->state->cancelled.store(true);
    m_pendingDecode.reset();
    m_readyArtwork.reset();
    m_uploadStage = 0;

    if (titleId != 0
        && presentationEqual(SteamGridDbManager::heroPresentation(titleId, prevPortrait),
                             SteamGridDbManager::heroPresentation(titleId, portrait))) {
        // Same crop in both Customize Hero slots — retag and keep drawing.
        for (auto& set : m_sets) {
            if (set.titleId == titleId)
                set.portrait = portrait;
        }
        m_holdDisplayedHero = false;
        return;
    }

    if (titleId != 0 && tryApplyOrientationCaches(titleId))
        return;

    // Miss: hold the previous hero until showTitle reloads the new slot.
    m_holdDisplayedHero = hasDisplayedHero() || m_sets[m_current].hasLogo;
    m_requestedTitleId = 0;
    m_requestedLogoTitleId = 0;
    m_waitForGpuBeforeUpload = false;
}

void SteamGridDbBackdrop::invalidateArtworkCaches() {
    // Forget which title each uploaded set belongs to. No texture is released
    // here: a settings change can land mid-frame while the GPU still reads these
    // images, and clearing the title id is enough to miss the gpu-cache test so
    // the next decode overwrites the slot through the upload path that already
    // waits on the fence. The decoded and "missing artwork" lists go too: a
    // SteamGridDB download is exactly what turns one of the latter into art.
    m_oppositeWarmCheckedGen = ~std::uint64_t{0};
    m_altHeroWarmCheckedGen = ~std::uint64_t{0};
    m_altHeroWarmCheckedPath.clear();
    for (auto& set : m_sets) {
        set.titleId = 0;
        set.logoTitleId = 0;
    }
    m_decodedCache.clear();
    m_missingArtworkTitleIds.clear();
}

void SteamGridDbBackdrop::releaseGpuArtwork() {
    if (m_pendingDecode && m_pendingDecode->state)
        m_pendingDecode->state->cancelled.store(true);
    m_pendingDecode.reset();
    m_readyArtwork.reset();
    m_decodedCache.clear();
    m_missingArtworkTitleIds.clear();
    m_preloadTitleIds.clear();
    for (auto& set : m_sets) {
        set.hero = nxui::Texture{};
        set.logo = nxui::Texture{};
        set.titleId = 0;
        set.hasHero = false;
        set.hasLogo = false;
        set.heroLuminance = -1.f;
    }
    m_uploadStage = 0;
    m_waitForGpuBeforeUpload = false;
    m_holdDisplayedHero = false;
    m_showPreviousDuringCrossfade = false;
    m_currentDisplayedStale = false;
    m_heroExiting = false;
    m_gapTransition = false;
    m_heroExitT = 0.f;
    m_heroExitSpeedScale = 1.f;
    m_enterAfterExit = false;
    m_pendingEnterSet = -1;
    m_pendingEnterTitle = 0;
    m_pendingEnterGapSec = 0.f;
    m_postExitGapSec = 0.f;
    m_enterDurScale = 1.f;
    m_snapNextCrossfade = false;
}

bool SteamGridDbBackdrop::hasGpuArtwork(std::uint64_t titleId) const {
    return hasGpuArtwork(titleId, m_portraitBackdrop);
}

bool SteamGridDbBackdrop::hasGpuArtwork(std::uint64_t titleId, bool portrait) const {
    return std::any_of(m_sets.begin(), m_sets.end(),
                       [titleId, portrait](const ArtworkSet& set) {
        return set.titleId == titleId && set.portrait == portrait
            && (set.hasHero || set.hasLogo);
    });
}

bool SteamGridDbBackdrop::hasDecodedArtwork(std::uint64_t titleId, bool portrait) const {
    return std::any_of(m_decodedCache.begin(), m_decodedCache.end(),
                       [titleId, portrait](const DecodedArtwork& artwork) {
        return artwork.titleId == titleId && artwork.portrait == portrait;
    });
}

bool SteamGridDbBackdrop::tryApplyOrientationCaches(std::uint64_t titleId) {
    if (titleId == 0)
        return false;

    for (int i = 0; i < static_cast<int>(m_sets.size()); ++i) {
        const auto& cached = m_sets[static_cast<std::size_t>(i)];
        if (cached.titleId != titleId || cached.portrait != m_portraitBackdrop
            || (!cached.hasHero && !cached.hasLogo))
            continue;
        m_requestedTitleId = titleId;
        ++m_requestGeneration;
        m_appliedGeneration = m_requestGeneration;
        m_holdDisplayedHero = false;
        if (i != m_current) {
            m_showPreviousDuringCrossfade = true;
            beginCrossfade(i, titleId);
        } else {
            m_currentDisplayedStale = false;
            m_fade.setImmediate(1.f);
            m_artworkOpacity.setImmediate(1.f);
        }
        DebugLog::log("[steamgriddb-ui] orientation gpu hit title=%016llX portrait=%d",
                      static_cast<unsigned long long>(titleId),
                      m_portraitBackdrop ? 1 : 0);
        return true;
    }

    auto decoded = std::find_if(m_decodedCache.begin(), m_decodedCache.end(),
        [titleId, portrait = m_portraitBackdrop](const DecodedArtwork& artwork) {
            return artwork.titleId == titleId && artwork.portrait == portrait;
        });
    if (decoded == m_decodedCache.end())
        return false;

    m_requestedTitleId = titleId;
    ++m_requestGeneration;
    decoded->generation = m_requestGeneration;
    m_showPreviousDuringCrossfade =
        hasDisplayedHero() || m_sets[m_current].hasLogo;
    m_holdDisplayedHero = false;
    m_readyArtwork = std::move(*decoded);
    m_decodedCache.erase(decoded);
    m_uploadStage = 0;
    m_waitForGpuBeforeUpload = false;
    DebugLog::log("[steamgriddb-ui] orientation decoded hit title=%016llX portrait=%d",
                  static_cast<unsigned long long>(titleId),
                  m_portraitBackdrop ? 1 : 0);
    return true;
}

std::size_t SteamGridDbBackdrop::effectiveDecodedCacheLimit() const {
    if (m_heroW <= 0 || m_heroH <= 0)
        return kDecodedCacheLimit;
    const std::size_t perEntry =
        static_cast<std::size_t>(m_heroW) * static_cast<std::size_t>(m_heroH) * 4u
        + 384u * 192u * 4u;
    const std::size_t byBytes = std::max<std::size_t>(2, kDecodedCacheByteLimit / perEntry);
    return std::min(kDecodedCacheLimit, byBytes);
}

void SteamGridDbBackdrop::trimDecodedCache() {
    auto bytesOf = [](const DecodedArtwork& a) -> std::size_t {
        return a.hero.rgba.size() + a.logo.rgba.size();
    };
    std::size_t total = 0;
    for (const auto& a : m_decodedCache)
        total += bytesOf(a);
    const std::size_t limit = effectiveDecodedCacheLimit();
    while (!m_decodedCache.empty()
           && (m_decodedCache.size() > limit || total > kDecodedCacheByteLimit)) {
        total -= bytesOf(m_decodedCache.front());
        m_decodedCache.erase(m_decodedCache.begin());
    }
}

void SteamGridDbBackdrop::setPreloadTitles(std::vector<std::uint64_t> titleIds) {
    m_preloadTitleIds.clear();
    for (std::uint64_t titleId : titleIds) {
        if (titleId == 0 || titleId == m_requestedTitleId
            || std::find(m_preloadTitleIds.begin(), m_preloadTitleIds.end(), titleId)
                != m_preloadTitleIds.end())
            continue;
        m_preloadTitleIds.push_back(titleId);
        // Keep this in lockstep with the decoded-cache capacity. Queuing more
        // titles than can be retained makes the oldest entry get evicted and
        // immediately decoded again forever.
        if (m_preloadTitleIds.size() >= effectiveDecodedCacheLimit())
            break;
    }
}

void SteamGridDbBackdrop::setPreloadMinInterval(float seconds) {
    m_preloadMinInterval = std::max(0.f, seconds);
}

void SteamGridDbBackdrop::setPreloadPaused(bool paused) {
    m_preloadPaused = paused;
}

bool SteamGridDbBackdrop::isArtworkBusy() const {
    return m_pendingDecode.has_value()
        || m_readyArtwork.has_value()
        || m_uploadStage > 0;
}

void SteamGridDbBackdrop::captureForLock() {
    m_lockCaptured = m_requestedTitleId != 0;
    m_lockTitleId = m_requestedTitleId;
    m_lockLogoTitleId = m_requestedLogoTitleId;
    m_lockHeroPath = m_requestedHeroPath;
    DebugLog::log("[steamgriddb-ui] lock capture title=%016llX path=%s",
                  static_cast<unsigned long long>(m_lockTitleId),
                  m_lockHeroPath.c_str());
}

void SteamGridDbBackdrop::settleForUnlock() {
    const bool useSnapshot = m_lockCaptured && m_lockTitleId != 0;
    const std::uint64_t wantTitle = useSnapshot ? m_lockTitleId : m_requestedTitleId;
    const std::string wantPath = useSnapshot ? m_lockHeroPath : m_requestedHeroPath;
    int target = -1;
    for (int i = 0; i < static_cast<int>(m_sets.size()); ++i) {
        const auto& set = m_sets[static_cast<std::size_t>(i)];
        if (wantTitle != 0 && set.titleId == wantTitle
            && set.portrait == m_portraitBackdrop
            && (set.hasHero || set.hasLogo)) {
            if (target < 0) target = i;
            if (!wantPath.empty() && set.heroPath == wantPath) {
                target = i;
                break;
            }
        }
    }
    if (useSnapshot) {
        // Restore the requested target to the pre-lock one so the first
        // post-unlock sync is a no-op instead of starting a new animation.
        m_requestedTitleId = m_lockTitleId;
        m_requestedLogoTitleId = m_lockLogoTitleId;
        m_requestedHeroPath = m_lockHeroPath;
    }
    if (target >= 0) {
        if (m_pendingDecode && m_pendingDecode->state)
            m_pendingDecode->state->cancelled.store(true);
        m_pendingDecode.reset();
        m_readyArtwork.reset();
        m_uploadStage = 0;
        m_current = target;
        m_appliedGeneration = m_requestGeneration;
        m_snapNextCrossfade = false;
    } else {
        // Still decoding/uploading: let the decode finish, but do not play a
        // crossfade animation when the upload lands.
        m_snapNextCrossfade = wantTitle != 0;
    }
    m_heroExiting = false;
    m_heroExitT = 0.f;
    m_carouselActive = false;
    m_carouselFocusIndex = -1;
    for (auto& set : m_sets)
        set.carouselSlot = -1000000000;
    m_showPreviousDuringCrossfade = false;
    m_holdDisplayedHero = false;
    m_currentDisplayedStale = false;
    m_fade.setImmediate(1.f);
    if (target >= 0 || wantTitle == 0)
        m_artworkOpacity.setImmediate(target >= 0 ? 1.f : 0.f);
    m_lockCaptured = false;
    DebugLog::log("[steamgriddb-ui] lock settle title=%016llX set=%d hasHero=%d snapNext=%d",
                  static_cast<unsigned long long>(m_requestedTitleId), target,
                  (target >= 0 && m_sets[static_cast<std::size_t>(target)].hasHero) ? 1 : 0,
                  m_snapNextCrossfade ? 1 : 0);
}

void SteamGridDbBackdrop::setHeroCarouselState(bool active, float offset,
                                               int focusIndex,
                                               std::uint64_t focusHeroTitleId) {
    if (active) {
        if (!m_carouselActive) {
            m_carouselActive = true;
            m_carouselOffset = offset;
            m_carouselFocusIndex = focusIndex;
            m_gapTransition = false;
            m_heroExiting = false;
            m_heroExitT = 0.f;
            m_heroExitSpeedScale = 1.f;
            m_enterAfterExit = false;
            m_pendingEnterSet = -1;
            m_pendingEnterTitle = 0;
            m_pendingEnterGapSec = 0.f;
            m_postExitGapSec = 0.f;
            m_enterDurScale = 1.f;
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = false;
            m_holdDisplayedHero = false;
            m_fade.setImmediate(1.f);
            m_artworkOpacity.setImmediate(1.f);
            // Anchor only the focused title's existing hero to its tile; drop
            // stale slots from the other buffer so an overlay/peek title can
            // never stick at the new focus slot.
            int anchored = -1;
            for (int i = 0; i < static_cast<int>(m_sets.size()); ++i) {
                auto& set = m_sets[static_cast<std::size_t>(i)];
                if (focusHeroTitleId != 0 && set.titleId == focusHeroTitleId
                    && (set.hasHero || set.hasLogo)) {
                    set.carouselSlot = focusIndex;
                    anchored = i;
                } else {
                    set.carouselSlot = -1000000000;
                }
            }
            if (anchored >= 0)
                m_current = anchored;
            return;
        }
        m_carouselOffset = offset;
        if (focusIndex != m_carouselFocusIndex)
            m_carouselFocusIndex = focusIndex;
        // First frames after activation (or a same-title re-anchor): make sure
        // the requested hero owns the focused slot.
        if (m_carouselFocusIndex >= 0 && m_requestedTitleId != 0) {
            bool anchored = false;
            for (const auto& set : m_sets) {
                if (set.titleId == m_requestedTitleId
                    && (set.hasHero || set.hasLogo)
                    && set.carouselSlot != -1000000000) {
                    anchored = true;
                    break;
                }
            }
            if (!anchored) {
                for (auto& set : m_sets) {
                    if (set.titleId == m_requestedTitleId
                        && (set.hasHero || set.hasLogo)) {
                        set.carouselSlot = m_carouselFocusIndex;
                        break;
                    }
                }
            }
        }
        return;
    }
    if (!m_carouselActive)
        return;
    m_carouselActive = false;
    m_carouselFocusIndex = -1;
    for (auto& set : m_sets)
        set.carouselSlot = -1000000000;
    m_heroExiting = false;
    m_heroExitT = 0.f;
    m_heroExitSpeedScale = 1.f;
    m_enterAfterExit = false;
    m_pendingEnterSet = -1;
    m_pendingEnterTitle = 0;
    m_pendingEnterGapSec = 0.f;
    m_postExitGapSec = 0.f;
    m_enterDurScale = 1.f;
    m_showPreviousDuringCrossfade = false;
    m_currentDisplayedStale = false;
    m_holdDisplayedHero = false;
    m_fade.setImmediate(1.f);
    const auto& cur = m_sets[m_current];
    m_artworkOpacity.setImmediate(
        (m_requestedTitleId != 0 && (cur.hasHero || cur.hasLogo)) ? 1.f : 0.f);
}

bool SteamGridDbBackdrop::carouselHeroOnScreen() const {
    if (!m_carouselActive)
        return false;
    for (const auto& set : m_sets) {
        if (set.carouselSlot == -1000000000)
            continue;
        if (!(set.hasHero && set.hero.valid()))
            continue;
        const float dx = static_cast<float>(set.carouselSlot) - m_carouselOffset;
        if (dx < 0.999f && dx > -0.999f)
            return true;
    }
    return false;
}

void SteamGridDbBackdrop::showTitle(std::uint64_t titleId, bool forceReload) {
    showArtwork(titleId, titleId, forceReload);
}

void SteamGridDbBackdrop::showArtwork(std::uint64_t heroTitleId,
                                      std::uint64_t logoTitleId,
                                      bool forceReload) {
    // Clearing (heroTitleId == 0) must run even when disabled so folder close /
    // view toggles never leave a stale hero on screen.
    if (!m_enabled && heroTitleId != 0) return;
    const std::string requestedHeroPath = heroTitleId != 0 ? resolvedHeroPath(heroTitleId) : std::string();
    if (!forceReload && m_requestedTitleId == heroTitleId
        && m_requestedLogoTitleId == logoTitleId
        && m_requestedHeroPath == requestedHeroPath)
        return;
    if (m_gapTransition) {
        // A newer focus request arrived mid-gap: settle on the already selected
        // next hero so the new request starts from a coherent state.
        m_gapTransition = false;
        m_current = m_gapNewSet;
        m_sets[static_cast<std::size_t>(m_current)].titleId = m_requestedTitleId;
        m_sets[static_cast<std::size_t>(m_current)].logoTitleId = m_requestedLogoTitleId;
        m_currentDisplayedStale = false;
        m_showPreviousDuringCrossfade = false;
        m_fade.setImmediate(1.f);
        m_artworkOpacity.setImmediate(1.f);
    }
    const bool sameTitleSourceChanged = heroTitleId != 0 && heroTitleId == m_requestedTitleId
        && !m_requestedHeroPath.empty() && m_requestedHeroPath != requestedHeroPath;

    // Folder override / fallback: the hero source is unchanged. Never
    // crossfade or re-decode it — that flashes the same backdrop. Snap to the
    // buffer that already holds this hero and only refresh the logo.
    if (!forceReload && !sameTitleSourceChanged && heroTitleId == m_requestedTitleId
        && m_requestedHeroPath == requestedHeroPath) {
        int heroSet = -1;
        for (int i = 0; i < static_cast<int>(m_sets.size()); ++i) {
            const auto& set = m_sets[static_cast<std::size_t>(i)];
            if (set.titleId == heroTitleId && set.heroPath == requestedHeroPath && set.hasHero
                && set.portrait == m_portraitBackdrop) {
                heroSet = i;
                break;
            }
        }
        if (heroSet >= 0) {
            if (m_carouselActive)
                m_sets[static_cast<std::size_t>(heroSet)].carouselSlot = m_carouselFocusIndex;
            if (heroSet != m_current) {
                m_current = heroSet;
                m_showPreviousDuringCrossfade = false;
                m_holdDisplayedHero = false;
                m_fade.setImmediate(1.f);
                m_artworkOpacity.setImmediate(1.f);
            }
            m_requestedTitleId = heroTitleId;
            m_requestedHeroPath = requestedHeroPath;
            m_requestedLogoTitleId = logoTitleId;
            if (m_sets[static_cast<std::size_t>(m_current)].logoTitleId == logoTitleId) {
                // Already showing this hero+logo pair — keep drawing, no fade.
                if (m_pendingDecode && m_pendingDecode->state)
                    m_pendingDecode->state->cancelled.store(true);
                m_readyArtwork.reset();
                m_uploadStage = 0;
                m_appliedGeneration = m_requestGeneration;
                m_showPreviousDuringCrossfade = false;
                m_currentDisplayedStale = false;
                m_holdDisplayedHero = false;
                m_fade.setImmediate(1.f);
                m_artworkOpacity.setImmediate(1.f);
                return;
            }
            if (m_pendingDecode && m_pendingDecode->state)
                m_pendingDecode->state->cancelled.store(true);
            m_readyArtwork.reset();
            m_uploadStage = 0;
            m_requestedLogoTitleId = logoTitleId;
            ++m_requestGeneration;
            m_decodeDebounce = 0.f;
            // No logo (or logos hidden): keep hero as-is with no worker work.
            if (logoTitleId == 0 || !m_showLogo) {
                m_sets[static_cast<std::size_t>(m_current)].logoTitleId = logoTitleId;
                m_sets[static_cast<std::size_t>(m_current)].hasLogo = false;
                m_appliedGeneration = m_requestGeneration;
                DebugLog::log("[steamgriddb-ui] same-hero hold hero=%016llX (no logo)",
                              static_cast<unsigned long long>(heroTitleId));
                return;
            }
            startPendingDecode(heroTitleId, logoTitleId, m_portraitBackdrop, true, requestedHeroPath);
            DebugLog::log("[steamgriddb-ui] logo-only refresh hero=%016llX logo=%016llX",
                          static_cast<unsigned long long>(heroTitleId),
                          static_cast<unsigned long long>(logoTitleId));
            return;
        }
    }

    m_requestedHeroPath = requestedHeroPath;
    // Cursor speed estimate from the interval between focus/artwork requests:
    // fast flicking => high speed01 => short exit tail, small blank gap and
    // snappier next-hero enter; pausing on a no-hero tile => larger gap.
    {
        const float interval = m_hadRequestClock
            ? std::max(0.f, m_clock - m_lastRequestClock) : 0.25f;
        m_lastRequestClock = m_clock;
        m_hadRequestClock = true;
        m_requestSpeed01 = std::clamp(1.f - interval / 0.45f, 0.f, 1.f);
    }
    // Any new request supersedes a previously deferred post-exit entry.
    m_enterAfterExit = false;
    m_pendingEnterSet = -1;
    m_pendingEnterTitle = 0;
    m_pendingEnterGapSec = 0.f;
    m_postExitGapSec = 0.f;
    m_enterDurScale = 1.f;

    // A direct artwork-to-artwork change may crossfade from the current set.
    // Once focus has visited a title without artwork, the old set is stale and
    // must never be exposed again while the next image is decoded/uploaded.
    // Orientation hold: title ids were cleared but textures are still valid —
    // keep drawing them until the new-aspect upload crossfades in.
    m_showPreviousDuringCrossfade = heroTitleId != 0
        && (m_sets[m_current].hasHero || m_sets[m_current].hasLogo)
        && m_artworkOpacity.value() > 0.002f
        && (m_holdDisplayedHero || !m_currentDisplayedStale);

    if (heroTitleId == 0) {
        if (m_pendingDecode && m_pendingDecode->state)
            m_pendingDecode->state->cancelled.store(true);
        m_readyArtwork.reset();
        m_uploadStage = 0;
        m_requestedTitleId = 0;
        m_requestedLogoTitleId = 0;
        ++m_requestGeneration;
        m_appliedGeneration = m_requestGeneration;
        if (m_carouselActive && !forceReload) {
            // Keep the previous hero anchored at its carousel slot; it simply
            // scrolls off as the cursor moves across a no-hero tile.
            m_heroExiting = false;
            m_enterAfterExit = false;
            m_pendingEnterSet = -1;
            m_pendingEnterTitle = 0;
            m_pendingEnterGapSec = 0.f;
            m_postExitGapSec = 0.f;
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = true;
            m_holdDisplayedHero = false;
            m_fade.setImmediate(1.f);
            m_artworkOpacity.setImmediate(1.f);
            DebugLog::log("[steamgriddb-ui] carousel blank focus; keep previous hero anchored");
            return;
        }
        if (forceReload) {
            m_heroExiting = false;
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = true;
            // Instant wipe (folder close) — no fade of the previous hero.
            for (auto& set : m_sets) {
                set.titleId = 0;
                set.logoTitleId = 0;
                set.hasHero = false;
                set.hasLogo = false;
                set.heroLuminance = -1.f;
            }
            m_artworkOpacity.setImmediate(0.f);
            m_fade.setImmediate(1.f);
        } else if (startHeroExitAnimation()) {
            DebugLog::log("[steamgriddb-ui] hero exit animation: no title effect=%d",
                          m_heroExitEffect);
        } else {
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = true;
            m_artworkOpacity.set(0.f, 0.22f, nxui::Easing::outCubic);
        }
        DebugLog::log("[steamgriddb-ui] artwork cleared: selection has no title");
        return;
    }

    const bool paired = (logoTitleId == 0 || logoTitleId == heroTitleId);
    // Cached presence: this runs on every focus move, and each uncached check
    // was an SD stat on the main thread.
    auto heroFileExists = [](std::uint64_t id) {
        return SteamGridDbManager::hasDisplayHero(id);
    };
    (void)heroFileExists;
    auto logoFileExists = [](std::uint64_t id) {
        return SteamGridDbManager::hasLogoFile(id);
    };
    // hasArtwork() is true only when a current hero/logo file exists, so the
    // file checks already cover it. Skipping it avoids a metadata.json parse
    // on the UI thread when the focused title has no art.
    std::error_code heroFileEc;
    const bool resolvedHeroExists = !requestedHeroPath.empty()
        && std::filesystem::is_regular_file(requestedHeroPath, heroFileEc);
    const bool hasFiles = resolvedHeroExists || logoFileExists(logoTitleId);

    if (forceReload) {
        m_waitForGpuBeforeUpload = true;
        // Evict only transient UI state. The disk cache fingerprints its source,
        // so a replaced asset invalidates itself while a freshly prepared cache
        // remains available for this reload.
        m_decodedCache.erase(
            std::remove_if(m_decodedCache.begin(), m_decodedCache.end(),
                           [heroTitleId](const auto& artwork) {
                               return artwork.titleId == heroTitleId;
                           }),
            m_decodedCache.end());
        m_missingArtworkTitleIds.erase(
            std::remove(m_missingArtworkTitleIds.begin(), m_missingArtworkTitleIds.end(),
                        heroTitleId),
            m_missingArtworkTitleIds.end());
    }

    auto missingArtwork = std::find(m_missingArtworkTitleIds.begin(),
                                    m_missingArtworkTitleIds.end(), heroTitleId);
    if (!forceReload && paired && missingArtwork != m_missingArtworkTitleIds.end()
        && SteamGridDbManager::hasArtwork(heroTitleId)) {
        // A SteamGridDB download may have completed since this title was
        // classified as missing. Revalidate the negative cache during the same
        // menu session instead of requiring a restart.
        m_missingArtworkTitleIds.erase(missingArtwork);
        missingArtwork = m_missingArtworkTitleIds.end();
        DebugLog::log("[steamgriddb-ui] artwork became available: title=%016llX",
                      static_cast<unsigned long long>(heroTitleId));
    }

    if (!forceReload && paired && missingArtwork != m_missingArtworkTitleIds.end()) {
        if (m_pendingDecode && m_pendingDecode->state)
            m_pendingDecode->state->cancelled.store(true);
        m_readyArtwork.reset();
        m_uploadStage = 0;
        m_requestedTitleId = heroTitleId;
        m_requestedLogoTitleId = logoTitleId;
        ++m_requestGeneration;
        m_appliedGeneration = m_requestGeneration;
        if (m_carouselActive) {
            m_heroExiting = false;
            m_enterAfterExit = false;
            m_pendingEnterSet = -1;
            m_pendingEnterTitle = 0;
            m_pendingEnterGapSec = 0.f;
            m_postExitGapSec = 0.f;
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = true;
            m_holdDisplayedHero = false;
            m_fade.setImmediate(1.f);
            m_artworkOpacity.setImmediate(1.f);
            DebugLog::log("[steamgriddb-ui] carousel icon-only title=%016llX",
                          static_cast<unsigned long long>(heroTitleId));
            return;
        }
        if (!startHeroExitAnimation()) {
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = true;
            m_artworkOpacity.set(0.f, 0.22f, nxui::Easing::outCubic);
        }
        DebugLog::log("[steamgriddb-ui] artwork cleared: title=%016llX has no assets",
                      static_cast<unsigned long long>(heroTitleId));
        return;
    }

    // A directory lookup is much cheaper than decoding an image and lets a
    // missing-artwork selection start fading immediately instead of retaining
    // the previous game's hero until the worker completes.
    if (!forceReload && !hasFiles) {
        if (m_pendingDecode && m_pendingDecode->state)
            m_pendingDecode->state->cancelled.store(true);
        m_readyArtwork.reset();
        m_uploadStage = 0;
        m_requestedTitleId = heroTitleId;
        m_requestedLogoTitleId = logoTitleId;
        ++m_requestGeneration;
        m_appliedGeneration = m_requestGeneration;
        if (paired
            && std::find(m_missingArtworkTitleIds.begin(), m_missingArtworkTitleIds.end(),
                         heroTitleId) == m_missingArtworkTitleIds.end()) {
            m_missingArtworkTitleIds.push_back(heroTitleId);
            if (m_missingArtworkTitleIds.size() > kMissingCacheLimit)
                m_missingArtworkTitleIds.erase(m_missingArtworkTitleIds.begin());
        }
        if (m_carouselActive) {
            m_heroExiting = false;
            m_enterAfterExit = false;
            m_pendingEnterSet = -1;
            m_pendingEnterTitle = 0;
            m_pendingEnterGapSec = 0.f;
            m_postExitGapSec = 0.f;
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = true;
            m_holdDisplayedHero = false;
            m_fade.setImmediate(1.f);
            m_artworkOpacity.setImmediate(1.f);
            DebugLog::log("[steamgriddb-ui] carousel no-hero title=%016llX",
                          static_cast<unsigned long long>(heroTitleId));
            return;
        }
        if (!startHeroExitAnimation()) {
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = true;
            m_artworkOpacity.set(0.f, 0.22f, nxui::Easing::outCubic);
        }
        DebugLog::log("[steamgriddb-ui] artwork fading out: title=%016llX has no files",
                      static_cast<unsigned long long>(heroTitleId));
        return;
    }

    const bool wasExitingHero = m_heroExiting;
    if (!forceReload && heroTitleId != 0) {
        const bool titleChanged = heroTitleId != m_requestedTitleId;
        for (int i = 0; i < static_cast<int>(m_sets.size()); ++i) {
            const auto& cached = m_sets[i];
            if (cached.titleId != heroTitleId
                || cached.heroPath != requestedHeroPath
                || cached.logoTitleId != logoTitleId
                || cached.portrait != m_portraitBackdrop
                || (!cached.hasHero && !cached.hasLogo))
                continue;

            if (m_pendingDecode && m_pendingDecode->state)
                m_pendingDecode->state->cancelled.store(true);
            m_readyArtwork.reset();
            m_uploadStage = 0;
            m_requestedTitleId = heroTitleId;
            m_requestedLogoTitleId = logoTitleId;
            ++m_requestGeneration;
            m_appliedGeneration = m_requestGeneration;
            m_holdDisplayedHero = false;
            // Even when the cached texture is in the current slot (e.g. returning
            // from a no-hero game after the previous fade-out), restart the
            // transition animation when the title actually changed.
            if (i != m_current || titleChanged) {
                if (m_carouselActive) {
                    m_heroExiting = false;
                    beginCrossfade(i, heroTitleId);
                } else if (wasExitingHero) {
                    if (i == m_current) {
                        // Hero -> no-hero -> back while still exiting: reverse
                        // the exit so the hero returns with the cursor instead
                        // of popping in.
                        resumeHeroEnter(i, heroTitleId);
                    } else if (beginGapTransition(i, heroTitleId)) {
                        // Slide effects: overlap the old hero's exit with the
                        // new hero's entry, separated by a short blank strip
                        // whose length follows cursor speed.
                    } else {
                        // A different cached hero requested while the previous
                        // hero is still leaving a no-hero game: keep the old
                        // hero exiting to blank instead of wiping it instantly,
                        // then enter this hero after the exit completes.
                        m_sets[static_cast<std::size_t>(i)].titleId = heroTitleId;
                        m_sets[static_cast<std::size_t>(i)].logoTitleId = logoTitleId;
                        m_pendingEnterSet = i;
                        m_pendingEnterTitle = heroTitleId;
                        m_enterAfterExit = true;
                        m_showPreviousDuringCrossfade = false;
                        m_currentDisplayedStale = true;
                        const float speed = m_requestSpeed01;
                        m_pendingEnterGapSec = 0.20f + (0.02f - 0.20f) * speed;
                        m_enterDurScale = 0.95f + (0.42f - 0.95f) * speed;
                        m_heroExitSpeedScale = std::max(
                            m_heroExitSpeedScale, 1.5f + (5.0f - 1.5f) * speed);
                        DebugLog::log("[steamgriddb-ui] defer hero entry until exit done title=%016llX speed=%.2f gap=%.0fms",
                                      static_cast<unsigned long long>(heroTitleId),
                                      speed, m_pendingEnterGapSec * 1000.f);
                    }
                } else {
                    m_heroExiting = false;
                    beginCrossfade(i, heroTitleId);
                }
            } else {
                m_heroExiting = false;
                if (m_carouselActive)
                    m_sets[static_cast<std::size_t>(i)].carouselSlot = m_carouselFocusIndex;
                m_currentDisplayedStale = false;
                m_fade.setImmediate(1.f);
                m_artworkOpacity.set(1.f, 0.18f, nxui::Easing::outCubic);
            }
            DebugLog::log("[steamgriddb-ui] gpu cache hit title=%016llX logo=%016llX portrait=%d",
                          static_cast<unsigned long long>(heroTitleId),
                          static_cast<unsigned long long>(logoTitleId),
                          m_portraitBackdrop ? 1 : 0);
            return;
        }

        auto decoded = std::find_if(m_decodedCache.begin(), m_decodedCache.end(),
            [heroTitleId, logoTitleId, portrait = m_portraitBackdrop, &requestedHeroPath](const auto& artwork) {
                return artwork.titleId == heroTitleId
                    && artwork.heroPath == requestedHeroPath
                    && artwork.logoTitleId == logoTitleId
                    && artwork.portrait == portrait
                    && !artwork.logoOnly;
            });
        if (decoded != m_decodedCache.end()) {
            if (m_pendingDecode && m_pendingDecode->state)
                m_pendingDecode->state->cancelled.store(true);
            m_requestedTitleId = heroTitleId;
            m_requestedLogoTitleId = logoTitleId;
            ++m_requestGeneration;
            decoded->generation = m_requestGeneration;
            m_readyArtwork = std::move(*decoded);
            m_decodedCache.erase(decoded);
            m_uploadStage = 0;
            m_holdDisplayedHero = false;
            DebugLog::log("[steamgriddb-ui] decoded cache hit title=%016llX logo=%016llX portrait=%d",
                          static_cast<unsigned long long>(heroTitleId),
                          static_cast<unsigned long long>(logoTitleId),
                          m_portraitBackdrop ? 1 : 0);
            return;
        }
    }

    // Keep an in-progress exit running: a cache-miss hero requested during a
    // no-hero pass waits (via beginCrossfade defer) until the old hero has
    // fully exited to blank.
    if (forceReload) m_heroExiting = false;
    m_requestedTitleId = heroTitleId;
    m_requestedLogoTitleId = logoTitleId;
    ++m_requestGeneration;
    // A preload decode that already matches this exact hero is promoted to the
    // focused request instead of being cancelled and decoded again.
    bool promotedPending = false;
    if (!forceReload && m_pendingDecode && m_pendingDecode->state
        && !m_pendingDecode->state->cancelled.load()) {
        auto& a = m_pendingDecode->state->artwork;
        if (!a.logoOnly && a.titleId == heroTitleId
            && a.logoTitleId == logoTitleId
            && a.portrait == m_portraitBackdrop
            && a.heroPath == requestedHeroPath) {
            a.generation = m_requestGeneration;
            promotedPending = true;
        }
    }
    // Focused hero requests decode immediately (no debounce): once the cursor
    // stops on a game its transition should start on the next frames.
    m_decodeDebounce = 0.f;
    m_readyArtwork.reset();
    m_uploadStage = 0;
    if (!promotedPending && m_pendingDecode && m_pendingDecode->state)
        m_pendingDecode->state->cancelled.store(true);
    DebugLog::log("[steamgriddb-ui] cache miss title=%016llX logo=%016llX%s",
                  static_cast<unsigned long long>(heroTitleId),
                  static_cast<unsigned long long>(logoTitleId),
                  promotedPending ? " (promote preload)" : "");
}

SteamGridDbBackdrop::DecodedImage SteamGridDbBackdrop::decodeImage(
    const std::string& path, int outputWidth, int outputHeight, bool fill,
    float focusX, float focusY, float zoom) {
    auto decoded = steamgriddb::artwork::decode(
        path, outputWidth, outputHeight, fill, focusX, focusY, zoom);
    DecodedImage out;
    out.rgba = std::move(decoded.rgba);
    out.width = decoded.width;
    out.height = decoded.height;
    return out;
}

void SteamGridDbBackdrop::blurHero(DecodedImage& image, int amount) {
    // amount is 0–100 percent of the old 0–10 blur scale; build a continuous
    // radius (integer part + fractional edge weight) so 1% steps are real.
    amount = std::clamp(amount, 0, 100);
    if (amount <= 0 || image.rgba.empty() || image.width <= 1 || image.height <= 1)
        return;

    float radius = static_cast<float>(amount) * 0.1f;
    const int outW = image.width;
    const int outH = image.height;
    // Downsample only to keep the kernel cheap; bilinear upsample so that is a
    // stronger frost, not a nearest-neighbor jump.
    const int iterations = amount >= 80 ? 3 : 2;

    std::vector<std::uint8_t> work = image.rgba;
    int workW = outW;
    int workH = outH;
    while (radius > 6.f && workW >= 80 && workH >= 45) {
        const int nextW = std::max(1, workW / 2);
        const int nextH = std::max(1, workH / 2);
        std::vector<std::uint8_t> down(static_cast<std::size_t>(nextW) * nextH * 4u, 0);
        for (int y = 0; y < nextH; ++y) {
            const int y0 = std::min(workH - 1, y * 2);
            const int y1 = std::min(workH - 1, y0 + 1);
            for (int x = 0; x < nextW; ++x) {
                const int x0 = std::min(workW - 1, x * 2);
                const int x1 = std::min(workW - 1, x0 + 1);
                int r = 0, g = 0, b = 0, a = 0;
                const auto sample = [&](int sx, int sy) {
                    const std::uint8_t* p = work.data()
                        + (static_cast<std::size_t>(sy) * workW + sx) * 4u;
                    r += p[0]; g += p[1]; b += p[2]; a += p[3];
                };
                sample(x0, y0); sample(x1, y0); sample(x0, y1); sample(x1, y1);
                std::uint8_t* d = down.data()
                    + (static_cast<std::size_t>(y) * nextW + x) * 4u;
                d[0] = static_cast<std::uint8_t>(r / 4);
                d[1] = static_cast<std::uint8_t>(g / 4);
                d[2] = static_cast<std::uint8_t>(b / 4);
                d[3] = static_cast<std::uint8_t>(a / 4);
            }
        }
        work = std::move(down);
        workW = nextW;
        workH = nextH;
        radius = (radius + 1.f) * 0.5f;
    }

    std::vector<std::uint8_t> tmp(work.size());
    auto pass = [&](const std::uint8_t* src, std::uint8_t* dst, bool horizontal) {
        const int whole = static_cast<int>(std::floor(radius));
        const float frac = radius - static_cast<float>(whole);
        for (int y = 0; y < workH; ++y) {
            for (int x = 0; x < workW; ++x) {
                float r = 0.f, g = 0.f, b = 0.f, a = 0.f, wsum = 0.f;
                auto sample = [&](int k) {
                    int xx = x;
                    int yy = y;
                    if (horizontal)
                        xx = std::clamp(x + k, 0, workW - 1);
                    else
                        yy = std::clamp(y + k, 0, workH - 1);
                    const std::uint8_t* p = src
                        + (static_cast<std::size_t>(yy) * workW + xx) * 4u;
                    r += p[0]; g += p[1]; b += p[2]; a += p[3];
                    wsum += 1.f;
                };
                for (int k = -whole; k <= whole; ++k)
                    sample(k);
                if (frac > 0.001f) {
                    // Fractional edge weight gives continuous 1% blur steps.
                    auto sampleEdge = [&](int k, float w) {
                        int xx = x;
                        int yy = y;
                        if (horizontal)
                            xx = std::clamp(x + k, 0, workW - 1);
                        else
                            yy = std::clamp(y + k, 0, workH - 1);
                        const std::uint8_t* p = src
                            + (static_cast<std::size_t>(yy) * workW + xx) * 4u;
                        r += p[0] * w; g += p[1] * w; b += p[2] * w; a += p[3] * w;
                        wsum += w;
                    };
                    sampleEdge(-(whole + 1), frac);
                    sampleEdge(whole + 1, frac);
                }
                std::uint8_t* d = dst
                    + (static_cast<std::size_t>(y) * workW + x) * 4u;
                const float inv = wsum > 0.f ? 1.f / wsum : 0.f;
                d[0] = static_cast<std::uint8_t>(r * inv + 0.5f);
                d[1] = static_cast<std::uint8_t>(g * inv + 0.5f);
                d[2] = static_cast<std::uint8_t>(b * inv + 0.5f);
                d[3] = static_cast<std::uint8_t>(a * inv + 0.5f);
            }
        }
    };
    std::uint8_t* src = work.data();
    std::uint8_t* dst = tmp.data();
    for (int i = 0; i < iterations; ++i) {
        pass(src, dst, true);
        pass(dst, src, false);
    }

    if (workW == outW && workH == outH) {
        image.rgba = std::move(work);
        return;
    }

    for (int y = 0; y < outH; ++y) {
        const float fy = (static_cast<float>(y) + 0.5f) * static_cast<float>(workH)
            / static_cast<float>(outH) - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, workH - 1);
        const int y1 = std::min(workH - 1, y0 + 1);
        const float ty = std::clamp(fy - static_cast<float>(y0), 0.f, 1.f);
        for (int x = 0; x < outW; ++x) {
            const float fx = (static_cast<float>(x) + 0.5f) * static_cast<float>(workW)
                / static_cast<float>(outW) - 0.5f;
            const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, workW - 1);
            const int x1 = std::min(workW - 1, x0 + 1);
            const float tx = std::clamp(fx - static_cast<float>(x0), 0.f, 1.f);
            const auto sample = [&](int sx, int sy, int c) {
                return work[static_cast<std::size_t>(sy) * workW * 4u
                            + static_cast<std::size_t>(sx) * 4u
                            + static_cast<std::size_t>(c)];
            };
            std::uint8_t* d = image.rgba.data()
                + (static_cast<std::size_t>(y) * outW + x) * 4u;
            for (int c = 0; c < 4; ++c) {
                const float v00 = sample(x0, y0, c);
                const float v10 = sample(x1, y0, c);
                const float v01 = sample(x0, y1, c);
                const float v11 = sample(x1, y1, c);
                const float v0 = v00 + (v10 - v00) * tx;
                const float v1 = v01 + (v11 - v01) * tx;
                d[c] = static_cast<std::uint8_t>(v0 + (v1 - v0) * ty + 0.5f);
            }
        }
    }
}

float SteamGridDbBackdrop::sampleLuminance(const DecodedImage& image) {
    if (image.rgba.empty() || image.width <= 0 || image.height <= 0)
        return -1.f;
    // Sparse grid (~32×18) — cheap enough for the decode worker thread.
    const int stepX = std::max(1, image.width / 32);
    const int stepY = std::max(1, image.height / 18);
    double sum = 0.0;
    int count = 0;
    for (int y = 0; y < image.height; y += stepY) {
        for (int x = 0; x < image.width; x += stepX) {
            const std::size_t i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width)
                                   + static_cast<std::size_t>(x)) * 4u;
            if (i + 2 >= image.rgba.size())
                continue;
            const float r = image.rgba[i] / 255.f;
            const float g = image.rgba[i + 1] / 255.f;
            const float b = image.rgba[i + 2] / 255.f;
            sum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            ++count;
        }
    }
    return count > 0 ? static_cast<float>(sum / count) : -1.f;
}

bool SteamGridDbBackdrop::useFullHeroOpacity() const {
    // Full-opacity heroes are single-row only; folder grid stays dimmed.
    return m_layoutMode == AppLayoutMode::DynamicLine;
}

bool SteamGridDbBackdrop::hasDisplayedHero() const {
    if (!m_enabled || !isVisible())
        return false;
    if (m_artworkOpacity.value() <= 0.05f)
        return false;
    if (m_carouselActive)
        return carouselHeroOnScreen();
    const auto& set = m_sets[m_current];
    if (m_heroExiting && m_heroExitDur > 0.001f
        && m_heroExitT >= m_heroExitDur * 0.92f)
        return false;
    return set.hasHero && set.hero.valid();
}

void SteamGridDbBackdrop::resolveEffectSlide(int effect, float& slideX,
                                             float& slideY) const {
    slideX = 0.f;
    slideY = 0.f;
    switch (effect) {
        case 3: slideX = 1.f; break;
        case 4: slideY = 1.f; break;
        case 5: slideX = -1.f; break;
        case 6: slideY = -1.f; break;
        case 7: {
            if (std::abs(m_switchDirX) >= std::abs(m_switchDirY)) {
                if (m_switchDirX > 0.001f) slideX = 1.f;
                else if (m_switchDirX < -0.001f) slideX = -1.f;
                else slideX = 1.f;
            } else {
                slideY = (m_switchDirY > 0.f) ? 1.f : -1.f;
            }
            break;
        }
        default: break;
    }
}

bool SteamGridDbBackdrop::startHeroExitAnimation() {
    if (m_carouselActive)
        return false;
    // Already animating out (e.g. moving across multiple no-hero games during
    // the same exit): keep the existing progress instead of restarting and
    // re-showing the old hero.
    if (m_heroExiting)
        return true;
    const auto& cur = m_sets[m_current];
    if (!(cur.hasHero || cur.hasLogo) || m_artworkOpacity.value() <= 0.05f)
        return false;
    const int effect = std::clamp(m_heroSwitchEffect, 0, 9);
    if (effect == 2) {
        // Instant: wipe immediately.
        m_heroExiting = false;
        m_showPreviousDuringCrossfade = false;
        m_currentDisplayedStale = true;
        m_artworkOpacity.setImmediate(0.f);
        m_fade.setImmediate(1.f);
        return true;
    }
    m_heroExiting = true;
    m_heroExitT = 0.f;
    m_heroExitSpeedScale = 1.f;
    m_heroExitEffect = effect;
    resolveEffectSlide(effect, m_heroExitSlideX, m_heroExitSlideY);
    const bool slide = (m_heroExitSlideX != 0.f || m_heroExitSlideY != 0.f);
    m_heroExitDur = slide ? 0.85f : (effect == 9 ? 0.95f : 0.90f);
    m_artworkOpacity.setImmediate(1.f);
    m_fade.setImmediate(1.f);
    return true;
}

bool SteamGridDbBackdrop::beginGapTransition(int newSet, std::uint64_t titleId) {
    if (m_carouselActive)
        return false;
    if (!useFullHeroOpacity() || !m_heroExiting
        || newSet < 0 || newSet >= static_cast<int>(m_sets.size())
        || newSet == m_current)
        return false;
    float sx = 0.f, sy = 0.f;
    resolveEffectSlide(m_heroExitEffect, sx, sy);
    if (sx == 0.f && sy == 0.f)
        resolveEffectSlide(m_heroSwitchEffect, sx, sy);
    if (sx == 0.f && sy == 0.f)
        return false; // fade/zoom effects keep the timed gap path
    const float raw = m_heroExitDur > 0.001f
        ? std::clamp(m_heroExitT / m_heroExitDur, 0.f, 1.f) : 1.f;
    const float a0 = nxui::Easing::inOutCubic(raw);
    const float speed = std::clamp(m_requestSpeed01, 0.f, 1.f);
    // Cursor speed scales the physical strip gap and total duration: fast
    // flick -> very short blank strip; pausing on no-hero -> wider strip.
    const float gap = 0.35f + (0.04f - 0.35f) * speed;
    const float startU = std::clamp(a0, 0.f, 1.f);
    const float endU = 1.f + gap;
    const float durScale = 0.95f + (0.42f - 0.95f) * speed;
    const float dur = std::max(0.06f, 0.85f * (endU - startU) * durScale);
    if (m_pendingDecode && m_pendingDecode->state)
        m_pendingDecode->state->cancelled.store(true);
    m_pendingDecode.reset();
    m_readyArtwork.reset();
    m_uploadStage = 0;
    m_sets[static_cast<std::size_t>(newSet)].titleId = titleId;
    m_sets[static_cast<std::size_t>(newSet)].logoTitleId = m_requestedLogoTitleId;
    m_gapOldSet = m_current;
    m_gapNewSet = newSet;
    m_gapStartU = startU;
    m_gapEndU = endU;
    m_gapElapsed = 0.f;
    m_gapTotalDur = dur;
    m_gapWidth = gap;
    m_gapSlideX = sx;
    m_gapSlideY = sy;
    m_gapTransition = true;
    m_heroExiting = false;
    m_heroExitSpeedScale = 1.f;
    m_enterAfterExit = false;
    m_pendingEnterSet = -1;
    m_pendingEnterTitle = 0;
    m_pendingEnterGapSec = 0.f;
    m_postExitGapSec = 0.f;
    m_showPreviousDuringCrossfade = false;
    m_currentDisplayedStale = true;
    m_holdDisplayedHero = false;
    m_fade.setImmediate(1.f);
    m_artworkOpacity.setImmediate(1.f);
    m_enterDurScale = 1.f;
    DebugLog::log("[steamgriddb-ui] gap transition title=%016llX speed=%.2f gapWidth=%.2f dur=%.0fms",
                  static_cast<unsigned long long>(titleId), speed, gap, dur * 1000.f);
    return true;
}

void SteamGridDbBackdrop::startDeferredEnter() {
    const int ps = m_pendingEnterSet;
    const std::uint64_t pt = m_pendingEnterTitle;
    m_enterAfterExit = false;
    m_pendingEnterSet = -1;
    m_pendingEnterTitle = 0;
    m_pendingEnterGapSec = 0.f;
    m_postExitGapSec = 0.f;
    if (ps >= 0 && ps < static_cast<int>(m_sets.size())
        && m_sets[static_cast<std::size_t>(ps)].titleId == pt
        && (m_sets[static_cast<std::size_t>(ps)].hasHero
            || m_sets[static_cast<std::size_t>(ps)].hasLogo)) {
        m_currentDisplayedStale = true;
        m_showPreviousDuringCrossfade = false;
        beginCrossfade(ps, pt);
        DebugLog::log("[steamgriddb-ui] enter deferred hero after blank title=%016llX",
                      static_cast<unsigned long long>(pt));
    }
}

void SteamGridDbBackdrop::resumeHeroEnter(int setIndex, std::uint64_t titleId) {
    const float raw = std::clamp(
        m_heroExitDur > 0.001f ? m_heroExitT / m_heroExitDur : 1.f, 0.f, 1.f);
    const float exitSlideX = m_heroExitSlideX;
    const float exitSlideY = m_heroExitSlideY;

    m_heroExiting = false;
    m_heroExitT = 0.f;
    m_showPreviousDuringCrossfade = false;
    m_currentDisplayedStale = false;
    m_holdDisplayedHero = false;

    // Same game with a different hero file = view switch; otherwise it is a
    // cursor move back to the hero, so reuse the cursor-linked switch effect.
    const bool viewSwitch = m_sets[m_current].titleId == titleId
        && m_sets[m_current].titleId != 0
        && m_sets[setIndex].heroPath != m_sets[m_current].heroPath;
    m_activeSwitchEffect = viewSwitch ? m_heroViewSwitchEffect : m_heroSwitchEffect;
    m_sets[setIndex].titleId = titleId;
    m_sets[setIndex].logoTitleId = m_requestedLogoTitleId;
    m_current = setIndex;

    if (m_activeSwitchEffect == 2) {
        m_fade.setImmediate(1.f);
        m_artworkOpacity.setImmediate(1.f);
        return;
    }

    float slideX = 0.f, slideY = 0.f;
    resolveEffectSlide(m_activeSwitchEffect, slideX, slideY);
    const bool slide = (slideX != 0.f || slideY != 0.f);
    const bool elastic = (m_activeSwitchEffect == 9);
    const float dur = slide ? 0.85f : (elastic ? 0.95f : 0.90f);

    // Match the entry progress t0 to what the exit animation is currently
    // showing so the hero continues seamlessly from its on-screen position.
    float t0 = 0.f;
    if (slide) {
        const float e = nxui::Easing::inOutCubic(raw);
        const bool reversed =
            (slideX != 0.f && exitSlideX == -slideX && exitSlideY == 0.f)
            || (slideY != 0.f && exitSlideY == -slideY && exitSlideX == 0.f);
        t0 = reversed ? 1.f - e : 0.f;
    } else if (m_activeSwitchEffect == 1 || m_activeSwitchEffect == 8
               || m_activeSwitchEffect == 9) {
        t0 = 1.f - nxui::Easing::outCubic(raw);
    } else {
        t0 = 1.f - nxui::Easing::inOutCubic(raw);
    }
    t0 = std::clamp(t0, 0.f, 1.f);

    if (slide) {
        // Exit slides keep full opacity with a slight 10% fade; restore it.
        m_artworkOpacity.setImmediate(1.f - 0.10f * raw);
        m_artworkOpacity.set(1.f, std::max(0.10f, dur * 0.5f),
                             nxui::Easing::outCubic);
    } else {
        m_artworkOpacity.setImmediate(1.f);
    }
    if (t0 >= 0.999f) {
        m_fade.setImmediate(1.f);
        return;
    }
    m_fade.setImmediate(t0);
    m_fade.set(1.f, dur * (1.f - t0),
               elastic ? nxui::Easing::linear
                       : (slide ? nxui::Easing::inOutCubic : nxui::Easing::outCubic));
}

float SteamGridDbBackdrop::displayedHeroOpacity() const {
    if (!m_enabled || !isVisible())
        return 0.f;
    const float art = std::clamp(m_artworkOpacity.value(), 0.f, 1.f);
    if (art <= 0.002f)
        return 0.f;
    if (m_carouselActive)
        return carouselHeroOnScreen() ? art : 0.f;
    if (m_heroExiting) {
        const float t = m_heroExitDur > 0.001f
            ? std::clamp(m_heroExitT / m_heroExitDur, 0.f, 1.f)
            : 1.f;
        const auto& curSet = m_sets[m_current];
        if (!(curSet.hasHero && curSet.hero.valid()))
            return 0.f;
        return art * (1.f - nxui::Easing::outCubic(t));
    }
    const auto& cur = m_sets[m_current];
    const auto& prev = m_sets[1 - m_current];
    const bool curHero = cur.hasHero && cur.hero.valid();
    const bool prevHero = m_showPreviousDuringCrossfade
        && prev.hasHero && prev.hero.valid();
    if (!curHero && !prevHero)
        return 0.f;
    if (curHero && prevHero)
        return art;
    const float t = std::clamp(m_fade.value(), 0.f, 1.f);
    if (curHero)
        return art * t; // entering hero: fade wallpaper over full transition
    return art * (1.f - t); // outgoing hero to logo-only selection
}

float SteamGridDbBackdrop::displayedHeroLuminance() const {
    if (!hasDisplayedHero())
        return -1.f;
    if (m_carouselActive) {
        const auto& cur = m_sets[m_current];
        if (cur.carouselSlot != -1000000000 && cur.hasHero && cur.hero.valid()) {
            const float dx = static_cast<float>(cur.carouselSlot) - m_carouselOffset;
            if (dx < 0.999f && dx > -0.999f)
                return cur.heroLuminance;
        }
        for (const auto& set : m_sets) {
            if (!(set.hasHero && set.hero.valid())
                || set.carouselSlot == -1000000000)
                continue;
            const float dx = static_cast<float>(set.carouselSlot) - m_carouselOffset;
            if (dx < 0.999f && dx > -0.999f)
                return set.heroLuminance;
        }
        return -1.f;
    }
    return m_sets[m_current].heroLuminance;
}

void SteamGridDbBackdrop::startPendingDecode(std::uint64_t heroTitleId,
                                             std::uint64_t logoTitleId,
                                             bool portrait,
                                             bool logoOnly,
                                             const std::string& heroPathOverride) {
    const std::string heroFile = !heroPathOverride.empty()
        ? heroPathOverride : resolvedHeroPath(heroTitleId);
    auto state = std::make_shared<DecodeState>();
    state->artwork.titleId = heroTitleId;
    state->artwork.heroPath = heroFile;
    state->artwork.logoTitleId = logoTitleId;
    state->artwork.portrait = portrait;
    state->artwork.logoOnly = logoOnly;
    // Focused current-orientation jobs carry the request generation; opposite
    // warm / neighbour prefetch stay generation 0 so they land in the cache.
    state->artwork.generation =
        (heroTitleId == m_requestedTitleId
         && logoTitleId == m_requestedLogoTitleId
         && portrait == m_portraitBackdrop
         && (logoOnly || heroFile == m_requestedHeroPath))
            ? m_requestGeneration
            : 0;

    const int heroW = m_heroW;
    const int heroH = m_heroH;
    const int blur = m_heroBlur;
    auto work = [state, heroTitleId, logoTitleId, heroW, heroH, blur,
                 portrait, logoOnly, heroFile]() {
        const auto started = std::chrono::steady_clock::now();
        if (!logoOnly && heroTitleId != 0 && heroW > 0 && heroH > 0) {
            // Read metadata.json on the worker thread, not the UI thread.
            const auto presentation =
                SteamGridDbManager::heroPresentation(heroTitleId, portrait);
            // Fixed canvases let both double-buffer slots reuse their existing
            // MemBlocks. Per-title fill/focus come from metadata.json
            // (Customize Hero); default is center fill.
            state->artwork.hero = decodeImage(
                heroFile, heroW, heroH,
                presentation.fill, presentation.focusX, presentation.focusY,
                presentation.activeZoom());
            if (blur > 0 && !state->cancelled.load())
                blurHero(state->artwork.hero, blur);
            if (!state->cancelled.load())
                state->artwork.heroLuminance = sampleLuminance(state->artwork.hero);
        }
        if (!state->cancelled.load() && logoTitleId != 0) {
            state->artwork.logo = decodeImage(
                SteamGridDbManager::logoPath(logoTitleId), 384, 192, false);
        }
        state->artwork.decodeMilliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
    };

    PendingDecode pending;
    pending.state = state;
    if (m_threadPool)
        pending.future = m_threadPool->submit(std::move(work));
    else
        pending.future = std::async(std::launch::async, std::move(work));
    m_pendingDecode = std::move(pending);
}

void SteamGridDbBackdrop::beginCrossfade(int nextSet, std::uint64_t titleId) {
    if (m_carouselActive) {
        if (nextSet < 0 || nextSet >= static_cast<int>(m_sets.size()))
            return;
        m_heroExiting = false;
        m_enterAfterExit = false;
        m_pendingEnterSet = -1;
        m_pendingEnterTitle = 0;
        m_pendingEnterGapSec = 0.f;
        m_postExitGapSec = 0.f;
        m_enterDurScale = 1.f;
        m_showPreviousDuringCrossfade = false;
        auto& target = m_sets[static_cast<std::size_t>(nextSet)];
        target.titleId = titleId;
        target.logoTitleId = m_requestedLogoTitleId;
        target.carouselSlot = m_carouselFocusIndex;
        m_current = nextSet;
        m_currentDisplayedStale = false;
        m_holdDisplayedHero = false;
        m_fade.setImmediate(1.f);
        m_artworkOpacity.setImmediate(1.f);
        DebugLog::log("[steamgriddb-ui] carousel place title=%016llX slot=%d set=%d",
                      static_cast<unsigned long long>(titleId),
                      m_carouselFocusIndex, nextSet);
        return;
    }
    if (m_heroExiting) {
        if (beginGapTransition(nextSet, titleId))
            return;
        // Old hero is still leaving (no-hero pass): park the new hero in its
        // already-uploaded set and enter only after the exit reaches blank.
        m_sets[nextSet].titleId = titleId;
        m_sets[nextSet].logoTitleId = m_requestedLogoTitleId;
        m_pendingEnterSet = nextSet;
        m_pendingEnterTitle = titleId;
        m_enterAfterExit = true;
        m_showPreviousDuringCrossfade = false;
        m_currentDisplayedStale = true;
        const float speed = m_requestSpeed01;
        m_pendingEnterGapSec = 0.20f + (0.02f - 0.20f) * speed;
        m_enterDurScale = 0.95f + (0.42f - 0.95f) * speed;
        m_heroExitSpeedScale = std::max(
            m_heroExitSpeedScale, 1.5f + (5.0f - 1.5f) * speed);
        DebugLog::log("[steamgriddb-ui] defer crossfade until exit done title=%016llX speed=%.2f gap=%.0fms",
                      static_cast<unsigned long long>(titleId),
                      speed, m_pendingEnterGapSec * 1000.f);
        return;
    }
    m_heroExiting = false;
    const float enterScale = std::clamp(m_enterDurScale, 0.25f, 1.5f);
    m_enterDurScale = 1.f;
    if (m_snapNextCrossfade) {
        m_snapNextCrossfade = false;
        m_showPreviousDuringCrossfade = false;
        m_sets[nextSet].titleId = titleId;
        m_sets[nextSet].logoTitleId = m_requestedLogoTitleId;
        m_current = nextSet;
        m_currentDisplayedStale = false;
        m_holdDisplayedHero = false;
        m_fade.setImmediate(1.f);
        m_artworkOpacity.setImmediate(1.f);
        return;
    }
    // Same game with a different hero file = view switch (hero ↔ wide hero);
    // otherwise it is a cursor move between games.
    const bool viewSwitch = m_sets[m_current].titleId == titleId
        && m_sets[m_current].titleId != 0
        && m_sets[nextSet].heroPath != m_sets[m_current].heroPath;
    m_activeSwitchEffect = viewSwitch ? m_heroViewSwitchEffect : m_heroSwitchEffect;
    m_sets[nextSet].titleId = titleId;
    m_sets[nextSet].logoTitleId = m_requestedLogoTitleId;
    m_current = nextSet;
    m_currentDisplayedStale = false;
    m_holdDisplayedHero = false;
    if (m_activeSwitchEffect == 2) {
        // Instant switch: discard the previous hero immediately.
        m_showPreviousDuringCrossfade = false;
        m_fade.setImmediate(1.f);
        m_artworkOpacity.setImmediate(1.f);
        return;
    }
    const bool slide = (m_activeSwitchEffect >= 3 && m_activeSwitchEffect <= 7);
    const bool elastic = (m_activeSwitchEffect == 9);
    const float dur = (slide ? 0.85f : (elastic ? 0.95f : 0.90f)) * enterScale;
    m_fade.setImmediate(0.f);
    m_fade.set(1.f, dur,
               elastic ? nxui::Easing::linear
                       : (slide ? nxui::Easing::inOutCubic : nxui::Easing::outCubic));
    m_artworkOpacity.set(1.f, 0.30f * enterScale, nxui::Easing::outCubic);
}

nxui::Rect SteamGridDbBackdrop::fillRect(const nxui::Texture& texture,
                                         const nxui::Rect& area,
                                         float focusX, float focusY) {
    if (!texture.valid()) return area;
    focusX = std::clamp(focusX, 0.f, 1.f);
    focusY = std::clamp(focusY, 0.f, 1.f);
    const float scale = std::max(area.width / texture.width(), area.height / texture.height());
    const float w = texture.width() * scale;
    const float h = texture.height() * scale;
    return {area.x + (area.width - w) * focusX, area.y + (area.height - h) * focusY, w, h};
}

nxui::Rect SteamGridDbBackdrop::containRect(const nxui::Texture& texture,
                                            const nxui::Rect& area) {
    if (!texture.valid()) return area;
    const float scale = std::min(area.width / texture.width(), area.height / texture.height());
    const float w = texture.width() * scale;
    const float h = texture.height() * scale;
    return {area.x + (area.width - w) * 0.5f, area.y + (area.height - h) * 0.5f, w, h};
}

void SteamGridDbBackdrop::drawSet(nxui::Renderer& renderer,
                                  const ArtworkSet& set,
                                  float alpha, float scale,
                                  float dxFrac, float dyFrac,
                                  float scrimAlpha) const {
    if (alpha <= 0.002f) return;
    const nxui::Rect screenBase = rect();
    nxui::Rect screen = screenBase;
    if (std::abs(scale - 1.f) > 0.0005f) {
        const float w = screenBase.width * scale;
        const float h = screenBase.height * scale;
        screen = {screenBase.x + (screenBase.width - w) * 0.5f,
                  screenBase.y + (screenBase.height - h) * 0.5f, w, h};
    }
    screen.x += screenBase.width * dxFrac;
    screen.y += screenBase.height * dyFrac;

    if (set.hasHero && set.hero.valid()) {
        const bool fullHero = useFullHeroOpacity();
        // Grid: hero alpha = (1 - mask) lets the theme-colour gradient behind
        // act as the mask. The custom wallpaper fades out separately via
        // WaraWaraBackground's wallpaper fade, so no white mask overlay is
        // painted over the wallpaper during transitions.
        const float heroAlpha = fullHero ? 1.f : (1.f - m_gridHeroMaskOpacity);
        renderer.pushClipRect(screenBase);
        renderer.drawTexture(&set.hero, fillRect(set.hero, screen, 0.5f, 0.5f),
                             nxui::Color::white().withAlpha(alpha * heroAlpha));
        renderer.popClipRect();
        if (fullHero) {
            // Soft bottom scrim so chrome stays legible over bright/dark heroes.
            // During hero exit/enter this scrim follows the effective hero
            // coverage (instead of staying at ~full strength during slide-out
            // and vanishing in one frame, which flashed the wallpaper bright).
            const float sa = scrimAlpha >= 0.f ? scrimAlpha : alpha;
            renderer.drawGradientRect(
                screenBase,
                nxui::Color(0.f, 0.f, 0.f, 0.04f * sa),
                nxui::Color(0.f, 0.f, 0.f, 0.46f * sa));
        }
    }

    if (m_layoutMode != AppLayoutMode::DynamicLine) return;

    if (m_showLogo && set.hasLogo && set.logo.valid()) {
        nxui::Rect logoArea = m_logoArea;
        if (std::abs(scale - 1.f) > 0.0005f) {
            const float w = logoArea.width * scale;
            const float h = logoArea.height * scale;
            logoArea = {logoArea.x + (logoArea.width - w) * 0.5f,
                        logoArea.y + (logoArea.height - h) * 0.5f, w, h};
        }
        logoArea.x += screenBase.width * dxFrac;
        logoArea.y += screenBase.height * dyFrac;
        // containRect centres and constrains the logo inside the gutter band.
        renderer.drawTexture(&set.logo, containRect(set.logo, logoArea),
                             nxui::Color::white().withAlpha(0.96f * alpha));
    }
}

void SteamGridDbBackdrop::drawCarouselSet(nxui::Renderer& renderer,
                                          const ArtworkSet& set,
                                          float dxFrac, float alpha) const {
    if (alpha <= 0.002f)
        return;
    if (dxFrac >= 0.999f || dxFrac <= -0.999f)
        return;
    const nxui::Rect screenBase = rect();
    nxui::Rect screen = screenBase;
    screen.x += screenBase.width * dxFrac;
    renderer.pushClipRect(screenBase);
    if (set.hasHero && set.hero.valid()) {
        renderer.drawTexture(&set.hero, fillRect(set.hero, screen, 0.5f, 0.5f),
                             nxui::Color::white().withAlpha(alpha));
        renderer.drawGradientRect(
            screen,
            nxui::Color(0.f, 0.f, 0.f, 0.04f * alpha),
            nxui::Color(0.f, 0.f, 0.f, 0.46f * alpha));
    }
    renderer.popClipRect();
    if (m_showLogo && set.hasLogo && set.logo.valid()) {
        nxui::Rect logoArea = m_logoArea;
        logoArea.x += screenBase.width * dxFrac;
        renderer.pushClipRect(screenBase);
        renderer.drawTexture(&set.logo, containRect(set.logo, logoArea),
                             nxui::Color::white().withAlpha(0.96f * alpha));
        renderer.popClipRect();
    }
}

void SteamGridDbBackdrop::onUpdate(float dt) {
    m_clock += std::max(dt, 0.f);
    m_fade.update(std::min(dt, 0.04f));
    m_artworkOpacity.update(std::min(dt, 0.04f));
    if (!m_carouselActive && m_gapTransition) {
        m_gapElapsed += std::min(std::max(dt, 0.f), 0.05f);
        if (m_gapElapsed < m_gapTotalDur)
            return;
        m_gapTransition = false;
        m_current = m_gapNewSet;
        m_sets[static_cast<std::size_t>(m_current)].titleId = m_requestedTitleId;
        m_sets[static_cast<std::size_t>(m_current)].logoTitleId = m_requestedLogoTitleId;
        m_currentDisplayedStale = false;
        m_showPreviousDuringCrossfade = false;
        m_holdDisplayedHero = false;
        m_heroExiting = false;
        m_fade.setImmediate(1.f);
        m_artworkOpacity.setImmediate(1.f);
        m_enterDurScale = 1.f;
    }
    if (!m_carouselActive && m_heroExiting) {
        m_heroExitT += std::min(std::max(dt, 0.f), 0.05f) * m_heroExitSpeedScale;
        if (m_heroExitT >= m_heroExitDur) {
            m_heroExiting = false;
            m_heroExitSpeedScale = 1.f;
            m_showPreviousDuringCrossfade = false;
            m_currentDisplayedStale = true;
            m_artworkOpacity.setImmediate(0.f);
            m_fade.setImmediate(1.f);
            if (m_enterAfterExit) {
                m_postExitGapSec = std::max(0.f, m_pendingEnterGapSec);
                m_pendingEnterGapSec = 0.f;
                if (m_postExitGapSec <= 0.001f)
                    startDeferredEnter();
            }
        }
    }
    if (!m_carouselActive && !m_heroExiting && m_enterAfterExit && m_postExitGapSec > 0.f) {
        // Short blank gap between the old hero leaving and the next hero
        // entering; width is speed-scaled above.
        m_postExitGapSec -= std::min(std::max(dt, 0.f), 0.05f);
        if (m_postExitGapSec <= 0.f)
            startDeferredEnter();
    }
    if (m_preloadGapSec > 0.f)
        m_preloadGapSec = std::max(0.f, m_preloadGapSec - dt);

    if (m_pendingDecode
        && m_pendingDecode->future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            m_pendingDecode->future.get();
        } catch (...) {
        }
        auto state = std::move(m_pendingDecode->state);
        m_pendingDecode.reset();
        if (state && !state->cancelled.load()
            && state->artwork.titleId == m_requestedTitleId
            && state->artwork.logoTitleId == m_requestedLogoTitleId
            && state->artwork.portrait == m_portraitBackdrop
            && state->artwork.heroPath == m_requestedHeroPath
            && state->artwork.generation == m_requestGeneration) {
            DebugLog::log("[steamgriddb-ui] decoded title=%016llX logo=%016llX in %ldms hero=%d %dx%d blur=%d logo=%d portrait=%d",
                          static_cast<unsigned long long>(state->artwork.titleId),
                          static_cast<unsigned long long>(state->artwork.logoTitleId),
                          state->artwork.decodeMilliseconds,
                          state->artwork.hero.rgba.empty() ? 0 : 1,
                          state->artwork.hero.width, state->artwork.hero.height,
                          m_heroBlur,
                          state->artwork.logo.rgba.empty() ? 0 : 1,
                          state->artwork.portrait ? 1 : 0);
            const bool hasArtwork = state->artwork.logoOnly
                                 || !state->artwork.hero.rgba.empty()
                                 || !state->artwork.logo.rgba.empty();
            if (hasArtwork) {
                m_readyArtwork = std::move(state->artwork);
                m_uploadStage = 0;
            } else {
                m_missingArtworkTitleIds.push_back(state->artwork.titleId);
                if (m_missingArtworkTitleIds.size() > kMissingCacheLimit)
                    m_missingArtworkTitleIds.erase(m_missingArtworkTitleIds.begin());
                m_appliedGeneration = m_requestGeneration;
                m_artworkOpacity.set(0.f, 0.22f, nxui::Easing::outCubic);
            }
        } else if (state && !state->cancelled.load()
                   && !state->artwork.logoOnly
                   && (!state->artwork.hero.rgba.empty()
                       || !state->artwork.logo.rgba.empty())
                   && (std::find(m_preloadTitleIds.begin(), m_preloadTitleIds.end(),
                                 state->artwork.titleId) != m_preloadTitleIds.end()
                       // Opposite-orientation warm for the focused title.
                       || (state->artwork.titleId == m_requestedTitleId
                           && state->artwork.portrait != m_portraitBackdrop)
                       // Alternate hero variant (widehero ↔ hero) warm.
                       || (state->artwork.titleId == m_requestedTitleId
                           && state->artwork.heroPath != m_requestedHeroPath))) {
            DebugLog::log("[steamgriddb-ui] prefetched title=%016llX in %ldms hero=%d %dx%d blur=%d logo=%d portrait=%d",
                          static_cast<unsigned long long>(state->artwork.titleId),
                          state->artwork.decodeMilliseconds,
                          state->artwork.hero.rgba.empty() ? 0 : 1,
                          state->artwork.hero.width, state->artwork.hero.height,
                          m_heroBlur,
                          state->artwork.logo.rgba.empty() ? 0 : 1,
                          state->artwork.portrait ? 1 : 0);
            m_decodedCache.erase(
                std::remove_if(m_decodedCache.begin(), m_decodedCache.end(),
                    [&state](const auto& artwork) {
                        return artwork.titleId == state->artwork.titleId
                            && artwork.heroPath == state->artwork.heroPath
                            && artwork.logoTitleId == state->artwork.logoTitleId
                            && artwork.portrait == state->artwork.portrait;
                    }),
                m_decodedCache.end());
            m_decodedCache.push_back(std::move(state->artwork));
            trimDecodedCache();
        } else if (state && !state->cancelled.load()
                   && std::find(m_preloadTitleIds.begin(), m_preloadTitleIds.end(),
                                state->artwork.titleId) != m_preloadTitleIds.end()
                   && state->artwork.hero.rgba.empty()
                   && state->artwork.logo.rgba.empty()) {
            if (std::find(m_missingArtworkTitleIds.begin(),
                          m_missingArtworkTitleIds.end(), state->artwork.titleId)
                == m_missingArtworkTitleIds.end()) {
                m_missingArtworkTitleIds.push_back(state->artwork.titleId);
                if (m_missingArtworkTitleIds.size() > kMissingCacheLimit)
                    m_missingArtworkTitleIds.erase(m_missingArtworkTitleIds.begin());
            }
        }
    }

    if (m_readyArtwork && m_readyArtwork->generation != m_requestGeneration) {
        m_readyArtwork.reset();
        m_uploadStage = 0;
    }

    if (m_readyArtwork) {
        auto& decoded = *m_readyArtwork;
        if (decoded.logoOnly) {
            // Keep the on-screen hero; swap logo on the current set only.
            // Never touch m_fade / m_artworkOpacity — that is what made override
            // scrubbing flash the shared folder hero.
            auto& target = m_sets[m_current];
            m_currentDisplayedStale = false;
            if (m_uploadStage == 0) {
                if (!decoded.logo.rgba.empty()) {
                    target.hasLogo = target.logo.loadFromPixels(
                        m_gpu, m_renderer, decoded.logo.rgba.data(),
                        decoded.logo.width, decoded.logo.height);
                } else {
                    target.hasLogo = false;
                }
                target.logoTitleId = decoded.logoTitleId;
                target.titleId = decoded.titleId;
                decoded.logo.rgba.clear();
                m_appliedGeneration = decoded.generation;
                m_readyArtwork.reset();
                m_uploadStage = 0;
                m_showPreviousDuringCrossfade = false;
                m_holdDisplayedHero = false;
                m_fade.setImmediate(1.f);
                m_artworkOpacity.setImmediate(1.f);
            }
            return;
        }

        auto& target = m_sets[1 - m_current];
        if (m_uploadStage == 0) {
            if (m_waitForGpuBeforeUpload) {
                // The inactive set may still be referenced by an in-flight
                // crossfade command buffer. Replacing its image storage before
                // the queue drains causes a GPU read page fault.
                DebugLog::log("[steamgriddb-ui] draining GPU before forced backdrop upload title=%016lX",
                              static_cast<unsigned long>(decoded.titleId));
                m_gpu.waitIdle();
#ifdef NXUI_BACKEND_DEKO3D
                m_renderer.reclaimReleasedTextureSlotsAfterIdle();
#endif
                m_waitForGpuBeforeUpload = false;
            }
            target.portrait = decoded.portrait;
            target.heroPath = decoded.heroPath;
            target.logoTitleId = decoded.logoTitleId;
            target.hasHero = !decoded.hero.rgba.empty()
                && target.hero.loadFromPixels(m_gpu, m_renderer, decoded.hero.rgba.data(),
                                              decoded.hero.width, decoded.hero.height);
            target.heroLuminance = target.hasHero ? decoded.heroLuminance : -1.f;
            decoded.hero.rgba.clear();
        } else if (m_uploadStage == 1) {
            target.hasLogo = !decoded.logo.rgba.empty()
                && target.logo.loadFromPixels(m_gpu, m_renderer, decoded.logo.rgba.data(),
                                              decoded.logo.width, decoded.logo.height);
            decoded.logo.rgba.clear();
        }
        ++m_uploadStage;
        if (m_uploadStage >= 2) {
            const int next = 1 - m_current;
            const std::uint64_t titleId = decoded.titleId;
            m_appliedGeneration = decoded.generation;
            m_readyArtwork.reset();
            m_uploadStage = 0;
            beginCrossfade(next, titleId);
        }
        return; // Strictly cap artwork uploads to one per frame.
    }

    if (!m_pendingDecode && m_appliedGeneration != m_requestGeneration) {
        m_decodeDebounce = std::max(0.f, m_decodeDebounce - dt);
        if (m_decodeDebounce <= 0.f)
            startPendingDecode(m_requestedTitleId, m_requestedLogoTitleId,
                               m_portraitBackdrop, false, m_requestedHeroPath);
    } else if (!m_pendingDecode && !m_readyArtwork
               && !m_preloadPaused && m_preloadGapSec <= 0.f) {
        // Priority: decode neighbour games' heroes first so moving the cursor
        // during normal browsing hits the decoded cache immediately instead of
        // waiting behind orientation / alternate-variant warm-up jobs.
        for (std::uint64_t titleId : m_preloadTitleIds) {
            const bool decoded = hasDecodedArtwork(titleId, m_portraitBackdrop);
            const bool missing = std::find(m_missingArtworkTitleIds.begin(),
                                           m_missingArtworkTitleIds.end(), titleId)
                != m_missingArtworkTitleIds.end();
            if (!decoded && !missing && !hasGpuArtwork(titleId, m_portraitBackdrop)) {
                DebugLog::log("[steamgriddb-ui] prefetch scheduled title=%016llX",
                              static_cast<unsigned long long>(titleId));
                startPendingDecode(titleId, titleId, m_portraitBackdrop);
                m_preloadGapSec = m_preloadMinInterval;
                return;
            }
        }
        // Warm the opposite Customize Hero slot for the focused title so Flip-
        // Grip / landscape rotates can swap crops without a post-flip hitch.
        if (m_requestedTitleId != 0
            && m_appliedGeneration == m_requestGeneration
            && !(m_oppositeWarmCheckedGen == m_requestGeneration
                 && m_oppositeWarmCheckedPortrait == m_portraitBackdrop)) {
            const bool opposite = !m_portraitBackdrop;
            const auto cur = SteamGridDbManager::heroPresentation(
                m_requestedTitleId, m_portraitBackdrop);
            const auto other = SteamGridDbManager::heroPresentation(
                m_requestedTitleId, opposite);
            if (!presentationEqual(cur, other)
                && !hasGpuArtwork(m_requestedTitleId, opposite)
                && !hasDecodedArtwork(m_requestedTitleId, opposite)) {
                DebugLog::log("[steamgriddb-ui] orientation warm title=%016llX portrait=%d",
                              static_cast<unsigned long long>(m_requestedTitleId),
                              opposite ? 1 : 0);
                startPendingDecode(m_requestedTitleId, m_requestedLogoTitleId, opposite, false, m_requestedHeroPath);
                m_preloadGapSec = m_preloadMinInterval;
                return;
            }
            // Nothing to warm for this request: don't re-read the metadata
            // files until a new request (or a cache invalidation) arrives.
            m_oppositeWarmCheckedGen = m_requestGeneration;
            m_oppositeWarmCheckedPortrait = m_portraitBackdrop;
        }
        // Warm the alternate hero variant (widehero ↔ hero) for the focused
        // title so the first source switch while staying on the same game is
        // instant instead of decoding on demand.
        if (m_requestedTitleId != 0
            && m_appliedGeneration == m_requestGeneration
            && !(m_altHeroWarmCheckedGen == m_requestGeneration
                 && m_altHeroWarmCheckedPath == m_requestedHeroPath)) {
            m_altHeroWarmCheckedGen = m_requestGeneration;
            m_altHeroWarmCheckedPath = m_requestedHeroPath;
            const std::string normal = SteamGridDbManager::heroPath(m_requestedTitleId);
            const std::string wide = SteamGridDbManager::wideHeroPath(m_requestedTitleId);
            std::string alt;
            if (m_requestedHeroPath == normal)
                alt = wide;
            else if (m_requestedHeroPath == wide)
                alt = normal;
            if (!alt.empty()) {
                bool cached = false;
                for (const auto& artwork : m_decodedCache) {
                    if (artwork.titleId == m_requestedTitleId
                        && artwork.heroPath == alt
                        && artwork.logoTitleId == m_requestedLogoTitleId
                        && artwork.portrait == m_portraitBackdrop
                        && !artwork.logoOnly) {
                        cached = true;
                        break;
                    }
                }
                std::error_code ec;
                if (!cached && std::filesystem::is_regular_file(alt, ec)) {
                    DebugLog::log("[steamgriddb-ui] alt-hero warm title=%016llX",
                                  static_cast<unsigned long long>(m_requestedTitleId));
                    startPendingDecode(m_requestedTitleId, m_requestedLogoTitleId,
                                       m_portraitBackdrop, false, alt);
                    m_preloadGapSec = m_preloadMinInterval;
                    return;
                }
            }
        }
    }
}

void SteamGridDbBackdrop::onRender(nxui::Renderer& renderer) {
    if (!m_enabled || opacity() <= 0.002f) return;
    if (m_carouselActive) {
        const float art = std::clamp(m_artworkOpacity.value(), 0.f, 1.f) * opacity();
        auto drawOne = [&](int idx) {
            if (idx < 0 || idx >= static_cast<int>(m_sets.size()))
                return;
            const auto& set = m_sets[static_cast<std::size_t>(idx)];
            if (set.carouselSlot == -1000000000)
                return;
            const float dx = static_cast<float>(set.carouselSlot) - m_carouselOffset;
            drawCarouselSet(renderer, set, dx, art);
        };
        // Draw the previous segment first so the newly focused segment wins
        // at the shared boundary.
        drawOne(1 - m_current);
        drawOne(m_current);
        return;
    }
    if (m_gapTransition) {
        const float q = m_gapTotalDur > 0.001f
            ? std::clamp(m_gapElapsed / m_gapTotalDur, 0.f, 1.f) : 1.f;
        const float u = m_gapStartU
            + (m_gapEndU - m_gapStartU) * nxui::Easing::inOutCubic(q);
        const float a = std::clamp(u, 0.f, 1.f);
        const float b = 1.f + m_gapWidth - u;
        const float art = std::clamp(m_artworkOpacity.value(), 0.f, 1.f) * opacity();
        const nxui::Rect screenBase = rect();
        auto drawGapHero = [&](const ArtworkSet& set, float dxFrac, float dyFrac,
                               float alpha) {
            if (alpha <= 0.002f || !(set.hasHero && set.hero.valid())) return;
            if (dxFrac >= 0.999f || dxFrac <= -0.999f
                || dyFrac >= 0.999f || dyFrac <= -0.999f)
                return;
            nxui::Rect screen = screenBase;
            screen.x += screenBase.width * dxFrac;
            screen.y += screenBase.height * dyFrac;
            renderer.pushClipRect(screenBase);
            renderer.drawTexture(&set.hero, fillRect(set.hero, screen, 0.5f, 0.5f),
                                 nxui::Color::white().withAlpha(alpha));
            // Per-hero scrim over its own moving card only — the blank strip
            // between the two heroes stays uncovered/bright wallpaper.
            renderer.drawGradientRect(
                screen,
                nxui::Color(0.f, 0.f, 0.f, 0.04f * alpha),
                nxui::Color(0.f, 0.f, 0.f, 0.46f * alpha));
            renderer.popClipRect();
            if (m_showLogo && set.hasLogo && set.logo.valid()) {
                nxui::Rect logoArea = m_logoArea;
                logoArea.x += screenBase.width * dxFrac;
                logoArea.y += screenBase.height * dyFrac;
                renderer.drawTexture(&set.logo, containRect(set.logo, logoArea),
                                     nxui::Color::white().withAlpha(0.96f * alpha));
            }
        };
        if (a < 0.999f)
            drawGapHero(m_sets[static_cast<std::size_t>(m_gapOldSet)],
                        -m_gapSlideX * a, -m_gapSlideY * a, art);
        if (b < 0.999f)
            drawGapHero(m_sets[static_cast<std::size_t>(m_gapNewSet)],
                        m_gapSlideX * b, m_gapSlideY * b, art);
        return;
    }
    if (m_heroExiting) {
        const float raw = m_heroExitDur > 0.001f
            ? std::clamp(m_heroExitT / m_heroExitDur, 0.f, 1.f) : 1.f;
        const float baseAlpha = std::clamp(m_artworkOpacity.value(), 0.f, 1.f) * opacity();
        const bool exitingSlide =
            (m_heroExitSlideX != 0.f || m_heroExitSlideY != 0.f);
        float alpha = baseAlpha;
        float scale = 1.f;
        float dxFrac = 0.f, dyFrac = 0.f;
        if (exitingSlide) {
            const float e = nxui::Easing::inOutCubic(raw);
            // Old hero leaves opposite to cursor movement direction.
            dxFrac = -m_heroExitSlideX * e;
            dyFrac = -m_heroExitSlideY * e;
            alpha = baseAlpha * (1.f - 0.10f * raw);
        } else if (m_heroExitEffect == 1) {
            const float e = nxui::Easing::outCubic(raw);
            scale = 1.f + 0.12f * e;
            alpha = baseAlpha * (1.f - e);
        } else if (m_heroExitEffect == 8) {
            const float e = nxui::Easing::outCubic(raw);
            scale = 1.f - 0.14f * e;
            alpha = baseAlpha * (1.f - e);
        } else if (m_heroExitEffect == 9) {
            const float e = nxui::Easing::outCubic(raw);
            scale = 1.f - 0.28f * e;
            alpha = baseAlpha * (1.f - e);
        } else {
            alpha = baseAlpha * (1.f - nxui::Easing::inOutCubic(raw));
        }
        // Match wallpaper brightening: the full-hero dark scrim fades with the
        // same outCubic curve as displayedHeroOpacity() instead of covering the
        // wallpaper until the exit ends.
        const float exitScrim = baseAlpha * (1.f - nxui::Easing::outCubic(raw));
        drawSet(renderer, m_sets[m_current], alpha, scale, dxFrac, dyFrac, exitScrim);
        return;
    }
    const float t = std::clamp(m_fade.value(), 0.f, 1.f);
    const float artworkOpacity = std::clamp(m_artworkOpacity.value(), 0.f, 1.f)
                               * opacity();
    const auto& previous = m_sets[1 - m_current];
    const auto& current = m_sets[m_current];
    // Resolve slide direction. +dx = cursor moved right -> content slides left.
    float slideX = 0.f, slideY = 0.f;
    switch (m_activeSwitchEffect) {
        case 3: slideX = 1.f; break;   // slide left (old out left, new from right)
        case 4: slideY = 1.f; break;   // slide up (old out up, new from bottom)
        case 5: slideX = -1.f; break;  // slide right (old out right, new from left)
        case 6: slideY = -1.f; break;  // slide down (old out down, new from top)
        case 7: {
            if (std::abs(m_switchDirX) >= std::abs(m_switchDirY)) {
                if (m_switchDirX > 0.001f) slideX = 1.f;
                else if (m_switchDirX < -0.001f) slideX = -1.f;
                else slideX = 1.f;
            } else {
                slideY = (m_switchDirY > 0.f) ? 1.f : -1.f;
            }
            break;
        }
        default: break;
    }
    const bool sliding = (slideX != 0.f || slideY != 0.f);
    const float scrimA = std::clamp(displayedHeroOpacity(), 0.f, 1.f) * opacity();
    if (m_showPreviousDuringCrossfade) {
        if (sliding) {
            drawSet(renderer, previous, artworkOpacity, 1.f,
                    -slideX * t, -slideY * t, 0.f);
        } else {
            drawSet(renderer, previous, (1.f - t) * artworkOpacity, 1.f,
                    0.f, 0.f, 0.f);
        }
    }
    float scale = 1.f;
    float dxFrac = 0.f;
    float dyFrac = 0.f;
    float curAlpha = t * artworkOpacity;
    if (sliding) {
        dxFrac = slideX * (1.f - t);
        dyFrac = slideY * (1.f - t);
        curAlpha = artworkOpacity;
    } else if (m_activeSwitchEffect == 1) {
        scale = 1.f + 0.12f * (1.f - t);
    } else if (m_activeSwitchEffect == 8) {
        scale = 0.86f + 0.14f * t;
    } else if (m_activeSwitchEffect == 9) {
        const float e = nxui::Easing::outBack(t);
        scale = 0.72f + 0.28f * e;
        curAlpha = artworkOpacity * std::min(1.f, t * 1.5f);
    }
    drawSet(renderer, current, curAlpha, scale, dxFrac, dyFrac, scrimA);
}
