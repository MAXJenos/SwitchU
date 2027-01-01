#pragma once

#include "core/AppLayoutMode.hpp"
#include "HeroMotion.hpp"
#include "steamgriddb/SteamGridDbManager.hpp"
#include "steamgriddb/BlockCompress.hpp"

#include <nxui/core/Animation.hpp>
#include <nxui/core/ThreadPool.hpp>
#include <nxui/core/Texture.hpp>
#include <nxui/widgets/Widget.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <vector>

class SteamGridDbBackdrop final : public nxui::Widget {
public:
    SteamGridDbBackdrop(nxui::GpuDevice& gpu, nxui::Renderer& renderer,
                        nxui::ThreadPool* threadPool);

    void setEnabled(bool enabled);
    // Fullscreen hero GPU canvas. 0×0 skips hero decode (Off). Otherwise
    // Low 320×180, Medium 640×360, High 1280×720. Changing size drops GPU
    // textures so MemBlocks are not reused at the wrong dimensions.
    void setHeroCanvas(int width, int height);
    // Decode-time blur on the hero canvas only. 0 = off, 1–100 = percent frost.
    void setHeroBlur(int amount);
    // Grid view: opacity of the theme-coloured mask over the hero (0..1).
    void setGridHeroMaskOpacity(float opacity) {
        m_gridHeroMaskOpacity = std::clamp(opacity, 0.f, 1.f);
    }
    // Theme-colour gradient painted over grid heroes for the grid mask; the
    // hero itself is opaque so a custom wallpaper never bleeds through it.
    void setGridHeroMaskColors(nxui::Color top, nxui::Color bottom, bool dark) {
        m_gridMaskTop = switchu::hero::maskColor(top,dark);
        m_gridMaskBottom = switchu::hero::maskColor(bottom,dark);
    }
    // Wide hero ↔ normal hero switch transition:
    // 0 fade, 1 zoom in, 2 instant, 3 slide left, 4 slide up, 5 slide right,
    // 6 slide down, 7 slide following cursor direction, 8 shrink-in, 9 elastic.
    void setHeroSwitchEffect(int effect) {
        m_heroSwitchEffect = std::clamp(effect, 0, 9);
    }
    // Separate effect for same-game hero ↔ wide hero (view) switches.
    void setHeroViewSwitchEffect(int effect) {
        m_heroViewSwitchEffect = std::clamp(effect, 0, 9);
    }
    // Focus movement direction (+x right, +y down) for effect 7.
    void setHeroSwitchDirection(float dx, float dy) {
        m_switchDirX = dx;
        m_switchDirY = dy;
    }
    // Drops every artwork cache (uploaded sets, decoded images and the list of
    // titles known to have none) so the next showTitle() re-reads the card.
    // Needed whenever SteamGridDB settings change what is available.
    void invalidateArtworkCaches();
    // Destroy hero/logo MemBlocks (FT NeedHeadroom). invalidateArtworkCaches
    // alone keeps GPU textures alive for crossfade reuse.
    void releaseGpuArtwork();
    void setLayoutMode(AppLayoutMode mode) { m_layoutMode = mode; }
    // Flip-Grip / Rot90/270: decode heroes onto a tall canvas.
    void setPortraitBackdrop(bool portrait);
    bool portraitBackdrop() const { return m_portraitBackdrop; }
    // True when a hero texture is on-screen at meaningful opacity.
    bool hasDisplayedHero() const;
    // 0..1 opacity of the hero currently covering the wallpaper (used to fade
    // the custom wallpaper out/in naturally as heroes appear/disappear).
    float displayedHeroOpacity() const;
    // Average relative luminance of the current hero [0..1], or <0 if none.
    float displayedHeroLuminance() const;
    // Screen-space band the logo is centred in (single-row mode only).
    void setLogoArea(const nxui::Rect& area) { m_logoArea = area; }
    void setShowLogo(bool show) { m_showLogo = show; }
    struct PreloadTitle {
        std::uint64_t id;
        int columns, rows;
        std::string path; // Resolve lazily, at most one cold lookup per idle tick.
    };
    void setPreloadTitles(std::vector<PreloadTitle> titles);
    // Pace neighbour hero/logo warm so return soft-land does not dump a burst
    // of 3.6MB SD reads the moment defer expires. 0 = as soon as free.
    void setPreloadMinInterval(float seconds);
    void setPreloadPaused(bool paused);
    bool isArtworkBusy() const;
    // True during the spatial hero1 -> short-blank-gap -> hero2 handoff used
    // when crossing a no-hero tile with the cursor-linked slide effects.
    bool revealingWallpaper() const {
        return m_heroExiting || (m_carouselActive && (m_strip.blank || m_strip.joining));
    }
    bool isGapTransitionActive() const { return m_gapTransition || (m_carouselActive && m_strip.joining && !m_strip.reversing && m_strip.start < .999f); }
    // Single-row spatial hero strip: each tile owns one full-screen hero
    // segment and the strip follows the carousel's smooth scroll offset.
    // No-hero tiles are natural blank gaps between hero segments.
    void setHeroCarouselState(bool active, float offset, int focusIndex,
                              std::uint64_t focusHeroTitleId = 0);
    void setHeroCarouselOffset(float offset) {
        if (m_carouselActive) m_carouselOffset = offset;
    }
    bool isHeroCarouselActive() const { return m_carouselActive; }
    // Hero + logo from the same title (normal title focus).
    void showTitle(std::uint64_t titleId, bool forceReload = false);
    // Folder override/fallback: hero from one id, logo from another (0 = none).
    void showArtwork(std::uint64_t heroTitleId, std::uint64_t logoTitleId,
                     bool forceReload = false);
    // Lock entry: remember the hero/target currently requested so the lock
    // screen cannot lose it while HOME layers are hidden under Lock.
    void captureForLock();
    // Lock unlock: snap the captured/pre-lock hero on-screen with no
    // crossfade/exit/enter animation (unlock reveals a settled backdrop).
    void settleForUnlock();
    /// Override which hero file (hero.img / widehero.img) is used for a title.
    void setHeroPathOverride(std::uint64_t titleId, const std::string& path) {
        m_overrideTitleId = titleId;
        m_overrideHeroPath = path;
    }

protected:
    void onUpdate(float dt) override;
    void onRender(nxui::Renderer& renderer) override;

private:
    struct ArtworkSet {
        nxui::Texture hero;
        nxui::Texture logo;
        std::uint64_t titleId = 0; // hero source id (cache / presentation key)
        std::string heroPath;      // actual hero file (hero.img / widehero.img)
        std::uint64_t logoTitleId = 0;
        bool portrait = false; // which Customize Hero slot this texture was baked for
        bool hasHero = false;
        bool hasLogo = false;
        float heroLuminance = -1.f;
        // Tile index this hero is anchored to in the single-row hero strip.
        int carouselSlot = -1000000000;
    };

    struct DecodedImage {
        std::vector<std::uint8_t> rgba;
        int width = 0;
        int height = 0;
    };

    struct DecodedArtwork {
        DecodedImage hero;
        DecodedImage logo;
        steamgriddb::artwork::CompressedImage heroCompressed;
        steamgriddb::artwork::CompressedImage logoCompressed;
        std::uint64_t titleId = 0; // hero source id
        std::string heroPath;
        std::uint64_t logoTitleId = 0;
        std::uint64_t generation = 0;
        long decodeMilliseconds = 0;
        float heroLuminance = -1.f;
        bool portrait = false;
        bool logoOnly = false; // keep on-screen hero; replace logo only
    };

    struct DecodeState {
        DecodedArtwork artwork;
        std::atomic<bool> cancelled{false};
    };

    struct PendingDecode {
        std::shared_ptr<DecodeState> state;
        std::future<void> future;
    };

    static DecodedImage decodeImage(const std::string& path, int outputWidth,
                                    int outputHeight, bool fill,
                                    float focusX = 0.5f, float focusY = 0.5f,
                                    float zoom = 1.f);
    static void blurHero(DecodedImage& image, int amount);
    static float sampleLuminance(const DecodedImage& image);
    static nxui::Rect fillRect(const nxui::Texture& texture, const nxui::Rect& area,
                               float focusX = 0.5f, float focusY = 0.5f);
    static nxui::Rect containRect(const nxui::Texture& texture, const nxui::Rect& area);
    bool useFullHeroOpacity() const;
    void drawSet(nxui::Renderer& renderer, const ArtworkSet& set, float alpha,
                 float scale = 1.f, float dxPixels = 0.f, float dyPixels = 0.f,
                 float scrimAlpha = -1.f) const;
    void drawCarouselSet(nxui::Renderer& renderer, const ArtworkSet& set,
                         float dxPixels, float alpha) const;
    bool carouselHeroOnScreen() const;
    void startPendingDecode(std::uint64_t heroTitleId, std::uint64_t logoTitleId,
                            bool portrait, bool logoOnly = false,
                            const std::string& heroPathOverride = std::string());
    std::string resolvedHeroPath(std::uint64_t titleId) const {
        if (titleId != 0 && titleId == m_overrideTitleId && !m_overrideHeroPath.empty())
            return m_overrideHeroPath;
        return SteamGridDbManager::displayHeroPath(titleId);
    }
    void beginCrossfade(int nextSet, std::uint64_t titleId);
    // Hero -> no-hero/chrome: animate the current hero out (cursor-linked
    // slide / zoom / fade) while the wallpaper fades back in naturally.
    bool startHeroExitAnimation();
    // Focus returned to a hero while its exit animation is still running:
    // continue the transition from the current exit frame along the cursor
    // direction instead of popping the hero back on screen.
    void resumeHeroEnter(int setIndex, std::uint64_t titleId);
    float carouselPosition(const ArtworkSet& set) const;
    bool beginGapTransition(int newSet, std::uint64_t titleId);
    void resolveEffectSlide(int effect, float& slideX, float& slideY) const;
    bool isPreloadTarget(const DecodedArtwork& artwork) const;
    bool hasCachedArtwork(std::uint64_t id, std::uint64_t logoId, bool portrait,
                          const std::string& path) const;
    // Try to apply the new orientation from warm GPU/CPU caches. Returns true
    // when the visible hero already matches (or is uploading) so the caller
    // does not need a forced showTitle reload.
    bool tryApplyOrientationCaches(std::uint64_t titleId);

    nxui::GpuDevice& m_gpu;
    nxui::Renderer& m_renderer;
    nxui::ThreadPool* m_threadPool = nullptr;
    std::array<ArtworkSet, 2> m_sets;
    int m_current = 0;
    bool m_enabled = true;
    std::uint64_t m_requestedTitleId = 0; // hero source
    std::string m_requestedHeroPath;
    std::uint64_t m_overrideTitleId = 0;
    std::string m_overrideHeroPath;
    std::uint64_t m_requestedLogoTitleId = 0;
    std::uint64_t m_requestGeneration = 0;
    std::uint64_t m_appliedGeneration = 0;
    float m_decodeDebounce = 0.f;
    std::optional<PendingDecode> m_pendingDecode;
    std::optional<DecodedArtwork> m_readyArtwork;
    std::vector<PreloadTitle> m_preloadTitles;
    std::vector<std::uint64_t> m_missingArtworkTitleIds;
    std::vector<DecodedArtwork> m_decodedCache;
    int m_uploadStage = 0;
    bool m_waitForGpuBeforeUpload = false;
    // Cruise neighbour warm (~0.9 MiB hero reads). 0 = as soon as free (too
    // aggressive on SD while browsing single-row with heroes).
    float m_preloadMinInterval = 0.06f;
    float m_preloadGapSec = 0.f;
    // The opposite-orientation warm check reads two metadata.json files from
    // SD. Its answer only changes with a new request, so remember it per
    // generation + orientation instead of re-asking every idle frame.
    std::uint64_t m_oppositeWarmCheckedGen = ~std::uint64_t{0};
    bool m_oppositeWarmCheckedPortrait = false;
    bool m_preloadPaused = false;
    AppLayoutMode m_requestedLayout = AppLayoutMode::Grid;
    AppLayoutMode m_layoutMode = AppLayoutMode::Grid;
    bool m_portraitBackdrop = false;
    // Band the logo is centred in while single-row mode is active. The app
    // raises it above the folder title bubble when a folder is open.
    nxui::Rect m_logoArea{370.f, 149.f, 540.f, 150.f};
    bool m_showLogo = true;
    bool m_showPreviousDuringCrossfade = false;
    // True once focus moved to a selection without artwork (or cleared): the
    // GPU set still holding the last hero is stale and must not be used as
    // the outgoing frame of the next transition.
    bool m_currentDisplayedStale = false;
    bool m_heroExiting = false;
    switchu::hero::Strip m_strip;
    float m_exitAlpha = 1.f;
    // Fast navigation shortens the gap between two pictures.
    float m_clock = 0.f;
    float m_lastRequestClock = 0.f;
    bool m_hadRequestClock = false;
    float m_requestSpeed01 = 0.f;
    // Spatial strip handoff across a no-hero tile (slide effects only):
    // old hero and new hero move together with a speed-scaled blank gap.
    bool m_gapTransition = false;
    int m_gapOldSet = 0;
    int m_gapNewSet = 1;
    float m_gapStartU = 0.f;
    float m_gapEndU = 1.f;
    float m_gapElapsed = 0.f;
    float m_gapTotalDur = 0.5f;
    float m_gapWidth = 0.1f;
    float m_gapSlideX = 0.f;
    float m_gapSlideY = 0.f;
    // Single-row cursor-linked hero strip state.
    bool m_carouselActive = false;
    float m_carouselOffset = 0.f;
    int m_carouselFocusIndex = -1;
    float m_heroExitT = 0.f;
    float m_heroExitDur = 0.85f;
    int m_heroExitEffect = 0;
    float m_heroExitSlideX = 0.f;
    float m_heroExitSlideY = 0.f;
    // After Flip-Grip / canvas aspect change: keep the last hero on screen
    // until the new-size decode uploads (avoids a theme-background hole).
    bool m_holdDisplayedHero = false;
    int m_heroW = 640;
    int m_heroH = 360;
    int m_heroBlur = 0;
    float m_gridHeroMaskOpacity = 0.60f;
    nxui::Color m_gridMaskTop{0.f, 0.f, 0.f, 1.f};
    nxui::Color m_gridMaskBottom{0.f, 0.f, 0.f, 1.f};
    int m_heroSwitchEffect = 0;
    int m_heroViewSwitchEffect = 0;
    int m_activeSwitchEffect = 0;
    float m_slideX = 0.f, m_slideY = 0.f;
    float m_switchDirX = 0.f;
    float m_switchDirY = 0.f;
    bool m_lockCaptured = false;
    std::uint64_t m_lockTitleId = 0;
    std::uint64_t m_lockLogoTitleId = 0;
    std::string m_lockHeroPath;
    bool m_snapNextCrossfade = false;
    // Alternate hero variant (widehero ↔ hero) prefetched once per request so
    // the first switch while the cursor stays on the same game is instant.
    std::uint64_t m_altHeroWarmCheckedGen = ~std::uint64_t{0};
    std::string m_altHeroWarmCheckedPath;
    nxui::AnimatedFloat m_fade{1.f};
    nxui::AnimatedFloat m_artworkOpacity{1.f};
    // Room for opposite-orientation warm of the focused title + a neighbour.
    // Decoded hero+logo RAM cache. Each entry is ~1.2 MiB and the menu heap is
    // ~300 MiB, so keeping the focused title's neighbours decoded makes fast
    // swiping instant instead of re-reading the SD raw cache (20 ms) + decode
    // (35 ms) on every focus change.
    static constexpr std::size_t kDecodedCacheLimit = 10;
    // Hard byte budget for decoded hero+logo RGBA buffers. At high hero
    // quality (1280x720 = ~3.8 MiB/entry) this trims the cache to ~6 entries
    // instead of letting 10 full-size buffers pin ~40 MiB.
    static constexpr std::size_t kDecodedCacheByteLimit = 24ull * 1024ull * 1024ull;
    static constexpr std::size_t kMissingCacheLimit = 64;
    std::size_t effectiveDecodedCacheLimit() const;
    void trimDecodedCache();
};
