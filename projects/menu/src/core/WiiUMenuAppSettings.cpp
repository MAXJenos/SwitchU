#include "WiiUMenuApp.hpp"
#include "usb/Mtp.hpp"
#include "net/RemoteServer.hpp"
#include "icons/IconPackInstaller.hpp"
#include "icons/IconPackManager.hpp"
#include "themeshop/InstallStamp.hpp"
#include "themeshop/ThemePackageInstaller.hpp"
#include "themeshop/ThemeHttp.hpp"
#include "themeshop/ThemeCustomize.hpp"
#include "widgets/LockClockFonts.hpp"
#include "widgets/AdaptiveIconLoad.hpp"
#include "widgets/GlossyIcon.hpp"
#include "DebugLog.hpp"
#include "steamgriddb/ArtworkCompose.hpp"
#include "PerfProbe.hpp"
#include "steamgriddb/ArtworkCache.hpp"
#include "steamgriddb/FaceUpload.hpp"
#ifdef SWITCHU_MENU
#include "smi_commands.hpp"
#endif

#include <nxui/core/I18n.hpp>
#include <nxui/core/SharedFonts.hpp>
#include <switchu/control_cache.hpp>

#include <algorithm>
#include <cctype>
#include <vector>
#include <chrono>
#include <mutex>
#include <optional>
#include <cmath>
#include <filesystem>
#include <fmt/format.h>
#include <fstream>
#include <nlohmann/json.hpp>
#include <initializer_list>
#include <system_error>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <cmath>

// Defined in WiiUMenuApp.cpp (shared theme-sound helpers).
std::string resolveThemeSoundBase(const std::string& installPath);
size_t appendMp3TracksFromDir(AudioManager& audio,
                              const std::string& musicDir,
                              const std::string& albumFolder);

namespace {

void invalidateThemeShopScanCache();

// The visible catalog can be incomplete during a refresh or on large libraries.
// Never infer a deletion from a partial or failed OS listing.
int clearOrphanArtwork(std::vector<std::uint64_t> keep, std::uint64_t removedId) {
    constexpr s32 chunkSize = 30;
    switchu::ns::ExtApplicationRecord records[chunkSize]{};
    for (s32 offset = 0; ; ) {
        s32 count = 0;
        const Result rc = nsListApplicationRecord(
            reinterpret_cast<NsApplicationRecord*>(records), chunkSize, offset, &count);
        if (R_FAILED(rc) || count < 0 || count > chunkSize) {
            DebugLog::log("[artwork] skip orphan scan, NS listing failed rc=0x%X", rc);
            if (removedId != 0)
                SteamGridDbManager::clearArtwork(removedId, SteamGridDbManager::ArtworkKind::None);
            return 0;
        }
        for (s32 i = 0; i < count; ++i) {
            if (records[i].id != 0 && records[i].id != removedId)
                keep.push_back(records[i].id);
        }
        if (count < chunkSize) break;
        offset += count;
    }
    return SteamGridDbManager::clearUnusedArtwork(keep);
}

bool removeDirectoryRecursive(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    return !ec;
}

bool pathExists(const std::string& path) {
    if (path.empty())
        return false;

    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

std::string joinPath(const std::string& base, const std::string& name) {
    if (base.empty())
        return name;
    if (name.empty())
        return base;
    if (base.back() == '/')
        return base + name;
    return base + "/" + name;
}

std::string trFormat(const char* key, const char* fallback,
                     std::initializer_list<std::pair<std::string, std::string>> args) {
    std::string text = nxui::I18n::instance().tr(key, fallback);
    for (const auto& [token, value] : args) {
        const auto pos = text.find(token);
        if (pos != std::string::npos)
            text.replace(pos, token.size(), value);
    }
    return text;
}

std::string themeFolderFromInstallPath(const std::string& installPath) {
    if (installPath.empty())
        return {};
    const auto pos = installPath.find_last_of("/\\");
    return (pos == std::string::npos) ? installPath : installPath.substr(pos + 1);
}

std::string themeFolderFromPreset(const ThemePreset& preset) {
    std::string folder = themeFolderFromInstallPath(preset.installPath);
    if (!folder.empty())
        return folder;
    std::string id = preset.id.empty() ? preset.name : preset.id;
    if (id.rfind("package:", 0) == 0)
        id = id.substr(8);
    return id;
}

std::string resolvedThemeIconPackId(const ThemePreset& preset, const std::string& themeFolder) {
    if (!preset.icons.packId.empty())
        return preset.icons.packId;
    return themeFolder;
}

bool writeIconPackManifest(const std::string& destDir,
                           const std::string& packId,
                           const std::string& name,
                           const std::string& author) {
    if (destDir.empty() || packId.empty())
        return false;
    nlohmann::json root = {
        {"id", packId},
        {"name", name.empty() ? packId : name},
        {"author", author.empty()
            ? nxui::I18n::instance().tr("settings.tabs.theme", "Theme")
            : author},
        {"version", "1.0.0"},
    };
    std::error_code ec;
    std::filesystem::create_directories(destDir, ec);
    std::ofstream out(joinPath(destDir, "pack.json"), std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out << root.dump(2) << '\n';
    return static_cast<bool>(out);
}

bool isAbsoluteThemePath(const std::string& path) {
    return (!path.empty() && path.front() == '/') || (path.find(":/") != std::string::npos);
}

std::string trimSlashes(std::string path) {
    while (!path.empty() && path.front() == '/')
        path.erase(path.begin());
    while (!path.empty() && path.back() == '/')
        path.pop_back();
    return path;
}

bool readJsonString(const nlohmann::json& obj, const char* key, std::string& out) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_string())
        return false;
    out = it->get<std::string>();
    return !out.empty();
}

std::string installedThemePreviewPath(const ThemePreset& preset) {
    if (preset.installPath.empty())
        return {};

    auto resolveLocal = [&](const std::string& raw) -> std::string {
        if (raw.empty() || raw.rfind("http://", 0) == 0 || raw.rfind("https://", 0) == 0)
            return {};
        std::string path = isAbsoluteThemePath(raw) ? raw : joinPath(preset.installPath, trimSlashes(raw));
        return pathExists(path) ? path : std::string();
    };

    nlohmann::json manifest;
    std::ifstream input(joinPath(preset.installPath, "theme.json"));
    if (input) {
        try {
            input >> manifest;
        } catch (...) {
            manifest = nlohmann::json{};
        }
    }

    if (manifest.is_object()) {
        std::string raw;
        if ((readJsonString(manifest, "cover", raw)
             || readJsonString(manifest, "screenshot", raw)
             || readJsonString(manifest, "thumbnail", raw))) {
            std::string path = resolveLocal(raw);
            if (!path.empty())
                return path;
        }

        auto previewIt = manifest.find("preview");
        if (previewIt != manifest.end() && previewIt->is_object()) {
            raw.clear();
            if ((readJsonString(*previewIt, "cover", raw)
                 || readJsonString(*previewIt, "screenshot", raw)
                 || readJsonString(*previewIt, "thumbnail", raw))) {
                std::string path = resolveLocal(raw);
                if (!path.empty())
                    return path;
            }

            auto screenshotsIt = previewIt->find("screenshots");
            if (screenshotsIt != previewIt->end() && screenshotsIt->is_array()) {
                for (const auto& value : *screenshotsIt) {
                    if (!value.is_string())
                        continue;
                    std::string path = resolveLocal(value.get<std::string>());
                    if (!path.empty())
                        return path;
                }
            }
        }

        auto screenshotsIt = manifest.find("screenshots");
        if (screenshotsIt != manifest.end() && screenshotsIt->is_array()) {
            for (const auto& value : *screenshotsIt) {
                if (!value.is_string())
                    continue;
                std::string path = resolveLocal(value.get<std::string>());
                if (!path.empty())
                    return path;
            }
        }
    }

    static constexpr const char* kFallbacks[] = {
        "media/screenshots/00.png",
        "media/screenshots/cover.png",
        "preview/cover.png",
        "preview/screenshot.png",
        "preview/cover.jpg",
        "preview/screenshot.jpg",
        "screenshots/cover.png",
        "screenshots/screenshot.png",
        "cover.png",
        "screenshot.png",
    };
    for (const char* fallback : kFallbacks) {
        std::string path = joinPath(preset.installPath, fallback);
        if (pathExists(path))
            return path;
    }

    return {};
}

const char* safeLogPath(const std::string& path) {
    return path.empty() ? "<empty>" : path.c_str();
}

const char* themeSourceName(ThemePresetSource source) {
    switch (source) {
        case ThemePresetSource::BuiltIn: return "builtin";
        case ThemePresetSource::UserPreset: return "user";
        case ThemePresetSource::InstalledPackage: return "package";
        default: return "unknown";
    }
}

WaraWaraBackground::Layout toBackgroundLayout(ThemeBackgroundLayout layout) {
    switch (layout) {
        case ThemeBackgroundLayout::Grid:
            return WaraWaraBackground::Layout::Grid;
        case ThemeBackgroundLayout::Floating:
        default:
            return WaraWaraBackground::Layout::Floating;
    }
}

WaraWaraBackground::ShapeSet toBackgroundShapeSet(ThemeBackgroundShapeSet shapeSet) {
    switch (shapeSet) {
        case ThemeBackgroundShapeSet::Circle:
            return WaraWaraBackground::ShapeSet::Circle;
        case ThemeBackgroundShapeSet::Triangle:
            return WaraWaraBackground::ShapeSet::Triangle;
        case ThemeBackgroundShapeSet::Square:
            return WaraWaraBackground::ShapeSet::Square;
        case ThemeBackgroundShapeSet::Diamond:
            return WaraWaraBackground::ShapeSet::Diamond;
        case ThemeBackgroundShapeSet::Hexagon:
            return WaraWaraBackground::ShapeSet::Hexagon;
        case ThemeBackgroundShapeSet::Mixed:
        default:
            return WaraWaraBackground::ShapeSet::Mixed;
    }
}

WaraWaraBackground::Symmetry toBackgroundSymmetry(ThemeBackgroundSymmetry symmetry) {
    switch (symmetry) {
        case ThemeBackgroundSymmetry::MirrorX:
            return WaraWaraBackground::Symmetry::MirrorHorizontal;
        case ThemeBackgroundSymmetry::MirrorY:
            return WaraWaraBackground::Symmetry::MirrorVertical;
        case ThemeBackgroundSymmetry::Quad:
            return WaraWaraBackground::Symmetry::Quad;
        case ThemeBackgroundSymmetry::None:
        default:
            return WaraWaraBackground::Symmetry::None;
    }
}

std::string sourceLabel(ThemePresetSource source) {
    auto& i18n = nxui::I18n::instance();
    switch (source) {
        case ThemePresetSource::BuiltIn:
            return i18n.tr("themeshop.source.builtin", "Built-in");
        case ThemePresetSource::UserPreset:
            return i18n.tr("themeshop.source.custom", "Custom");
        case ThemePresetSource::InstalledPackage:
            return i18n.tr("themeshop.source.community", "Community");
    }

    return i18n.tr("themeshop.source.unknown", "Unknown");
}

std::string defaultThemeRef() {
    return "builtin:Default Light";
}

} // namespace

void WiiUMenuApp::createSettings() {
    if (m_settings) return;

    m_settings = std::make_shared<SettingsScreen>();
    if (m_overlayLayer) {
        m_overlayLayer->addChild(m_settings);
    }
    m_settings->setFont(&m_fontNormal);
    m_settings->setSmallFont(&m_fontSmall);
    m_settings->setIconFont(&m_fontMaterial);
    m_settings->setTheme(&m_theme);
    m_settings->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_settings->setInstantCursorMotion(m_config.cursorMotionMode == 1);
    m_settings->setWireframeState(m_showWireframe);
    m_settings->setHomeOrientationState(m_config.homeOrientation,
                                        m_config.homeOrientationButton,
                                        m_config.homeOrientationCycle,
                                        m_config.separatePortraitLayout);
    m_settings->setGridLayoutState(m_config.gridColumns, m_config.gridRows);
    m_settings->setUiLanguageOverride(m_config.uiLanguageOverride);
    m_settings->setClockUse12HourState(m_config.clockUse12Hour);
    m_settings->setFastCloseSoftwareState(m_config.fastCloseSoftware);
    m_settings->setWebClockSyncState(m_config.webClockSyncEnabled);
    m_settings->setCheckForUpdatesState(m_config.checkForUpdatesEnabled,
                                        m_config.dismissedUpdateVersion);
    m_settings->setAccessibilityEnabledState(m_config.accessibilityEnabled);
    m_settings->setAccessibilitySpeechState(m_config.accessibilitySpeakHints,
                                            m_config.accessibilitySpeakContextEveryFocus,
                                            m_config.accessibilitySpeakPosition,
                                            m_config.accessibilitySpeechRate);
    m_settings->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                  m_config.accessibilitySpeakPosition);
    m_settings->setSteamGridDbState(m_config.steamGridDbEnabled,
                                    !m_config.steamGridDbApiKey.empty(),
                                    m_config.steamGridDbShowInGrid,
                                    m_config.steamGridDbShowInDynamicLine,
                                    m_config.steamGridDbShowInFolders,
                                    m_config.steamGridDbShowPosterInDynamicLine,
                                    m_config.steamGridDbShowLogoInDynamicLine,
                                    m_config.steamGridDbHeroQuality,
                                    m_config.steamGridDbHeroBlur,
                                    m_config.steamGridDbScanHeroes,
                                    m_config.steamGridDbScanLogos,
                                    m_config.steamGridDbScanPosters,
                                    m_config.steamGridDbScanGridWide);
    m_settings->setHeroBlurPreviewState(m_config.heroBlurPreview);
    m_settings->setHeroGridMaskState(m_config.steamGridDbHeroGridMask);
    m_settings->setHeroSwitchEffectState(m_config.heroSwitchEffect);
    m_settings->setHeroViewSwitchEffectState(m_config.heroViewSwitchEffect);

    m_settings->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_settings->onActivateSfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_settings->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_settings->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_settings->onAccessibilityStructuredAnnouncement([this](const std::string& context,
                                                             const std::string& position,
                                                             const std::string& summary,
                                                             bool forceRepeat,
                                                             bool forceContext) {
        m_accessibility.announceStructuredFocus(context, position, summary, forceRepeat, forceContext);
    });
    m_settings->onToggleSfx([this](bool on) {
        m_audio.playSfx(on ? Sfx::ThemeToggle : Sfx::ToggleOff);
    });
    m_settings->onSliderSfx([this](bool up) {
        m_audio.playSfx(up ? Sfx::SliderUp : Sfx::SliderDown);
    });
    m_settings->onWireframeChange([this](bool enabled) {
        m_showWireframe = enabled;
        app().renderer().setBoxWireframeEnabled(enabled);
    });
    m_settings->onHomeOrientationChange([this](HomeOrientation orientation) {
        m_config.homeOrientation = orientation;
        applyHomeOrientationState(true);
        if (m_settings) {
            m_settings->setHomeOrientationState(m_config.homeOrientation,
                                                m_config.homeOrientationButton,
                                                m_config.homeOrientationCycle,
                                                m_config.separatePortraitLayout);
            // Rebuild chrome for the new canvas; stash/restore keeps Display
            // focus + scroll (cancels if the user leaves that tab early).
            if (m_settings->isActive())
                m_settingsNeedRefresh = true;
        }
    });
    m_settings->onHomeOrientationButtonChange([this](bool enabled) {
        m_config.homeOrientationButton = enabled;
        applyHomeOrientationState(true);
        if (m_settings) {
            m_settings->setHomeOrientationState(m_config.homeOrientation,
                                                m_config.homeOrientationButton,
                                                m_config.homeOrientationCycle,
                                                m_config.separatePortraitLayout);
        }
    });
    m_settings->onHomeOrientationCycleChange([this](std::uint8_t mask) {
        m_config.homeOrientationCycle = mask;
        applyHomeOrientationState(true);
        if (m_settings) {
            m_settings->setHomeOrientationState(m_config.homeOrientation,
                                                m_config.homeOrientationButton,
                                                m_config.homeOrientationCycle,
                                                m_config.separatePortraitLayout);
        }
    });
    m_settings->onSeparatePortraitLayoutChange([this](bool enabled) {
        setSeparatePortraitLayout(enabled);
        if (m_settings) {
            m_settings->setHomeOrientationState(m_config.homeOrientation,
                                                m_config.homeOrientationButton,
                                                m_config.homeOrientationCycle,
                                                m_config.separatePortraitLayout);
        }
    });
    m_settings->onGridColumnsChange([this](int cols) {
        cols = std::clamp(cols, 1, 8);
        if (m_config.gridColumns == cols)
            return;
        m_config.gridColumns = cols;
        reflowHomeGrid();
    });
    m_settings->onGridRowsChange([this](int rows) {
        rows = std::clamp(rows, 1, 5);
        if (m_config.gridRows == rows)
            return;
        m_config.gridRows = rows;
        reflowHomeGrid();
    });
    m_settings->onUiLanguageChange([this](const std::string& tag) {
        m_config.uiLanguageOverride = tag;
        if (m_settings) m_settings->setUiLanguageOverride(tag);
        applyUiLanguage();
        app().gpu().waitIdle();
        m_fontNormal.clearCache();
        m_fontSmall.clearCache();
#ifdef NXUI_BACKEND_DEKO3D
        app().renderer().reclaimReleasedTextureSlotsAfterIdle();
#endif
        m_settingsNeedRefresh = true;
    });
    m_settings->onClockUse12HourChange([this](bool enabled) {
        if (m_config.clockUse12Hour == enabled)
            return;
        m_config.clockUse12Hour = enabled;
        if (m_clock)
            m_clock->setUse12HourClock(enabled);
    });
    m_settings->onFastCloseSoftwareChange([this](bool enabled) {
        if (m_config.fastCloseSoftware == enabled)
            return;
        m_config.fastCloseSoftware = enabled;
        m_config.save();
    });
    m_settings->onWebClockSyncChange([this](bool enabled) {
        if (m_config.webClockSyncEnabled == enabled)
            return;
        m_config.webClockSyncEnabled = enabled;
    });
    m_settings->onCheckForUpdatesChange([this](bool enabled) {
        if (m_config.checkForUpdatesEnabled == enabled)
            return;
        m_config.checkForUpdatesEnabled = enabled;
        m_config.save();
    });
    m_settings->onDismissUpdateVersion([this](const std::string& version) {
        if (m_config.dismissedUpdateVersion == version)
            return;
        m_config.dismissedUpdateVersion = version;
        m_config.save();
    });
    m_settings->onOpenSwitchUManager([this]() {
        if (m_settings && m_settings->isActive())
            m_settings->hide();
        m_launcher.launchSwitchUManager();
    });
    m_settings->onExternalToast([this](const std::string& msg, float) {
        if (!m_dialog || msg.empty())
            return;
        auto& i18n = nxui::I18n::instance();
        m_dialogReturnFocus = focusManager().current();
        m_dialog->show(
            i18n.tr("settings.system.web_time",
                    "Synchronize Clock via Public Servers"),
            msg,
            {
                { i18n.tr("button.ok", "OK"), []() {} }
            });
        focusManager().setFocus(m_dialog.get());
    });
    m_settings->onClockSyncBootRetry([this](const std::string& error) {
        constexpr int kMaxBootClockSyncFailures = 12;
        m_webClockBootSyncStarted = false;
        ++m_webClockBootSyncFailures;
        DebugLog::log("[boot] public web clock sync retry %d/%d: %s",
                      m_webClockBootSyncFailures,
                      kMaxBootClockSyncFailures,
                      error.c_str());
        if (m_webClockBootSyncFailures >= kMaxBootClockSyncFailures) {
            m_webClockBootSyncStarted = true;
            if (!m_settings)
                return;
            auto& i18n = nxui::I18n::instance();
            const std::string prefix = i18n.tr(
                "settings.system.web_time_failed",
                "Could not sync clock from the web.");
            const std::string msg = error.empty() ? prefix : prefix + " " + error;
            if (m_dialog) {
                m_dialogReturnFocus = focusManager().current();
                m_dialog->show(
                    i18n.tr("settings.system.web_time",
                            "Synchronize Clock via Public Servers"),
                    msg,
                    {{ i18n.tr("button.ok", "OK"), []() {} }});
                focusManager().setFocus(m_dialog.get());
            } else {
                m_settings->requestToast(msg, 3.5f);
            }
            return;
        }
        m_webClockBootSyncDelayFrames = 120;
    });
    m_settings->onTextEntryRequest(
        [this](const std::string& title, const std::string& guide,
               const std::string& initial, int maxLength,
               TabbedOverlayScreen::TextEntryAcceptCb onAccept) {
            requestTextEntry(title, guide, initial, maxLength, false,
                             std::move(onAccept));
        });
    m_settings->onAccessibilityEnabledChange([this](bool enabled) {
        if (m_config.accessibilityEnabled == enabled)
            return;
        m_config.accessibilityEnabled = enabled;
        if (m_settings)
            m_settings->setAccessibilityVoiceEnabled(enabled);
        if (m_themeShop)
            m_themeShop->setAccessibilityVoiceEnabled(enabled);
        if (m_gameOptions)
            m_gameOptions->setAccessibilityVoiceEnabled(enabled);
        if (m_folderOptions)
            m_folderOptions->setAccessibilityVoiceEnabled(enabled);
        if (enabled) {
            m_accessibility.setEnabled(true);
            // Startup skips espeak init when voice guidance is off, so bring it
            // up on first enable.
            if (!m_accessibilityReady)
                m_accessibilityReady = m_accessibility.initializeConfigured(
                    SD_ASSETS, nxui::I18n::instance().activeLanguageTag(),
                    m_config.accessibilitySpeechRate);
            m_accessibility.announce(nxui::I18n::instance().tr(
                "accessibility.speech.enabled",
                "Voice guidance enabled."));
        } else {
            m_accessibility.announceAndDisable(nxui::I18n::instance().tr(
                "accessibility.speech.disabled",
                "Voice guidance disabled."));
        }
    });
    m_settings->onAccessibilitySpeakHintsChange([this](bool enabled) {
        m_config.accessibilitySpeakHints = enabled;
        m_accessibility.setSpeakHints(enabled);
        if (m_settings)
            m_settings->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                          m_config.accessibilitySpeakPosition);
        if (m_themeShop)
            m_themeShop->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                           m_config.accessibilitySpeakPosition);
        if (m_gameOptions)
            m_gameOptions->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                              m_config.accessibilitySpeakPosition);
        if (m_folderOptions)
            m_folderOptions->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                                m_config.accessibilitySpeakPosition);
        if (m_dialog)
            m_dialog->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                        m_config.accessibilitySpeakPosition);
        if (m_userSelect)
            m_userSelect->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                            m_config.accessibilitySpeakPosition);
    });
    m_settings->onAccessibilitySpeakContextEveryFocusChange([this](bool enabled) {
        m_config.accessibilitySpeakContextEveryFocus = enabled;
        m_accessibility.setSpeakContextEveryFocus(enabled);
    });
    m_settings->onAccessibilitySpeakPositionChange([this](bool enabled) {
        m_config.accessibilitySpeakPosition = enabled;
        if (m_settings)
            m_settings->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                          m_config.accessibilitySpeakPosition);
        if (m_themeShop)
            m_themeShop->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                           m_config.accessibilitySpeakPosition);
        if (m_gameOptions)
            m_gameOptions->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                              m_config.accessibilitySpeakPosition);
        if (m_folderOptions)
            m_folderOptions->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                                m_config.accessibilitySpeakPosition);
        if (m_dialog)
            m_dialog->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                        m_config.accessibilitySpeakPosition);
        if (m_userSelect)
            m_userSelect->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                            m_config.accessibilitySpeakPosition);
    });
    m_settings->onAccessibilitySpeechRateChange([this](int rate) {
        m_config.accessibilitySpeechRate = std::clamp(rate, 120, 320);
        m_accessibility.setSpeechRate(m_config.accessibilitySpeechRate);
    });
    m_settings->onNetConnect([this]() {
        m_pendingNetConnect = true;
        m_settings->hide();
        m_navigator.resetToHome();
    });
#ifdef SWITCHU_MENU
    m_settings->onEditGameArtwork([this]() { openConnectPcDialog(); });
#endif
    m_settings->onSteamGridDbEnabledChange([this](bool enabled) {
        m_config.steamGridDbEnabled = enabled;
        if (m_steamGridDbBackdrop) {
            m_steamGridDbBackdrop->invalidateArtworkCaches();
            m_steamGridDbBackdrop->setEnabled(enabled && steamGridDbArtworkAllowedHere());
            if (enabled) showFocusedSteamGridDbArtwork(true);
            else m_steamGridDbBackdrop->showTitle(0, true);
        }
        syncSteamGridDbLogoArea();
        syncSingleRowPosterPresentation(true);
    });
    m_settings->onSteamGridDbViewFlagsChange([this](bool grid, bool line, bool folders) {
        m_config.steamGridDbShowInGrid = grid;
        m_config.steamGridDbShowInDynamicLine = line;
        m_config.steamGridDbShowInFolders = folders;
        m_config.save();
        if (m_steamGridDbBackdrop) {
            // The focused title may already have been classified as "no
            // artwork" or kept a stale set from before the toggle; drop both so
            // the hero comes back instead of staying blank.
            m_steamGridDbBackdrop->invalidateArtworkCaches();
            m_steamGridDbBackdrop->setEnabled(m_config.steamGridDbEnabled
                                              && steamGridDbArtworkAllowedHere());
        }
        showFocusedSteamGridDbArtwork(true);
    });
    m_settings->onSteamGridDbPosterInLineChange([this](bool enabled) {
        m_config.steamGridDbShowPosterInDynamicLine = enabled;
        m_config.save();
        syncSingleRowPosterPresentation(true);
    });
    m_settings->onSteamGridDbLogoInLineChange([this](bool enabled) {
        m_config.steamGridDbShowLogoInDynamicLine = enabled;
        m_config.save();
        syncSteamGridDbLogoArea();
    });
    m_settings->onSteamGridDbHeroQualityChange([this](int quality) {
        m_config.steamGridDbHeroQuality = std::clamp(quality, 0, 3);
        m_config.save();
        applySteamGridDbHeroPresentation();
        if (m_steamGridDbBackdrop) {
            m_steamGridDbBackdrop->releaseGpuArtwork();
            m_steamGridDbBackdrop->setEnabled(m_config.steamGridDbEnabled
                                              && steamGridDbArtworkAllowedHere());
        }
        showFocusedSteamGridDbArtwork(true);
    });
    m_settings->onSteamGridDbHeroBlurChange([this](int amount) {
        m_config.steamGridDbHeroBlur = std::clamp(amount, 0, 100);
        m_config.save();
        applySteamGridDbHeroPresentation();
        if (m_steamGridDbBackdrop) {
            m_steamGridDbBackdrop->invalidateArtworkCaches();
            m_steamGridDbBackdrop->setEnabled(m_config.steamGridDbEnabled
                                              && steamGridDbArtworkAllowedHere());
        }
        showFocusedSteamGridDbArtwork(true);
    });
    m_settings->onSteamGridDbHeroGridMaskChange([this](int percent) {
        m_config.steamGridDbHeroGridMask = std::clamp(percent, 0, 100);
        m_config.save();
        applySteamGridDbHeroPresentation();
    });
    m_settings->onSteamGridDbHeroSwitchEffectChange([this](int effect) {
        m_config.heroSwitchEffect = std::clamp(effect, 0, 9);
        m_config.save();
        applySteamGridDbHeroPresentation();
    });
    m_settings->onSteamGridDbHeroViewSwitchEffectChange([this](int effect) {
        m_config.heroViewSwitchEffect = std::clamp(effect, 0, 9);
        m_config.save();
        applySteamGridDbHeroPresentation();
    });
    m_settings->onSteamGridDbHeroBlurPreviewChange([this](bool enabled) {
        if (m_config.heroBlurPreview == enabled)
            return;
        m_config.heroBlurPreview = enabled;
        m_config.save();
    });
    m_settings->onSteamGridDbApiKeyRequest([this]() {
        editSteamGridDbApiKey();
    });
    m_settings->onSteamGridDbScrapeRequest([this]() {
        startSteamGridDbScrape();
    });
    m_settings->onSteamGridDbScanKindsChange([this](bool heroes, bool logos,
                                                    bool posters, bool gridWide) {
        m_config.steamGridDbScanHeroes = heroes;
        m_config.steamGridDbScanLogos = logos;
        m_config.steamGridDbScanPosters = posters;
        m_config.steamGridDbScanGridWide = gridWide;
        m_config.save();
    });
    m_settings->onSteamGridDbClearDecodeCaches([this]() {
        confirmSteamGridDbClearDecodeCaches();
    });
    m_settings->onSteamGridDbClearUnused([this]() {
        confirmSteamGridDbClearUnused();
    });
    m_settings->onSteamGridDbClearAll([this]() {
        confirmSteamGridDbClearAll();
    });
    m_settings->onControllerPairing([this]() {
        if (m_settings) m_settings->hide();
        m_navigator.resetToHome();
        scheduleLeaveCapture([this]() { m_launcher.launchControllerPairing(); });
    });
    m_settings->onControllerRemapping([this]() {
        if (m_settings) m_settings->hide();
        m_navigator.resetToHome();
        scheduleLeaveCapture([this]() { m_launcher.launchControllerRemapping(); });
    });
    m_settings->onNativeSettings([this]() {
        if (m_settings) m_settings->hide();
        m_navigator.resetToHome();
        scheduleLeaveCapture([this]() { m_launcher.launchNativeSettings(); });
    });
    m_settings->onControllerTest([this]() {
        if (!m_controllerTest) return;
        m_navigator.navigate(switchu::navigation::Route::ControllerTest);
        m_controllerTest->show();
        focusManager().setFocus(m_controllerTest.get());
        m_audio.playSfx(Sfx::ModalShow);
    });
    m_settings->onSoftwareDelete([this](uint64_t titleId, const std::string& title) {
        startSoftwareDeletion(titleId, title, false);
    });
    m_settings->onSleepRequest([this]() {
        if (m_settings) m_settings->hide();
        m_launcher.enterSleep();
    });
    m_settings->onShutdownRequest([this]() {
        if (m_settings) m_settings->hide();
        m_launcher.shutdown();
    });
    m_settings->onRebootRequest([this]() {
        if (m_settings) m_settings->hide();
        m_launcher.reboot();
    });
    m_settings->onDialogRequest([this](const std::string& title,
                                       const std::string& msg,
                                       std::vector<SettingsScreen::DialogButtonDef> buttons) {
        if (!m_dialog) return;
        std::vector<OverlayDialog::ButtonDef> dlgButtons;
        bool preserveReturnFocus = (m_dialog && m_dialog->isActive() && focusManager().current() == m_dialog.get() && m_dialogReturnFocus != nullptr);
        for (size_t i = 0; i < buttons.size(); ++i) {
            auto cb = buttons[i].onPress;
            bool isLast = (i == buttons.size() - 1);
            if (buttons.size() == 1) {
                dlgButtons.push_back({buttons[i].label, [this, cb]() {
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    m_dialog->hide();
                    if (cb) cb();
                }, true});
            } else if (isLast) {
                dlgButtons.push_back({buttons[i].label, [cb]() { if (cb) cb(); }, true});
            } else {
                dlgButtons.push_back({buttons[i].label, [this, cb]() {
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    m_dialog->hide();
                    if (cb) cb();
                }, true});
            }
        }
        if (!preserveReturnFocus)
            m_dialogReturnFocus = focusManager().current();
        m_dialog->show(title, msg, std::move(dlgButtons));
        focusManager().setFocus(m_dialog.get());
    });
    m_settings->onDateTimeEditorRequest(
        [this](const TabbedOverlayScreen::DateTimeEditorValue& initial,
               TabbedOverlayScreen::DateTimeCommitCb onCommit) {
            if (!m_dialog) return;
            m_dialogReturnFocus = m_settings.get();
            OverlayDialog::DateTimeValue dialogValue;
            dialogValue.year = initial.year;
            dialogValue.month = initial.month;
            dialogValue.day = initial.day;
            dialogValue.hour = initial.hour;
            dialogValue.minute = initial.minute;
            m_dialog->showDateTimeEditor(
                dialogValue,
                [this, onCommit = std::move(onCommit)](
                    const OverlayDialog::DateTimeValue& value) mutable {
                    TabbedOverlayScreen::DateTimeEditorValue committed;
                    committed.year = value.year;
                    committed.month = value.month;
                    committed.day = value.day;
                    committed.hour = value.hour;
                    committed.minute = value.minute;
                    const bool saved = !onCommit || onCommit(committed);
                    if (saved)
                        m_clockService.invalidate();
                    return saved;
                });
            focusManager().setFocus(m_dialog.get());
        });
    m_settings->onTimezonePickerRequest(
        [this](const std::vector<std::string>& zones, int selectedIndex,
               TabbedOverlayScreen::TimezoneSelectCb onSelect,
               TabbedOverlayScreen::TimezoneSearchCb onSearch) {
            if (!m_dialog) return;
            m_dialogReturnFocus = m_settings.get();
            m_dialog->showTimezonePicker(
                zones,
                selectedIndex,
                [this, onSelect = std::move(onSelect)](const std::string& zone) mutable {
                    if (onSelect) onSelect(zone);
                    m_clockService.invalidate();
                },
                [this, onSearch = std::move(onSearch)]() mutable {
                    if (onSearch) onSearch();
                });
            focusManager().setFocus(m_dialog.get());
        });
    m_settings->onTabRemember([this](int tab) {
        if (!m_config.rememberMenuPosition)
            return;
        if (m_config.rememberedSettingsTab == tab)
            return;
        m_config.rememberedSettingsTab = std::max(0, tab);
    });
    m_settings->onClosed([this]() {
        m_navigator.routeDidClose(switchu::navigation::Route::Settings);
        if (m_configSaveFuture.valid())
            m_configSaveFuture.wait();
        m_configSaveFuture = m_threadPool.submit([cfg = m_config]() {
            cfg.save();
        });
        DebugLog::log("[config] save queued");
        // SteamGridDB toggles / scans may have changed what artwork exists while
        // the overlay owned focus; re-evaluate the hero once the menu is back.
        showFocusedSteamGridDbArtwork(true);
        paceShelfAfterOverlayClose();
        if (isCurrentFocusableWidget(m_sidebar.settingsButton())) {
            m_suppressNextNavigateSfx = true;
            focusManager().setFocus(m_sidebar.settingsButton());
        }
    });

}

void WiiUMenuApp::editSteamGridDbApiKey() {
    auto& i18n = nxui::I18n::instance();
    requestTextEntry(i18n.tr("settings.steamgriddb.api_key", "SteamGridDB API key"),
        i18n.tr("settings.steamgriddb.api_key_guide", "Enter your API key"),
        m_config.steamGridDbApiKey, 192, true,
        [this](const std::string& value) {
            m_config.steamGridDbApiKey = value;
            m_config.save();
            if (!m_settings) return;
            m_settings->setSteamGridDbState(m_config.steamGridDbEnabled,
                                             !value.empty(),
                                             m_config.steamGridDbShowInGrid,
                                             m_config.steamGridDbShowInDynamicLine,
                                             m_config.steamGridDbShowInFolders,
                                             m_config.steamGridDbShowPosterInDynamicLine,
                                             m_config.steamGridDbShowLogoInDynamicLine,
                                             m_config.steamGridDbHeroQuality,
                                             m_config.steamGridDbHeroBlur,
                                             m_config.steamGridDbScanHeroes,
                                             m_config.steamGridDbScanLogos,
                                             m_config.steamGridDbScanPosters,
                                             m_config.steamGridDbScanGridWide);
            m_settings->refreshCurrentTabWidgets();
            m_settings->requestToast(value.empty()
                ? nxui::I18n::instance().tr("settings.steamgriddb.key_cleared", "API key cleared.")
                : nxui::I18n::instance().tr("settings.steamgriddb.key_saved", "API key saved."));
        });
}

void WiiUMenuApp::createQuickSettings() {
    if (m_quickSettings) return;

    m_quickSettings = std::make_shared<QuickSettingsOverlay>();
    m_quickSettings->setFont(&m_fontNormal);
    m_quickSettings->setSmallFont(&m_fontSmall);
    m_quickSettings->setIconFont(&m_fontMaterial);
    m_quickSettings->setTheme(&m_theme);
    m_quickSettings->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_quickSettings->setInstantCursorMotion(m_config.cursorMotionMode == 1);
    m_quickSettings->setInput(&app().input());

    QuickSettingsOverlay::Callbacks callbacks;
    callbacks.onBgmVolumeChanged = [this](float value) {
        m_config.musicVolume = value;
        m_audio.setVolume(value);
    };
    callbacks.onSfxVolumeChanged = [this](float value) {
        m_config.sfxVolume = value;
        m_audio.setSfxVolume(value);
    };
    callbacks.onMusicPlayPause = [this]() {
        m_audio.togglePlayPause();
        m_config.musicEnabled = m_audio.isPlaying();
        persistMusicPlaybackState(false);
        m_config.save();
    };
    callbacks.onMusicPrev = [this]() {
        m_audio.prevTrack();
        persistMusicPlaybackState(false);
        m_config.musicEnabled = true;
        m_config.save();
    };
    callbacks.onMusicNext = [this]() {
        m_audio.nextTrack();
        persistMusicPlaybackState(false);
        m_config.musicEnabled = true;
        m_config.save();
    };
    callbacks.onMusicToggleShuffle = [this]() {
        m_audio.setShuffle(!m_audio.shuffle());
        persistMusicPlaybackState(false);
        m_config.save();
    };
    callbacks.onMusicCycleRepeat = [this]() {
        const int next = (static_cast<int>(m_audio.repeatMode()) + 1) % 3;
        m_audio.setRepeatMode(static_cast<MusicRepeatMode>(next));
        persistMusicPlaybackState(false);
        m_config.save();
    };
    callbacks.onMusicSelectTrack = [this](int index) {
        m_audio.playTrackAt(index);
        m_config.musicEnabled = true;
        persistMusicPlaybackState(false);
        m_config.save();
    };
    callbacks.onMusicMoveTrack = [this](int from, int to) {
        if (!m_audio.moveTrack(from, to))
            return;
        persistMusicPlaybackState(false);
        m_config.save();
    };
    callbacks.onMusicSeek = [this](float seconds) {
        m_audio.seekTo(seconds);
    };
    callbacks.onMusicQueryState = [this]() {
        QuickSettingsOverlay::MusicUiState state;
        state.nowPlaying = m_audio.currentDisplayTitle();
        if (state.nowPlaying.empty())
            state.nowPlaying = nxui::I18n::instance().tr(
                "quicksettings.music_empty", "No music loaded");
        state.playing = m_audio.isPlaying();
        state.shuffle = m_audio.shuffle();
        state.repeat = m_audio.repeatMode();
        state.volume = m_audio.volume();
        state.positionSeconds = m_audio.positionSeconds();
        state.durationSeconds = m_audio.durationSeconds();
        state.currentIndex = m_audio.currentIndex();
        state.hasAlbumFolders = m_audio.hasAlbumFolders();
        state.playlistRevision = m_audio.playlistRevision();
        if (state.playlistRevision != m_qsPlaylistRevision) {
            m_qsPlaylistRevision = state.playlistRevision;
            state.playlistFilenames = m_audio.playlistFilenames();
            state.playlistOrderKeys = m_audio.playlistOrderKeys();
            state.playlistTitles.reserve(m_audio.tracks().size());
            state.playlistAlbumFolders.reserve(m_audio.tracks().size());
            for (const auto& track : m_audio.tracks()) {
                state.playlistTitles.push_back(track.displayTitle());
                state.playlistAlbumFolders.push_back(track.albumFolder);
            }
        }
        return state;
    };
    callbacks.onMusicQueryCoverArt = [this]() {
        return m_audio.currentCoverArt();
    };
    callbacks.onMusicQueryTrackCover = [this](int index) -> const std::vector<uint8_t>* {
        return m_audio.trackCoverArt(index);
    };
    callbacks.onMusicQueryFolderCover = [this](const std::string& folder) -> const std::vector<uint8_t>* {
        return m_audio.folderCoverArt(folder);
    };
    callbacks.onRenderMenuBackground = [this](nxui::Renderer& ren, float alpha) {
        if (m_background)
            m_background->renderLetterboxOverlay(ren, alpha);
    };
    callbacks.onSleepRequested = [this]() {
        if (!m_dialog) return;
        auto& i18n = nxui::I18n::instance();
        m_dialogReturnFocus = m_quickSettings.get();
        m_dialog->show(i18n.tr("power.title", "Power"),
            i18n.tr("settings.sleep.sleep_confirm", "Put the console into sleep mode?"),
            {{i18n.tr("button.cancel", "Cancel"), []() {}, true},
             {i18n.tr("power.sleep", "Sleep"), [this]() {
#ifdef SWITCHU_MENU
                 m_launcher.enterSleep();
#else
                 app().requestExit();
#endif
             }, true}}, 1, {});
        focusManager().setFocus(m_dialog.get());
    };
    callbacks.onLockRequested = [this]() {
        if (!m_config.lockScreenEnabled)
            return;
        if (m_quickSettings)
            m_quickSettings->hideCursorInstant();
        closeQuickSettings();
        m_audio.playSfx(Sfx::ConfirmPositive);
        enterLockView(false);
    };
    callbacks.onRebootRequested = [this]() {
        if (!m_dialog) return;
        auto& i18n = nxui::I18n::instance();
        m_dialogReturnFocus = m_quickSettings.get();
        m_dialog->show(i18n.tr("power.title", "Power"),
            i18n.tr("settings.sleep.reboot_confirm", "Restart the console?"),
            {{i18n.tr("button.cancel", "Cancel"), []() {}, true},
             {i18n.tr("power.reboot", "Reset"), [this]() {
#ifdef SWITCHU_MENU
                 m_launcher.reboot();
#else
                 app().requestExit();
#endif
             }, true}}, 1, {});
        focusManager().setFocus(m_dialog.get());
    };
    callbacks.onShutdownRequested = [this]() {
        if (!m_dialog) return;
        auto& i18n = nxui::I18n::instance();
        m_dialogReturnFocus = m_quickSettings.get();
        m_dialog->show(i18n.tr("power.title", "Power"),
            i18n.tr("settings.sleep.shutdown_confirm", "Power off the console?"),
            {{i18n.tr("button.cancel", "Cancel"), []() {}, true},
             {i18n.tr("power.shutdown", "Shutdown"), [this]() {
#ifdef SWITCHU_MENU
                 m_launcher.shutdown();
#else
                 app().requestExit();
#endif
             }, true}}, 1, {});
        focusManager().setFocus(m_dialog.get());
    };
    callbacks.onClose = [this]() {
        m_overlayActionConsumed = true;
        closeQuickSettings();
    };
    callbacks.onNavigateSfx = [this]() { m_audio.playSfx(Sfx::Navigate); };
    callbacks.onActivateSfx = [this]() {
        m_overlayActionConsumed = true;
        m_audio.playSfx(Sfx::Activate);
    };
    callbacks.onToggleOffSfx = [this]() { m_audio.playSfx(Sfx::ToggleOff); };
    callbacks.onBatterySaverToggled = [this](bool enabled) {
        applyBatterySaver(enabled);
    };
    m_quickSettings->setCallbacks(callbacks);
    m_quickSettings->onBatterySampled([this](int percent, bool charging) {
        applyConsoleBatteryStatus(percent, charging);
    });
    m_quickSettings->setBatterySaver(m_config.batterySaver);
    m_quickSettings->setLockScreenEnabled(m_config.lockScreenEnabled);
    m_quickSettings->setIconGlyphResolver([this](const char* fileName) {
        return resolveActiveIconGlyphPath(fileName);
    });

    if (m_overlayLayer) {
        m_overlayLayer->addChild(m_quickSettings);
        // Confirmation dialogs and transition overlays must remain above the
        // drawer even though it is created lazily.
        for (const auto& overlay : {std::static_pointer_cast<nxui::Widget>(m_dialog),
                                   std::static_pointer_cast<nxui::Widget>(m_progressDialog),
                                   std::static_pointer_cast<nxui::Widget>(m_launchAnim)}) {
            if (!overlay) continue;
            m_overlayLayer->removeChild(overlay.get());
            m_overlayLayer->addChild(overlay);
        }
    }
}

void WiiUMenuApp::openQuickSettings() {
    createQuickSettings();
    if (!m_quickSettings || m_quickSettings->isActive() || m_editMode ||
        (m_dialog && m_dialog->isActive()) ||
        (m_userSelect && m_userSelect->isActive()))
        return;
    m_dialogReturnFocus = focusManager().current();
    float brightness = 0.5f;
#ifdef __SWITCH__
    lblLoadCurrentSetting();
    if (R_FAILED(lblGetBrightnessSettingAppliedToBacklight(&brightness)))
        lblGetCurrentBrightnessSetting(&brightness);
    brightness = std::clamp(brightness, 0.05f, 1.0f);
#endif
    m_quickSettings->setInitialValues(brightness, m_config.musicVolume,
                                      m_config.sfxVolume, false, true);
    m_quickSettings->setBatteryStatus(m_consoleBatteryPercent,
                                      m_consoleBatteryCharging);
    m_quickSettings->setBatterySaver(m_config.batterySaver);
    m_quickSettings->setFrameTapLiteEngaged(false);
    m_quickSettings->warmupIcons(app().renderer());
    m_quickSettings->show();
    focusManager().setFocus(m_quickSettings.get());
    if (m_cursor) m_cursor->setVisible(false);
    m_audio.playSfx(Sfx::ModalShow);
}

void WiiUMenuApp::closeQuickSettings() {
    if (!m_quickSettings || !m_quickSettings->isActive()) return;
    m_quickSettings->hide();
    persistMusicPlaybackState(false);
    m_config.save();
    nxui::Widget* target = m_dialogReturnFocus;
    if (!isCurrentFocusableWidget(target) && m_grid)
        target = m_grid->focusManager().current();
    if (isCurrentFocusableWidget(target)) {
        m_suppressNextNavigateSfx = true;
        focusManager().setFocus(target);
    }
    m_dialogReturnFocus = nullptr;
    m_audio.playSfx(Sfx::ModalHide);
}

void WiiUMenuApp::startSteamGridDbScrape() {
    if (m_config.steamGridDbApiKey.empty()) {
        if (m_settings)
            m_settings->requestToast(nxui::I18n::instance().tr(
                "settings.steamgriddb.need_key", "Configure an API key first."));
        return;
    }
    if (m_steamGridDbBrowseFuture.valid() || m_steamGridDbApplyFuture.valid()) {
        if (m_settings)
            m_settings->requestToast(nxui::I18n::instance().tr(
                "settings.steamgriddb.already_running", "A SteamGridDB operation is already running."));
        return;
    }
    // Wide Poster is a parent like Poster: the scan fills it for every title,
    // including 1x1 and the other wide spans, not only 2x1 / 4x2.
    std::vector<AppEntry> scrapeApps = m_allApps;
    SteamGridDbManager::ScrapeKinds kinds;
    kinds.heroes = m_config.steamGridDbScanHeroes
        && m_config.steamGridDbHeroQuality != 0;
    kinds.logos = m_config.steamGridDbScanLogos;
    kinds.posters = m_config.steamGridDbScanPosters;
    kinds.gridWide = m_config.steamGridDbScanGridWide;
    if (!m_steamGridDb.start(m_config.steamGridDbApiKey, scrapeApps, kinds)) {
        if (m_settings)
            m_settings->requestToast(nxui::I18n::instance().tr(
                "settings.steamgriddb.start_failed", "The artwork scan could not be started."));
        return;
    }
    m_steamGridDbWasRunning = true;
    if (m_progressDialog) {
        m_progressDialog->setTheme(&m_theme);
        m_progressDialog->setCancellable(true, [this]() {
            cancelSteamGridDbScrape();
        });
        raiseProgressDialogAboveOverlays();
        m_progressDialog->show(nxui::I18n::instance().tr(
            "settings.steamgriddb.download_title", "Downloading artwork"),
            nxui::I18n::instance().tr(
                "settings.steamgriddb.download_start", "Searching SteamGridDB..."), 0.f);
        focusManager().setFocus(m_progressDialog.get());
    }
    if (m_settings)
        m_settings->requestToast(nxui::I18n::instance().tr(
            "settings.steamgriddb.started", "SteamGridDB scan started."));
}

void WiiUMenuApp::cancelSteamGridDbScrape() {
    if (!m_steamGridDb.running())
        return;
    m_steamGridDb.requestCancel();
    if (m_progressDialog)
        m_progressDialog->updateState(nxui::I18n::instance().tr(
            "settings.steamgriddb.cancelling", "Cancelling..."), -1.f);
}

namespace {
std::string formatSteamGridDbCountToast(const std::string& pattern, int count) {
    const std::string marker = "%d";
    const auto pos = pattern.find(marker);
    if (pos == std::string::npos)
        return pattern + " (" + std::to_string(count) + ")";
    return pattern.substr(0, pos) + std::to_string(count) + pattern.substr(pos + marker.size());
}
} // namespace

void WiiUMenuApp::confirmSteamGridDbClearDecodeCaches() {
    if (!m_dialog) return;
    auto& i18n = nxui::I18n::instance();
    m_dialogReturnFocus = m_settings.get();
    m_dialog->show(
        i18n.tr("settings.steamgriddb.clear_decode_caches", "Rebuild image caches"),
        i18n.tr("settings.steamgriddb.clear_decode_caches_confirm",
                "Rebuild SteamGridDB image caches? Downloaded artwork stays."),
        {{i18n.tr("button.cancel", "Cancel"), []() {}, true},
         {i18n.tr("button.clear", "Clear"), [this]() {
              const int n = SteamGridDbManager::clearDecodeCaches();
              if (m_steamGridDbBackdrop)
                  m_steamGridDbBackdrop->invalidateArtworkCaches();
              if (m_settings) {
                  m_settings->requestToast(formatSteamGridDbCountToast(
                      nxui::I18n::instance().tr(
                          "settings.steamgriddb.clear_decode_caches_done",
                          "Rebuilt %d cached image files."),
                      n));
              }
          }, true}}, 1, {});
    focusManager().setFocus(m_dialog.get());
}

void WiiUMenuApp::confirmSteamGridDbClearUnused() {
    if (!m_dialog) return;
    auto& i18n = nxui::I18n::instance();
    m_dialogReturnFocus = m_settings.get();
    m_dialog->show(
        i18n.tr("settings.steamgriddb.clear_unused", "Remove unused artwork"),
        i18n.tr("settings.steamgriddb.clear_unused_confirm",
                "Remove artwork for titles that are no longer installed?"),
        {{i18n.tr("button.cancel", "Cancel"), []() {}, true},
         {i18n.tr("button.remove", "Remove"), [this]() {
              const int n = clearOrphanArtwork(retainedArtworkIds(0), 0);
              if (m_steamGridDbBackdrop) {
                  m_steamGridDbBackdrop->invalidateArtworkCaches();
                  m_steamGridDbBackdrop->releaseGpuArtwork();
              }
              showFocusedSteamGridDbArtwork(true);
              if (m_settings) {
                  m_settings->requestToast(formatSteamGridDbCountToast(
                      nxui::I18n::instance().tr(
                          "settings.steamgriddb.clear_unused_done",
                          "Removed %d unused artwork folders."),
                      n));
              }
          }, true}}, 1, {});
    focusManager().setFocus(m_dialog.get());
}

void WiiUMenuApp::confirmSteamGridDbClearAll() {
    if (!m_dialog) return;
    auto& i18n = nxui::I18n::instance();
    m_dialogReturnFocus = m_settings.get();
    m_dialog->show(
        i18n.tr("settings.steamgriddb.clear_all", "Clear all artwork"),
        i18n.tr("settings.steamgriddb.clear_all_confirm",
                "Delete all SteamGridDB artwork on this console?"),
        {{i18n.tr("button.cancel", "Cancel"), []() {}, true},
         {i18n.tr("button.clear", "Clear"), [this]() {
              const int n = SteamGridDbManager::clearAllArtwork();
              if (m_steamGridDbBackdrop) {
                  m_steamGridDbBackdrop->invalidateArtworkCaches();
                  m_steamGridDbBackdrop->releaseGpuArtwork();
              }
              showFocusedSteamGridDbArtwork(true);
              if (m_settings) {
                  m_settings->requestToast(formatSteamGridDbCountToast(
                      nxui::I18n::instance().tr(
                          "settings.steamgriddb.clear_all_done",
                          "Removed %d artwork folders."),
                      n));
              }
          }, true}}, 1, {});
    focusManager().setFocus(m_dialog.get());
}

void WiiUMenuApp::raiseProgressDialogAboveOverlays() {
    if (!m_overlayLayer || !m_progressDialog)
        return;
    // Picker show() re-parents itself to the top of the overlay stack, which
    // buries the download dialog. Keep progress on top while it is active.
    m_overlayLayer->removeChild(m_progressDialog.get());
    m_overlayLayer->addChild(m_progressDialog);
}

void WiiUMenuApp::cancelSteamGridDbApply() {
    if (!m_steamGridDbApplyProgress)
        return;
    m_steamGridDbApplyProgress->cancelRequested.store(true);
    {
        std::lock_guard<std::mutex> lock(m_steamGridDbApplyProgress->mutex);
        m_steamGridDbApplyProgress->message = nxui::I18n::instance().tr(
            "settings.steamgriddb.cancelling", "Cancelling...");
        m_steamGridDbApplyProgress->progress01 = -1.f;
        ++m_steamGridDbApplyProgress->revision;
    }
    if (m_progressDialog)
        m_progressDialog->updateState(nxui::I18n::instance().tr(
            "settings.steamgriddb.cancelling", "Cancelling..."), -1.f);
}

void WiiUMenuApp::showArtworkToast(const std::string& msg, float seconds) {
    if (m_gameOptions && m_gameOptions->isActive()) m_gameOptions->requestToast(msg, seconds);
    else if (m_folderOptions && m_folderOptions->isActive())
        m_folderOptions->requestToast(msg, seconds);
    else if (m_settings) m_settings->requestToast(msg, seconds);
}

std::string WiiUMenuApp::artworkTitleFor(std::uint64_t titleId,
                                         const std::string& hint) const {
    if (!hint.empty()) return hint;
    for (const auto& appEntry : m_allApps) {
        if (appEntry.titleId == titleId)
            return appEntry.title;
    }
    if (isFolderTitleId(titleId)) {
        if (const auto* folder = m_folderStore.find(folderIdFromTitleId(titleId)))
            return folder->name;
    }
    return {};
}

void WiiUMenuApp::raiseHeroCustomizeOverlay() {
    if (m_overlayLayer) {
        // Keep LockScreen as the topmost overlay child when present.
        m_overlayLayer->removeChild(m_heroCustomize.get());
        m_overlayLayer->addChild(m_heroCustomize);
        // Lock stays above the crop editor, and Sign-in stays above Lock.
        raiseLockInputStack();
    }
    m_heroCustomize->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    // Crop frames use the same cell metrics as the shelf the user is editing.
    int columns = activeGridColumns();
    int rows = activeGridRows();
    if (m_openFolderId != 0)
        std::tie(columns, rows) = folderViewDimensions(m_openFolderId);
    auto metrics = computeGridLayoutMetrics(columns, rows);
    if (m_openFolderId != 0) {
        metrics.cellW *= 0.92f;
        metrics.cellH *= 0.92f;
        metrics.padX *= 0.92f;
        metrics.padY *= 0.92f;
    }
    m_heroCustomize->setHomeTileMetrics(metrics.cellW, metrics.cellH,
                                        metrics.padX, metrics.padY);
}

void WiiUMenuApp::openHeroCustomize(std::uint64_t titleId,
                                    const std::string& titleName) {
    if (titleId == 0)
        titleId = m_gameOptionsTitleId;
    openArtworkCustomize(titleId, {SteamGridDbManager::ArtworkKind::Hero, 0, 0});
    (void)titleName;
}

void WiiUMenuApp::openSlotCustomize(std::uint64_t titleId, int cols, int rows) {
    using Kind = SteamGridDbManager::ArtworkKind;
    Kind kind = Kind::GridSquare;
    using namespace steamgriddb::slots;
    switch (familyForSpan(cols, rows)) {
    case ArtFamily::Wide: kind = Kind::GridWide; break;
    case ArtFamily::Tall: kind = Kind::Poster; break;
    case ArtFamily::Square:
    default: kind = Kind::GridSquare; break;
    }
    openArtworkCustomize(titleId, {kind, cols, rows});
}

void WiiUMenuApp::openParentCustomize(std::uint64_t titleId,
                                      SteamGridDbManager::ArtworkKind kind) {
    openArtworkCustomize(titleId, {kind, 0, 0});
}

namespace {
std::string composeSidecarPath(std::uint64_t titleId, int cols, int rows) {
    return SteamGridDbManager::slotOverrideFilePath(titleId, cols, rows) + ".compose.json";
}
std::string sourcePathForKindKey(std::uint64_t titleId, const std::string& key) {
    using M = SteamGridDbManager;
    std::string p;
    if (key == "icon") p = M::hasGridSquare(titleId) ? M::gridSquarePath(titleId) : M::iconPath(titleId);
    else if (key == "poster") p = M::posterPath(titleId);
    else if (key == "gridwide") p = M::gridWidePath(titleId);
    else if (key == "hero") p = M::heroPath(titleId);
    else if (key == "logo") p = M::logoPath(titleId);
    std::error_code ec;
    return (!p.empty() && std::filesystem::is_regular_file(p, ec)) ? p : std::string();
}
std::string kindKeyForPath(std::uint64_t titleId, const std::string& path) {
    using M = SteamGridDbManager;
    if (path.empty()) return {};
    if (path == M::posterPath(titleId)) return "poster";
    if (path == M::gridWidePath(titleId)) return "gridwide";
    if (path == M::heroPath(titleId)) return "hero";
    if (path == M::logoPath(titleId)) return "logo";
    if (path == M::iconPath(titleId) || path == M::gridSquarePath(titleId)) return "icon";
    return {};
}
} // namespace

void WiiUMenuApp::openArtworkCustomize(std::uint64_t titleId,
                                       const ArtTarget& initial) {
    if (!m_heroCustomize || titleId == 0)
        return;
    auto& i18n = nxui::I18n::instance();
    using Kind = SteamGridDbManager::ArtworkKind;
    using namespace steamgriddb::slots;
    using ArtSlot = HeroCustomizeScreen::ArtSlotInfo;

    std::vector<ArtSlot> slots;
    slots.reserve(6);
    auto pushIf = [&](ArtSlot slot) {
        if (!slot.path.empty())
            slots.push_back(std::move(slot));
    };

    if (initial.kind == Kind::Rail) {
        ArtSlot slot;
        slot.path = SteamGridDbManager::railFacePath(titleId);
        slot.label = i18n.tr("siderail.artwork", "Side rail");
        slot.detail = i18n.tr("siderail.artwork_custom_desc",
                              "Face shown on the side rail.");
        slot.cols = kSquareSmallCols;
        slot.rows = kSquareSmallRows;
        slot.railPresentation = true;
        if (SteamGridDbManager::hasRailPresentation(titleId))
            slot.presentation = SteamGridDbManager::railPresentation(titleId);
        else if (!SteamGridDbManager::hasRail(titleId))
            slot.presentation = SteamGridDbManager::slotPresentation(
                titleId, slot.cols, slot.rows);
        // Uncropped rail faces keep the source aspect. Open Fit so the preview
        // matches the rail instead of cover-cropping to a square.
        if (!SteamGridDbManager::hasRailPresentation(titleId)
            && !(!SteamGridDbManager::hasRail(titleId)
                 && SteamGridDbManager::hasSlotPresentation(
                        titleId, slot.cols, slot.rows)))
            slot.presentation.fill = false;
        pushIf(std::move(slot));
        if (slots.empty()) {
            showArtworkToast(i18n.tr("game.artwork.no_source", "No artwork to adjust."), 2.6f);
            return;
        }
        raiseHeroCustomizeOverlay();
        m_heroCustomize->onArtSlotsSaved(
            [this, titleId](const std::vector<HeroCustomizeScreen::ArtSlotInfo>& artSlots,
                            const std::vector<SteamGridDbManager::HeroPresentation>& drafts,
                            const std::vector<SteamGridDbManager::HeroPresentation>&,
                            const std::vector<bool>& dirty) {
                bool any = false;
                for (size_t i = 0; i < artSlots.size(); ++i) {
                    if (i >= dirty.size() || !dirty[i] || !artSlots[i].railPresentation)
                        continue;
                    if (i < drafts.size())
                        SteamGridDbManager::saveRailPresentation(titleId, drafts[i]);
                    SteamGridDbManager::clearFileDecodeCaches(titleId, "rail.img");
                    any = true;
                }
                if (any)
                    onArtworkCropSaved(titleId, false, true);
            });
        if (!m_heroCustomize->showForArtBundle(
                titleId, artworkTitleFor(titleId, {}), slots, 0)) {
            showArtworkToast(i18n.tr("game.artwork.no_source", "No artwork to adjust."), 2.6f);
            return;
        }
        focusManager().setFocus(m_heroCustomize.get());
        return;
    }

    // Current tile span (when not 1×1) — crop frame matches the live shelf cell.
    {
        const auto size = gameGridSize(titleId, AppLayoutMode::Grid);
        const int sizeIndex = sizeIndexForSpan(size.columns, size.rows);
        const TileSpan span = spanForSizeIndex(sizeIndex);
        if (!(span.cols == 1 && span.rows == 1)) {
            const std::string source =
                SteamGridDbManager::slotSourcePath(titleId, span.cols, span.rows);
            if (!source.empty()) {
                ArtSlot slot;
                slot.path = source;
                slot.label = spanKey(span.cols, span.rows);
                slot.detail = i18n.tr("game.artwork.custom_size", "Custom {size}");
                {
                    const auto pos = slot.detail.find("{size}");
                    if (pos != std::string::npos)
                        slot.detail.replace(pos, 6, slot.label);
                    else
                        slot.detail = i18n.tr("game.artwork.custom_size_prefix", "Custom ")
                                    + slot.label;
                }
                slot.cols = span.cols;
                slot.rows = span.rows;
                slot.customSlot = true;
                {
                    const std::string lp = SteamGridDbManager::logoPath(titleId);
                    std::error_code lec;
                    if (std::filesystem::is_regular_file(lp, lec)) slot.logoOverlayPath = lp;
                }
                slot.presentation =
                    SteamGridDbManager::slotPresentation(titleId, span.cols, span.rows);
                if (!SteamGridDbManager::hasSlotPresentation(titleId, span.cols, span.rows)) {
                    const TileSpan shared = familyCropSpan(familyForSpan(span.cols, span.rows));
                    if (shared.cols != span.cols || shared.rows != span.rows) {
                        if (SteamGridDbManager::hasSlotPresentation(
                                titleId, shared.cols, shared.rows))
                            slot.presentation = SteamGridDbManager::slotPresentation(
                                titleId, shared.cols, shared.rows);
                        else if (familyForSpan(span.cols, span.rows) == ArtFamily::Tall
                                 && SteamGridDbManager::hasPosterPresentation(titleId))
                            slot.presentation =
                                SteamGridDbManager::posterPresentation(titleId);
                    }
                }
                {
                    std::ifstream cf(composeSidecarPath(titleId, span.cols, span.rows));
                    if (cf) {
                        try {
                            nlohmann::json j;
                            cf >> j;
                            const std::string srcKey = j.value("source", std::string());
                            const std::string srcPath = sourcePathForKindKey(titleId, srcKey);
                            if (!srcPath.empty()) {
                                slot.path = srcPath;
                                slot.customSourceKey = srcKey;
                            }
                            if (j.contains("presentation") && j["presentation"].is_object()) {
                                const auto& pj = j["presentation"];
                                slot.presentation.fill = pj.value("fill", true);
                                slot.presentation.focusX = pj.value("focusX", 0.5f);
                                slot.presentation.focusY = pj.value("focusY", 0.5f);
                                slot.presentation.zoomFill = pj.value("zoomFill", 1.f);
                                slot.presentation.zoomFit = pj.value("zoomFit", 1.f);
                            }
                            slot.logoOverlay = j.value("logo", false);
                            slot.logoScale = j.value("logoScale", 0.28f);
                            slot.logoFocusX = j.value("logoFocusX", 0.5f);
                            slot.logoFocusY = j.value("logoFocusY", 0.5f);
                        } catch (...) {
                        }
                    }
                }
                if (slot.customSourceKey.empty()) {
                    const std::string k = kindKeyForPath(titleId, slot.path);
                    if (!k.empty()) slot.customSourceKey = k;
                }
                pushIf(std::move(slot));
            }
        }
    }

    // Icon / square parent
    {
        ArtSlot slot;
        slot.label = i18n.tr("game.artwork.icon", "Icon");
        slot.detail = i18n.tr("game.artwork.icon_desc", "1x1 tile and lock screen.");
        if (SteamGridDbManager::hasGridSquare(titleId))
            slot.path = SteamGridDbManager::gridSquarePath(titleId);
        else if (SteamGridDbManager::hasIcon(titleId))
            slot.path = SteamGridDbManager::iconPath(titleId);
        slot.cols = kSquareSmallCols;
        slot.rows = kSquareSmallRows;
        slot.presentation =
            SteamGridDbManager::slotPresentation(titleId, slot.cols, slot.rows);
        // HOME contain-fits an uncropped 1x1. Open Adjust in Fit so the preview
        // shows that same aspect until the user chooses Fill.
        if (!SteamGridDbManager::hasSlotPresentation(titleId, slot.cols, slot.rows))
            slot.presentation.fill = false;
        pushIf(std::move(slot));
    }

    // Poster (single-row 2:3 presentation)
    if (SteamGridDbManager::hasPoster(titleId)) {
        ArtSlot slot;
        slot.path = SteamGridDbManager::posterPath(titleId);
        slot.label = i18n.tr("game.steamgriddb.poster", "Poster");
        slot.detail = i18n.tr("game.artwork.poster_row_desc",
                              "Single-row view and tall-tile default.");
        slot.cols = 2;
        slot.rows = 3;
        slot.posterPresentation = true;
        slot.presentation = SteamGridDbManager::posterPresentation(titleId);
        // Posters default to Fill (cover) rather than Fit (letterbox).
        if (!SteamGridDbManager::hasPosterPresentation(titleId))
            slot.presentation.fill = true;
        pushIf(std::move(slot));
    }

    // Wide Poster parent (shared wide crop key)
    if (SteamGridDbManager::hasGridWide(titleId)) {
        ArtSlot slot;
        slot.path = SteamGridDbManager::gridWidePath(titleId);
        slot.label = i18n.tr("game.steamgriddb.poster_wide", "Wide Poster");
        slot.detail = i18n.tr("game.artwork.wide_poster_row_desc",
                              "Wide-tile default.");
        slot.cols = kWideCropCols;
        slot.rows = kWideCropRows;
        slot.wideParent = true;
        slot.presentation =
            SteamGridDbManager::slotPresentation(titleId, slot.cols, slot.rows);
        pushIf(std::move(slot));
    }

    // Hero backdrop
    if (SteamGridDbManager::hasHeroFile(titleId)) {
        ArtSlot slot;
        slot.path = SteamGridDbManager::heroPath(titleId);
        slot.label = i18n.tr("game.steamgriddb.hero", "Hero");
        slot.detail = i18n.tr("game.artwork.hero_desc",
                              "HOME backdrop behind this title.");
        slot.hero = true;
        slot.presentation = SteamGridDbManager::heroPresentation(titleId, false);
        slot.heroPortrait = SteamGridDbManager::heroPresentation(titleId, true);
        pushIf(std::move(slot));
    }

    // Wide hero backdrop (wide/ultrawide tile background)
    if (SteamGridDbManager::hasWideHeroFile(titleId)) {
        ArtSlot slot;
        slot.path = SteamGridDbManager::wideHeroPath(titleId);
        slot.label = i18n.tr("game.steamgriddb.wide_hero", "宽幅头图");
        slot.detail = i18n.tr("game.artwork.wide_hero_desc",
                              "用于宽幅图块游戏在 HOME 上的背景头图。");
        slot.hero = true;
        slot.wideHero = true;
        slot.presentation = SteamGridDbManager::heroPresentation(titleId, false);
        slot.heroPortrait = SteamGridDbManager::heroPresentation(titleId, true);
        pushIf(std::move(slot));
    }

    if (slots.empty()) {
        showArtworkToast(i18n.tr("game.artwork.no_source", "No artwork to adjust."), 2.6f);
        return;
    }

    // Prefer the Edit target the user tapped.
    int startIndex = 0;
    for (int i = 0; i < (int)slots.size(); ++i) {
        const auto& s = slots[(size_t)i];
        bool match = false;
        if (initial.kind == Kind::Hero)
            match = s.hero && !s.wideHero;
        else if (initial.kind == Kind::WideHero)
            match = s.wideHero;
        else if (initial.slot())
            match = !s.hero && !s.posterPresentation && !s.wideParent
                && s.cols == initial.cols && s.rows == initial.rows;
        else if (initial.kind == Kind::Poster)
            match = s.posterPresentation;
        else if (initial.kind == Kind::GridWide)
            match = s.wideParent;
        else if (initial.kind == Kind::Icon || initial.kind == Kind::GridSquare)
            match = !s.hero && !s.posterPresentation && !s.wideParent
                && s.cols == kSquareSmallCols && s.rows == kSquareSmallRows;
        if (match) {
            startIndex = i;
            break;
        }
    }

    raiseHeroCustomizeOverlay();
    m_heroCustomize->onArtSlotsSaved(
        [this, titleId](const std::vector<HeroCustomizeScreen::ArtSlotInfo>& artSlots,
                        const std::vector<SteamGridDbManager::HeroPresentation>& drafts,
                        const std::vector<SteamGridDbManager::HeroPresentation>& heroPortraits,
                        const std::vector<bool>& dirty) {
            bool any = false;
            bool onlyPoster = true;
            for (size_t i = 0; i < artSlots.size(); ++i) {
                if (i >= dirty.size() || !dirty[i] || artSlots[i].path.empty())
                    continue;
                const auto& slot = artSlots[i];
                if (slot.customSlot && slot.cols > 0 && slot.rows > 0) {
                    if (i >= drafts.size()) continue;
                    steamgriddb::compose::Params cp;
                    cp.basePath = slot.path;
                    cp.logoPath = slot.logoOverlayPath;
                    cp.logoEnabled = slot.logoOverlay && !slot.logoOverlayPath.empty();
                    cp.logoScale = slot.logoScale;
                    cp.logoFocusX = slot.logoFocusX;
                    cp.logoFocusY = slot.logoFocusY;
                    cp.presentation = drafts[i];
                    cp.cols = slot.cols;
                    cp.rows = slot.rows;
                    const std::string baked =
                        SteamGridDbManager::slotOverrideFilePath(titleId, slot.cols, slot.rows) + ".bake.png";
                    bool ok = steamgriddb::compose::bakeToPng(cp, baked);
                    if (ok) {
                        const auto parentKind = steamgriddb::slots::parentKindForSpan(slot.cols, slot.rows);
                        const auto res = SteamGridDbManager::applyLocalFile(
                            titleId, baked, parentKind, slot.cols, slot.rows);
                        ok = res.success;
                    }
                    std::error_code bec;
                    std::filesystem::remove(baked, bec);
                    if (ok) {
                        std::string key = slot.customSourceKey;
                        if (key.empty()) key = kindKeyForPath(titleId, slot.path);
                        nlohmann::json j;
                        j["source"] = key;
                        j["logo"] = cp.logoEnabled;
                        j["logoScale"] = cp.logoScale;
                        j["logoFocusX"] = cp.logoFocusX;
                        j["logoFocusY"] = cp.logoFocusY;
                        j["presentation"] = {
                            {"fill", drafts[i].fill}, {"focusX", drafts[i].focusX},
                            {"focusY", drafts[i].focusY}, {"zoomFill", drafts[i].zoomFill},
                            {"zoomFit", drafts[i].zoomFit}};
                        std::ofstream of(composeSidecarPath(titleId, slot.cols, slot.rows), std::ios::trunc);
                        if (of) of << j.dump(2);
                        const std::string overrideName =
                            "slot_" + steamgriddb::slots::spanKey(slot.cols, slot.rows) + ".img";
                        SteamGridDbManager::clearFileDecodeCaches(titleId, overrideName.c_str());
                        any = true;
                        onlyPoster = false;
                    }
                    continue;
                }
                if (slot.hero) {
                    if (i < drafts.size())
                        SteamGridDbManager::saveHeroPresentation(
                            titleId, false, drafts[i]);
                    if (i < heroPortraits.size())
                        SteamGridDbManager::saveHeroPresentation(
                            titleId, true, heroPortraits[i]);
                    SteamGridDbManager::clearHeroDecodeCaches(titleId);
                    any = true;
                    onlyPoster = false;
                } else if (slot.posterPresentation) {
                    if (i < drafts.size())
                        SteamGridDbManager::savePosterPresentation(titleId, drafts[i]);
                    steamgriddb::artwork::removeFit(
                        SteamGridDbManager::posterPath(titleId), 320, 480);
                    steamgriddb::artwork::removeFit(
                        SteamGridDbManager::posterPath(titleId), 320, 490);
                    any = true;
                } else if (slot.cols > 0 && slot.rows > 0 && i < drafts.size()) {
                    SteamGridDbManager::saveSlotPresentation(
                        titleId, slot.cols, slot.rows, drafts[i]);
                    const std::string overrideName =
                        "slot_" + steamgriddb::slots::spanKey(slot.cols, slot.rows) + ".img";
                    SteamGridDbManager::clearFileDecodeCaches(titleId, overrideName.c_str());
                    if (steamgriddb::slots::familyForSpan(slot.cols, slot.rows)
                        == steamgriddb::slots::ArtFamily::Tall)
                        SteamGridDbManager::clearFileDecodeCaches(titleId, "poster.img");
                    else if (steamgriddb::slots::familyForSpan(slot.cols, slot.rows)
                             == steamgriddb::slots::ArtFamily::Wide)
                        SteamGridDbManager::clearFileDecodeCaches(titleId, "gridwide.img");
                    any = true;
                    onlyPoster = false;
                }
            }
            if (any)
                onArtworkCropSaved(titleId, onlyPoster);
        });
    if (!m_heroCustomize->showForArtBundle(
            titleId, artworkTitleFor(titleId, {}), slots, startIndex)) {
        showArtworkToast(i18n.tr("game.artwork.no_source", "No artwork to adjust."), 2.6f);
        return;
    }
    focusManager().setFocus(m_heroCustomize.get());
}

settings::artwork::State WiiUMenuApp::buildArtworkState(std::uint64_t titleId,
                                                        int sizeIndex) {
    // Thumbnails are app-owned; drain in-flight frames before replacing them.
    app().gpu().waitIdle();
#ifdef NXUI_BACKEND_DEKO3D
    app().renderer().reclaimReleasedTextureSlotsAfterIdle();
#endif
    m_artworkThumbs.clear();

    auto adoptThumb = [this](std::unique_ptr<nxui::Texture> texture) -> nxui::Texture* {
        if (!texture || !texture->valid())
            return nullptr;
        nxui::Texture* raw = texture.get();
        m_artworkThumbs.push_back(std::move(texture));
        return raw;
    };

    auto uploadThumbFace = [this, &adoptThumb](
                               const steamgriddb::artwork::CompressedImage& compressed,
                               const steamgriddb::artwork::DecodedImage& decoded)
        -> nxui::Texture* {
        auto texture = std::make_unique<nxui::Texture>();
        if (!compressed.blocks.empty()
            && steamgriddb::artwork::uploadCompressedFace(
                *texture, app().gpu(), app().renderer(), compressed))
            return adoptThumb(std::move(texture));
        if (decoded.rgba.empty() || decoded.width <= 0 || decoded.height <= 0)
            return nullptr;
        if (!texture->loadFromPixels(app().gpu(), app().renderer(),
                                     decoded.rgba.data(), decoded.width,
                                     decoded.height))
            return nullptr;
        return adoptThumb(std::move(texture));
    };

    auto loadHomeBc7 = [](const std::string& path) {
        steamgriddb::artwork::CompressedImage compressed;
        // Exact HOME prepare boxes — square fit probes miss poster 320x490,
        // hero 640x360 fill, logo 384x192, and grid-wide 460x215.
        static constexpr int kFit[][2] = {
            {160, 160}, {192, 192}, {256, 256}, {320, 490},
            {512, 512}, {720, 720},
        };
        for (const auto& box : kFit) {
            compressed = steamgriddb::artwork::loadCompressedFit(path, box[0], box[1]);
            if (!compressed.blocks.empty())
                return compressed;
        }
        static constexpr int kFill[][2] = {
            {640, 360}, {1280, 720}, {720, 1280},
            {384, 192}, {460, 215}, {512, 512},
            {264, 600}, {640, 180},
        };
        for (const auto& box : kFill) {
            compressed = steamgriddb::artwork::loadCompressed(
                path, box[0], box[1], true);
            if (!compressed.blocks.empty())
                return compressed;
            // Logos prepare as contain, not fill: logo.img.384x192.contain.bc7-cache
            compressed = steamgriddb::artwork::loadCompressed(
                path, box[0], box[1], false);
            if (!compressed.blocks.empty())
                return compressed;
        }
        return compressed;
    };

    auto loadRawThumb = [this, &uploadThumbFace, &loadHomeBc7](const std::string& path) -> nxui::Texture* {
        if (path.empty()) return nullptr;
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) return nullptr;
        // Reuse HOME BC7 before JPEG-decoding the source on the UI thread
        // (Plus used to hitch 300ms+).
        auto compressed = loadHomeBc7(path);
        steamgriddb::artwork::DecodedImage decoded;
        if (compressed.blocks.empty()) {
            decoded = steamgriddb::artwork::decodeFit(
                path, 160, 160, /*writeCache=*/false);
            if (decoded.rgba.empty()) {
                auto texture = std::make_unique<nxui::Texture>();
                if (!texture->loadFromFile(app().gpu(), app().renderer(), path, 160))
                    return nullptr;
                nxui::Texture* raw = texture.get();
                m_artworkThumbs.push_back(std::move(texture));
                return raw;
            }
            compressed = steamgriddb::artwork::compressRgba(
                decoded.rgba.data(), decoded.width, decoded.height);
            if (!compressed.blocks.empty())
                steamgriddb::artwork::persistCompressedFit(path, 160, 160, compressed);
        }
        return uploadThumbFace(compressed, decoded);
    };

    // Bake presentation into a small preview so Artwork thumbs match HOME.
    auto loadPresentedThumb = [&](const std::string& path, int outW, int outH,
                                  const SteamGridDbManager::HeroPresentation& p,
                                  bool usePresentation) -> nxui::Texture* {
        if (path.empty() || outW <= 0 || outH <= 0) return nullptr;
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) return nullptr;
        if (!usePresentation)
            return loadRawThumb(path);
        // Prefer an existing crop BC7 (thumb size, then HOME poster/face sizes).
        // Do not write RGBA decode caches — that was the stall after crop save.
        steamgriddb::artwork::CompressedImage compressed =
            steamgriddb::artwork::loadCompressed(
                path, outW, outH, p.fill, p.focusX, p.focusY, p.activeZoom());
        if (compressed.blocks.empty()) {
            static constexpr int kCropW[] = {320, 192, 256, 720, 1280, 264, 460};
            static constexpr int kCropH[] = {490, 192, 256, 720, 720, 600, 215};
            for (int i = 0; i < 7; ++i) {
                if (kCropW[i] == outW && kCropH[i] == outH)
                    continue;
                compressed = steamgriddb::artwork::loadCompressed(
                    path, kCropW[i], kCropH[i], p.fill, p.focusX, p.focusY,
                    p.activeZoom());
                if (!compressed.blocks.empty())
                    break;
            }
        }
        // HOME tall/wide faces keep a fit BC7 even when this thumb wants a
        // different crop box. Prefer that over a UI-thread JPEG.
        if (compressed.blocks.empty())
            compressed = loadHomeBc7(path);
        steamgriddb::artwork::DecodedImage decoded;
        if (compressed.blocks.empty()) {
            decoded = steamgriddb::artwork::decode(
                path, outW, outH, p.fill, p.focusX, p.focusY, p.activeZoom(),
                /*writeCache=*/false);
            if (!decoded.rgba.empty()) {
                compressed = steamgriddb::artwork::compressRgba(
                    decoded.rgba.data(), decoded.width, decoded.height);
                if (!compressed.blocks.empty())
                    steamgriddb::artwork::persistCompressed(
                        path, outW, outH, p.fill, p.focusX, p.focusY, p.activeZoom(),
                        compressed);
            }
        }
        return uploadThumbFace(compressed, decoded);
    };

    settings::artwork::State state;
    state.titleId = titleId;
    {
        std::error_code ec;
        state.hasHero = std::filesystem::exists(SteamGridDbManager::heroPath(titleId), ec);
        ec.clear();
        state.hasWideHero = std::filesystem::exists(SteamGridDbManager::wideHeroPath(titleId), ec);
        state.squareHeroWide = SteamGridDbManager::squareHeroWide(titleId);
        ec.clear();
        state.hasLogo = std::filesystem::exists(SteamGridDbManager::logoPath(titleId), ec);
    }
    state.hasIcon = SteamGridDbManager::hasIcon(titleId);
    state.hasPoster = SteamGridDbManager::hasPoster(titleId);
    state.hasGridWide = SteamGridDbManager::hasGridWide(titleId);
    state.hasGridSquare = SteamGridDbManager::hasGridSquare(titleId);
    if (state.hasHero) state.heroThumb = loadRawThumb(SteamGridDbManager::heroPath(titleId));
    if (state.hasWideHero) state.wideHeroThumb = loadRawThumb(SteamGridDbManager::wideHeroPath(titleId));
    if (state.hasLogo) state.logoThumb = loadRawThumb(SteamGridDbManager::logoPath(titleId));
    state.hasRail = SteamGridDbManager::hasRail(titleId);
    state.hasRailPresentation = SteamGridDbManager::hasRailPresentation(titleId);
    if (state.hasRail || state.hasRailPresentation) {
        const std::string railSrc = SteamGridDbManager::railFacePath(titleId);
        if (!railSrc.empty()) {
            const auto p = state.hasRailPresentation
                ? SteamGridDbManager::railPresentation(titleId)
                : SteamGridDbManager::slotPresentation(
                      titleId, steamgriddb::slots::kSquareSmallCols,
                      steamgriddb::slots::kSquareSmallRows);
            const bool useCrop = state.hasRailPresentation
                || (!state.hasRail && SteamGridDbManager::hasSlotPresentation(
                        titleId, steamgriddb::slots::kSquareSmallCols,
                        steamgriddb::slots::kSquareSmallRows));
            state.railThumb = loadPresentedThumb(railSrc, 160, 160, p, useCrop);
        }
    }
    if (state.hasGridSquare) {
        const auto p = SteamGridDbManager::slotPresentation(
            titleId, steamgriddb::slots::kSquareSmallCols,
            steamgriddb::slots::kSquareSmallRows);
        state.squareThumb = loadPresentedThumb(
            SteamGridDbManager::gridSquarePath(titleId), 160, 160, p,
            SteamGridDbManager::hasSlotPresentation(
                titleId, steamgriddb::slots::kSquareSmallCols,
                steamgriddb::slots::kSquareSmallRows));
    } else if (state.hasIcon) {
        const auto p = SteamGridDbManager::slotPresentation(
            titleId, steamgriddb::slots::kSquareSmallCols,
            steamgriddb::slots::kSquareSmallRows);
        state.squareThumb = loadPresentedThumb(
            SteamGridDbManager::iconPath(titleId), 160, 160, p,
            SteamGridDbManager::hasSlotPresentation(
                titleId, steamgriddb::slots::kSquareSmallCols,
                steamgriddb::slots::kSquareSmallRows));
    }
    if (state.hasGridWide) {
        const auto p = SteamGridDbManager::slotPresentation(
            titleId, steamgriddb::slots::kWideCropCols,
            steamgriddb::slots::kWideCropRows);
        state.wideThumb = loadPresentedThumb(
            SteamGridDbManager::gridWidePath(titleId), 160, 80, p,
            SteamGridDbManager::hasSlotPresentation(
                titleId, steamgriddb::slots::kWideCropCols,
                steamgriddb::slots::kWideCropRows));
    }
    if (state.hasPoster) {
        const auto p = SteamGridDbManager::posterPresentation(titleId);
        // Single-row Poster crop — 2:3 preview.
        state.posterThumb = loadPresentedThumb(
            SteamGridDbManager::posterPath(titleId), 107, 160, p,
            SteamGridDbManager::hasPosterPresentation(titleId));
        if (!state.posterThumb)
            state.posterThumb = loadRawThumb(SteamGridDbManager::posterPath(titleId));
    }

    {
        namespace sl = steamgriddb::slots;
        state.currentSizeIndex = std::clamp(sizeIndex, 0, sl::kGameTileSizeCount - 1);
        const auto current = sl::spanForSizeIndex(state.currentSizeIndex);
        state.hasCurrentSlotPresentation =
            SteamGridDbManager::hasSlotPresentation(titleId, current.cols, current.rows);
        state.hasCurrentSlotOverride =
            SteamGridDbManager::hasSlotOverride(titleId, current.cols, current.rows);

        const auto tall = SteamGridDbManager::slotInfo(
            titleId, sl::kTallCropCols, sl::kTallCropRows);
        state.hasTallOverride = !tall.overridePath.empty();
        // Custom-row tall thumb: bake the *current* span so 1x2 matches HOME.
        const auto tallSpan =
            sl::familyForSpan(current.cols, current.rows) == sl::ArtFamily::Tall
                ? current
                : sl::TileSpan{sl::kTallCropCols, sl::kTallCropRows};
        const auto tallFace = sl::resolveSlotFace(titleId, tallSpan.cols, tallSpan.rows);
        if (!tallFace.path.empty()) {
            const int th = 160;
            const int tw = std::max(64, static_cast<int>(std::lround(
                160.0 * static_cast<double>(std::max(1, tallFace.width))
                / static_cast<double>(std::max(1, tallFace.height)))));
            state.tallOverrideThumb = loadPresentedThumb(
                tallFace.path, tw, th, tallFace.presentation, true);
        }
        // Custom-row wide thumb is this span's face: own override, else the
        // shared Wide Poster parent. Keep wideThumb as the parent row preview.
        if (sl::familyForSpan(current.cols, current.rows) == sl::ArtFamily::Wide) {
            const auto wideFace = sl::resolveSlotFace(titleId, current.cols, current.rows);
            if (!wideFace.path.empty()) {
                const int tw = 160;
                const int th = std::max(40, static_cast<int>(std::lround(
                    160.0 * static_cast<double>(std::max(1, wideFace.height))
                    / static_cast<double>(std::max(1, wideFace.width)))));
                state.wideFaceThumb = loadPresentedThumb(
                    wideFace.path, tw, th, wideFace.presentation, true);
            }
        }
        const auto large = SteamGridDbManager::slotInfo(
            titleId, sl::kSquareLargeCols, sl::kSquareLargeRows);
        state.hasSquare2x2 = !large.overridePath.empty();
        // Custom 2×2 thumb is the live tile face: own override, else the 1×1
        // art with this size's crop. Showing the raw 1×1 left the row on the
        // previous picture after a 2×2 crop or clear.
        if (current.cols == sl::kSquareLargeCols && current.rows == sl::kSquareLargeRows) {
            const std::string path = SteamGridDbManager::slotSourcePath(
                titleId, sl::kSquareLargeCols, sl::kSquareLargeRows);
            if (!path.empty()) {
                SteamGridDbManager::HeroPresentation p{};
                bool cropped = large.hasPresentation;
                if (cropped) {
                    p = large.presentation;
                } else if (SteamGridDbManager::hasSlotPresentation(
                               titleId, sl::kSquareSmallCols, sl::kSquareSmallRows)) {
                    cropped = true;
                    p = SteamGridDbManager::slotPresentation(
                        titleId, sl::kSquareSmallCols, sl::kSquareSmallRows);
                } else if (state.hasSquare2x2) {
                    cropped = true;
                    p.fill = true;
                }
                state.square2x2Thumb = loadPresentedThumb(path, 160, 160, p, cropped);
                if (!state.square2x2Thumb)
                    state.square2x2Thumb = loadRawThumb(path);
            }
        } else if (state.hasSquare2x2) {
            const auto p = large.presentation;
            state.square2x2Thumb = loadPresentedThumb(
                large.overridePath, 160, 160, p, large.hasPresentation);
            if (!state.square2x2Thumb)
                state.square2x2Thumb = loadRawThumb(large.overridePath);
        }
    }

    // Installed title icon so Icon never shows an empty slot.
    if (!state.squareThumb) {
        const auto bytes = AppListLoader::loadIconData(titleId, false, 1, 1);
        if (!bytes.empty()) {
            auto texture = std::make_unique<nxui::Texture>();
            if (texture->loadFromMemory(app().gpu(), app().renderer(),
                                        bytes.data(), bytes.size(), 160)) {
                state.systemIconThumb = texture.get();
                m_artworkThumbs.push_back(std::move(texture));
            }
        }
    }

    return state;
}

void WiiUMenuApp::fillFolderOptionsInfo(FolderOptionsScreen::FolderInfo& info,
                                        const switchu::folders::Folder& folder,
                                        std::uint64_t pseudo) {
    info.id = folder.id;
    info.name = folder.name;
    info.itemCount = static_cast<int>(folder.titleCount());
    info.colorIndex = folder.colorIndex;
    info.colorHue = folder.colorHue;
    info.colorSat = folder.colorSat;
    info.colorLight = folder.colorLight;
    info.gridColumns = folder.gridColumns;
    info.gridRows = folder.gridRows;
    info.styleIndex = folder.styleIndex >= 0
        ? switchu::folders::normalizeFolderStyle(folder.styleIndex)
        : switchu::folders::normalizeFolderStyle(m_config.folderStyle);
    info.defaultViewIndex = folder.defaultView >= 0
        ? std::clamp(folder.defaultView, 0, 2)
        : std::clamp(m_config.folderDefaultView, 0, 2);
    info.showCover = m_config.folderShowCover;
    info.cover = nullptr;
    const auto tile = gameGridSize(pseudo, AppLayoutMode::Grid);
    info.tileSizeIndex = steamgriddb::slots::sizeIndexForSpan(tile.columns, tile.rows);
    info.art = buildArtworkState(pseudo, info.tileSizeIndex);
    if (!info.art.hasGridSquare && !info.art.hasIcon && !info.art.squareThumb) {
        for (const std::uint64_t memberId : folder.titleIds) {
            if (memberId == 0)
                continue;
            const auto bytes = AppListLoader::loadIconData(memberId, false, 1, 1);
            if (bytes.empty())
                continue;
            auto texture = std::make_unique<nxui::Texture>();
            if (!texture->loadFromMemory(app().gpu(), app().renderer(),
                                         bytes.data(), bytes.size(), 160))
                continue;
            nxui::Texture* raw = texture.get();
            m_artworkThumbs.push_back(std::move(texture));
            info.art.systemIconThumb = raw;
            info.art.squareThumb = raw;
            break;
        }
    }
    info.overrideTitleHeroes = folder.overrideTitleHeroes && info.art.hasHero;
    info.sideRailPin = switchu::siderail::holdsTitle(m_sideRail, pseudo);
    info.memberCount = static_cast<int>(folder.titleCount());
    info.capacity = static_cast<int>(switchu::folders::maxFolderSlots(folder));
    info.folderFull = m_folderStore.isFolderFull(folder.id);
    m_folderOptionsCoverTitleId = resolveFolderCoverTitleId(
        folder, preferSingleRowPosters());
}

void WiiUMenuApp::refreshGameOptionsHeaderIcon(std::uint64_t titleId) {
    if (!m_gameOptions || titleId == 0)
        return;

    // The chip is a 1x1 face. Do not borrow Artwork-tab thumbs or the grid
    // streamer texture: both are released while the options panel stays open.
    app().gpu().waitIdle();
#ifdef NXUI_BACKEND_DEKO3D
    app().renderer().reclaimReleasedTextureSlotsAfterIdle();
#endif
    m_gameOptions->setGameIcon(nullptr);
    m_gameOptionsHeaderIcon.reset();

    auto adoptFile = [&](const std::string& path) -> bool {
        if (path.empty())
            return false;
        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
            return false;
        auto texture = std::make_unique<nxui::Texture>();
        steamgriddb::artwork::CompressedImage compressed;
        static constexpr int kFit[][2] = {
            {160, 160}, {192, 192}, {256, 256}, {320, 490},
            {512, 512}, {720, 720},
        };
        for (const auto& box : kFit) {
            compressed = steamgriddb::artwork::loadCompressedFit(path, box[0], box[1]);
            if (!compressed.blocks.empty())
                break;
        }
        if (compressed.blocks.empty()) {
            static constexpr int kFill[][2] = {
                {640, 360}, {1280, 720}, {720, 1280},
                {384, 192}, {460, 215}, {512, 512},
                {264, 600}, {640, 180},
            };
            for (const auto& box : kFill) {
                compressed = steamgriddb::artwork::loadCompressed(
                    path, box[0], box[1], true);
                if (!compressed.blocks.empty())
                    break;
                compressed = steamgriddb::artwork::loadCompressed(
                    path, box[0], box[1], false);
                if (!compressed.blocks.empty())
                    break;
            }
        }
        steamgriddb::artwork::DecodedImage decoded;
        if (compressed.blocks.empty()) {
            decoded = steamgriddb::artwork::decodeFit(path, 160, 160, /*writeCache=*/false);
            if (decoded.rgba.empty())
                return false;
            compressed = steamgriddb::artwork::compressRgba(
                decoded.rgba.data(), decoded.width, decoded.height);
            if (!compressed.blocks.empty())
                steamgriddb::artwork::persistCompressedFit(path, 160, 160, compressed);
        }
        const bool uploaded = (!compressed.blocks.empty()
            && steamgriddb::artwork::uploadCompressedFace(
                *texture, app().gpu(), app().renderer(), compressed))
            || (!decoded.rgba.empty()
                && texture->loadFromPixels(app().gpu(), app().renderer(),
                                           decoded.rgba.data(), decoded.width,
                                           decoded.height));
        if (!uploaded)
            return false;
        m_gameOptionsHeaderIcon = std::move(texture);
        m_gameOptions->setGameIcon(m_gameOptionsHeaderIcon.get());
        return true;
    };

    if (m_gameOptions->railArtwork()) {
        if (nxui::Texture* tinted = sideRailTintedTitleFace(titleId)) {
            m_gameOptions->setGameIcon(tinted);
            return;
        }
        if (SteamGridDbManager::hasRail(titleId)
            && adoptFile(SteamGridDbManager::railFacePath(titleId)))
            return;
    }

    if (SteamGridDbManager::hasGridSquare(titleId)
        && adoptFile(SteamGridDbManager::gridSquarePath(titleId)))
        return;
    if (SteamGridDbManager::hasIcon(titleId)
        && adoptFile(SteamGridDbManager::iconPath(titleId)))
        return;

    if (!isFolderTitleId(titleId) && !switchu::siderail::isSystemTitleId(titleId)) {
        const auto bytes = AppListLoader::loadIconData(titleId, false, 1, 1);
        if (!bytes.empty()) {
            auto texture = std::make_unique<nxui::Texture>();
            if (texture->loadFromMemory(app().gpu(), app().renderer(),
                                        bytes.data(), bytes.size(), 160)) {
                m_gameOptionsHeaderIcon = std::move(texture);
                m_gameOptions->setGameIcon(m_gameOptionsHeaderIcon.get());
                return;
            }
        }
    }

    if (switchu::siderail::isSystemTitleId(titleId)) {
        const auto sys = switchu::siderail::systemIdFromTitleId(titleId);
        m_gameOptions->setGameIcon(m_sidebar.systemIcon(sys));
        return;
    }
    if (isFolderTitleId(titleId)) {
        m_folderCoverCache.erase(titleId);
        m_gameOptions->setGameIcon(folderCoverTexture(titleId));
    }
}

void WiiUMenuApp::refreshArtworkOptions(std::uint64_t titleId) {
    if (isFolderTitleId(titleId)) {
        if (m_folderOptions && m_folderOptions->isActive() && m_folderOptionsId != 0
            && folderIdFromTitleId(titleId) == m_folderOptionsId) {
            if (const auto* folder = m_folderStore.find(m_folderOptionsId)) {
                FolderOptionsScreen::FolderInfo info;
                fillFolderOptionsInfo(info, *folder, titleId);
                refreshFolderOptionsHeaderIcon();
                info.cover = m_folderOptionsHeaderIcon.get();
                m_folderOptions->refreshArtwork(info.art, info.tileSizeIndex);
                m_folderOptions->setCoverTexture(m_folderOptionsHeaderIcon.get());
            }
        }
        return;
    }
    if (m_gameOptions && m_gameOptions->isActive() && m_gameOptionsTitleId == titleId) {
        const auto size = gameGridSize(titleId, AppLayoutMode::Grid);
        const auto art = buildArtworkState(
            titleId, steamgriddb::slots::sizeIndexForSpan(size.columns, size.rows));
        m_gameOptions->refreshArtwork(art);
        // Header chip must track Icon apply/clear immediately (system ids are
        // above the folder prefix, so the old <kFolderTitleIdPrefix path skipped them).
        refreshGameOptionsHeaderIcon(titleId);
    }
}

void WiiUMenuApp::onArtworkCropSaved(std::uint64_t titleId, bool posterPresentation,
                                    bool railPresentation) {
    if (m_steamGridDbBackdrop)
        m_steamGridDbBackdrop->invalidateArtworkCaches();
    showFocusedSteamGridDbArtwork(true);

    if (railPresentation) {
        m_sideRailTitleIcons.erase(titleId);
        m_sideRailTitleContrastMasks.erase(titleId);
        m_sideRailTitleIconKeys.erase(titleId);
        syncSideRailTitleIcons();
        refreshArtworkOptions(titleId);
        showArtworkToast(nxui::I18n::instance().tr(
            "game.artwork.crop_saved", "Crop saved."), 2.6f);
        return;
    }

    if (posterPresentation) {
        // Single-row Poster crop — leave tall/wide gameArtwork caches alone so
        // grid faces stay warm and we avoid a 400x600 SD rewrite on save.
        if (m_grid && titleId != 0 && titleId < kFolderTitleIdPrefix) {
            m_folderCoverCache.erase(titleId);
            streamerReloadTitle(titleId, m_grid->currentPage(),
                                       m_grid->iconsPerPage(),
                                       app().gpu(), app().renderer(),
                                       m_grid->allIcons());
        }
    } else {
        m_gameArtwork.erase(titleId);
        const auto size = gameGridSize(titleId, AppLayoutMode::Grid);
        if (switchu::widgets::isLandscapeWideGameTile(size)
            || switchu::widgets::isTallPosterGameTile(size))
            ensureGameArtwork(titleId);
        if (m_grid && titleId != 0 && titleId < kFolderTitleIdPrefix) {
            m_folderCoverCache.erase(titleId);
            streamerReloadTitle(titleId, m_grid->currentPage(),
                                       m_grid->iconsPerPage(),
                                       app().gpu(), app().renderer(),
                                       m_grid->allIcons());
        }
    }
    if (switchu::siderail::holdsTitle(m_sideRail, titleId)
        && !SteamGridDbManager::hasRail(titleId)) {
        m_sideRailTitleIcons.erase(titleId);
        m_sideRailTitleContrastMasks.erase(titleId);
        m_sideRailTitleIconKeys.erase(titleId);
        syncSideRailTitleIcons();
    }
    refreshArtworkOptions(titleId);
    showArtworkToast(nxui::I18n::instance().tr(
        "game.artwork.crop_saved", "Crop saved."), 2.6f);
}

void WiiUMenuApp::openSteamGridDbPicker(const ArtTarget& target,
                                        const std::string& requestedQuery) {
    if (!m_gameOptions || m_gameOptionsTitleId == 0) return;
    std::string title;
    std::string defaultQuery;
    for (const auto& appEntry : m_allApps) {
        if (appEntry.titleId == m_gameOptionsTitleId) {
            title = appEntry.title;
            defaultQuery = appEntry.steamGridDbTitle();
            break;
        }
    }
    // Prefer an explicit query, else the per-title saved search, else the
    // English/display title — so Hero/Logo/Icon/Poster share one search.
    std::string query = requestedQuery;
    if (query.empty())
        query = SteamGridDbManager::savedSearchQuery(m_gameOptionsTitleId);
    if (query.empty())
        query = defaultQuery;
    openSteamGridDbPickerForTitle(m_gameOptionsTitleId, title, target, query);
}

void WiiUMenuApp::openSteamGridDbPickerForTitle(std::uint64_t titleId,
                                                const std::string& title,
                                                const ArtTarget& target,
                                                const std::string& requestedQuery) {
    if (titleId == 0 || !m_steamGridDbPicker) return;
    const SteamGridDbManager::ArtworkKind managerKind =
        target.kind == SteamGridDbManager::ArtworkKind::None
            ? SteamGridDbManager::ArtworkKind::Hero
            : target.kind;

    // Apply / scrape still block; an in-flight browse is abandoned so X Search
    // from inside a match folder can always return to a fresh top-level list.
    if (m_steamGridDbApplyFuture.valid() || m_steamGridDb.running()) {
        showArtworkToast(nxui::I18n::instance().tr(
            "settings.steamgriddb.already_running",
            "A SteamGridDB operation is already running."), 2.6f);
        return;
    }
    std::string query = requestedQuery;
    if (query.empty())
        query = SteamGridDbManager::savedSearchQuery(titleId);
    if (query.empty())
        query = title;
    if (!query.empty())
        SteamGridDbManager::saveSearchQuery(titleId, query);

    ++m_steamGridDbBrowseGeneration;
    m_steamGridDbBrowseFutureGeneration = m_steamGridDbBrowseGeneration;
    // Park any in-flight browse so X Search from a match folder can start a
    // fresh top-level list without blocking the UI thread on the old request.
    if (m_steamGridDbBrowseFuture.valid())
        m_steamGridDbRetiredBrowses.push_back(std::move(m_steamGridDbBrowseFuture));
    m_gameOptionsTitleId = titleId;
    if (m_overlayLayer) {
        m_overlayLayer->removeChild(m_steamGridDbPicker.get());
        m_overlayLayer->addChild(m_steamGridDbPicker);
    }
    // Side-rail Icon Files → icons/; grid (or non-Icon) → artwork/.
    std::optional<std::string> filesRoot;
    if ((managerKind == SteamGridDbManager::ArtworkKind::Icon
         || managerKind == SteamGridDbManager::ArtworkKind::Rail)
        && (switchu::siderail::isSystemTitleId(titleId)
            || switchu::siderail::holdsTitle(m_sideRail, titleId)
            || managerKind == SteamGridDbManager::ArtworkKind::Rail)) {
        filesRoot = steamgriddb::local::kLocalIconsRoot;
    } else {
        filesRoot = steamgriddb::local::kLocalArtworkRoot;
    }
    // Top-level browse — never preserve a drilled-in game folder.
    m_steamGridDbPicker->setSteamGridDbAvailable(!m_config.steamGridDbApiKey.empty());
    m_steamGridDbPicker->showLoading(titleId, title, query, managerKind, false,
                                     std::nullopt, target.cols, target.rows,
                                     filesRoot);
    focusManager().setFocus(m_steamGridDbPicker.get());
    if (m_steamGridDbPicker->source() == SteamGridDbPickerScreen::Source::SteamGridDb)
        startSteamGridDbBrowse(managerKind);
}

void WiiUMenuApp::startSteamGridDbBrowse(SteamGridDbManager::ArtworkKind kind) {
    if (!m_steamGridDbPicker || !m_steamGridDbPicker->isActive()) return;
    auto& i18n = nxui::I18n::instance();
    if (m_config.steamGridDbApiKey.empty()) {
        m_steamGridDbPicker->setMessage(
            i18n.tr("settings.steamgriddb.need_key", "Configure an API key first."), false);
        return;
    }
    if (m_steamGridDbApplyFuture.valid() || m_steamGridDb.running()) {
        m_steamGridDbPicker->setMessage(i18n.tr(
            "settings.steamgriddb.already_running",
            "A SteamGridDB operation is already running."), false);
        return;
    }
    const std::uint64_t titleId = m_steamGridDbPicker->titleId();
    const std::string title = m_steamGridDbPicker->title();
    std::string query = m_steamGridDbPicker->query();
    if (query.empty())
        query = SteamGridDbManager::savedSearchQuery(titleId);
    if (query.empty())
        query = title;
    if (query.empty()) {
        m_steamGridDbPicker->setMessage(
            i18n.tr("settings.steamgriddb.need_query", "Enter a search name first."), false);
        return;
    }
    SteamGridDbManager::saveSearchQuery(titleId, query);
    ++m_steamGridDbBrowseGeneration;
    m_steamGridDbBrowseFutureGeneration = m_steamGridDbBrowseGeneration;
    if (m_steamGridDbBrowseFuture.valid())
        m_steamGridDbRetiredBrowses.push_back(std::move(m_steamGridDbBrowseFuture));
    m_steamGridDbBrowseFuture = std::async(std::launch::async,
        [apiKey = m_config.steamGridDbApiKey, titleId, title, query, kind]() {
            return SteamGridDbManager::browse(apiKey, titleId, title, query, kind);
        });
}

void WiiUMenuApp::clearSteamGridDbArtwork(std::uint64_t titleId, const ArtTarget& target) {
    if (titleId == 0) return;
    using Kind = SteamGridDbManager::ArtworkKind;
    // A slot clear affects the family's HOME faces like clearing its parent would.
    const Kind managerKind = target.slot()
        ? steamgriddb::slots::parentKindForSpan(target.cols, target.rows)
        : target.kind;

    bool removed = false;
    if (target.kind == Kind::Rail) {
        removed = SteamGridDbManager::clearArtwork(titleId, Kind::Rail);
        if (SteamGridDbManager::hasRailPresentation(titleId)) {
            SteamGridDbManager::clearRailPresentation(titleId);
            removed = true;
        }
    } else if (target.slot()) {
        const bool hadOverride =
            SteamGridDbManager::hasSlotOverride(titleId, target.cols, target.rows);
        const bool hadPresentation =
            SteamGridDbManager::hasSlotPresentation(titleId, target.cols, target.rows);
        if (hadOverride || hadPresentation) {
            // clearSlotOverride drops the span entry, including its crop.
            SteamGridDbManager::clearSlotOverride(titleId, target.cols, target.rows);
            if (SteamGridDbManager::hasSlotPresentation(titleId, target.cols, target.rows))
                SteamGridDbManager::clearSlotPresentation(titleId, target.cols, target.rows);
            removed = true;
        }
    } else {
        removed = SteamGridDbManager::clearArtwork(titleId, managerKind);
        // Icon row = the 1x1 face: drop the square cover that would shadow it too.
        if (managerKind == Kind::Icon
            && SteamGridDbManager::clearArtwork(titleId, Kind::GridSquare))
            removed = true;
    }
    auto& i18n = nxui::I18n::instance();
    const std::string msg = removed
        ? i18n.tr("game.steamgriddb.cleared", "Artwork cleared.")
        : i18n.tr("game.steamgriddb.nothing_to_clear", "No artwork to clear.");

    if (managerKind == Kind::Rail) {
        m_sideRailTitleIcons.erase(titleId);
        m_sideRailTitleContrastMasks.erase(titleId);
        m_sideRailTitleIconKeys.erase(titleId);
        syncSideRailTitleIcons();
        refreshArtworkOptions(titleId);
    } else if ((managerKind == Kind::Icon || managerKind == Kind::GridSquare
         || managerKind == Kind::Poster) && m_grid) {
        m_folderCoverCache.erase(titleId);
        m_folderPeekCache.erase(titleId);
        m_folderPeekBorrowed.erase(titleId);
        // System ids are 0xF3… and sit above the folder prefix 0xF1….
        const bool isFolderArt = isFolderTitleId(titleId);
        const bool isSystemArt = switchu::siderail::isSystemTitleId(titleId);
        if (isFolderArt)
            invalidateFolderPeekComposite(folderIdFromTitleId(titleId));
        else if (!isSystemArt)
            invalidateFolderPeekCompositesForTitle(titleId);
        const bool preferPoster = preferSingleRowPosters();
        if (managerKind == Kind::Poster) {
            for (const auto& icon : m_grid->allIcons()) {
                if (!icon || icon->titleId() != titleId) continue;
                // Folders stay tall in single-row poster mode even without art.
                if (icon->entryKind() == GridEntryKind::Folder) {
                    icon->setPosterFrame(preferPoster);
                } else {
                    const int cols = icon->gridSpanColumns();
                    const int rows = icon->gridSpanRows();
                    const bool tallPosterTile =
                        switchu::widgets::isTallPosterGameTile(cols, rows);
                    // Clearing Poster must not flatten a tall tile that still
                    // has a span override / remaining face art.
                    icon->setPosterFrame(
                        tallPosterTile
                            ? steamgriddb::slots::hasFaceArt(titleId, cols, rows)
                            : (preferPoster
                               && SteamGridDbManager::hasPoster(titleId)));
                }
            }
            m_grid->invalidateLineLayout();
        }
        if (!isFolderArt && !isSystemArt) {
            streamerReloadTitle(titleId, m_grid->currentPage(),
                                       m_grid->iconsPerPage(),
                                       app().gpu(), app().renderer(), m_grid->allIcons());
        }
        applyFolderCoversToIcons();
        if (isSystemArt
            || switchu::siderail::holdsTitle(m_sideRail, titleId)) {
            app().gpu().waitIdle();
            m_sideRailTitleIcons.erase(titleId);
            m_sideRailTitleContrastMasks.erase(titleId);
            m_sideRailTitleIconKeys.erase(titleId);
            // Pack reload rebinds glyphs + WebP anims, then sync puts back any
            // remaining custom faces on the other system buttons.
            if (isSystemArt)
                reloadSidebarIcons();
            else
                syncSideRailTitleIcons();
        }
        // Header / Artwork thumbs (includes system pack-glyph fallback).
        if (!isFolderArt)
            refreshArtworkOptions(titleId);
    }
    if (managerKind == Kind::GridWide || managerKind == Kind::Hero
        || managerKind == Kind::Logo || managerKind == Kind::Poster) {
        if (m_grid) {
            for (const auto& icon : m_grid->allIcons()) {
                if (!icon || icon->titleId() != titleId) continue;
                icon->setWideGameTextures(nullptr, nullptr);
                icon->setTallGamePoster(nullptr);
            }
        }
        app().gpu().waitIdle();
        m_gameArtwork.erase(titleId);
        const auto size = gameGridSize(titleId, AppLayoutMode::Grid);
        if (switchu::widgets::isLandscapeWideGameTile(size)
            || switchu::widgets::isTallPosterGameTile(size))
            ensureGameArtwork(titleId, /*forceReload=*/true);
    }
    if (isFolderTitleId(titleId)) {
        if (managerKind == Kind::Hero && !target.slot()) {
            SteamGridDbManager::clearHeroPresentation(titleId);
            if (m_folderStore.setOverrideTitleHeroes(folderIdFromTitleId(titleId), false))
                saveFoldersOrReport("folder_hero_clear");
        }
        if (m_openFolderId == 0)
            applyDisplayModel(buildRootFolderModel(), titleId, false);
        else
            applyFolderCoversToIcons();
    }
    showFocusedSteamGridDbArtwork(true);
    m_audio.playSfx(removed ? Sfx::ConfirmPositive : Sfx::ModalHide);
    refreshArtworkOptions(titleId);
    showArtworkToast(msg, 2.6f);
}

void WiiUMenuApp::requestClearSteamGridDbArtwork(std::uint64_t titleId,
                                                 const ArtTarget& target) {
    // Clear is immediate: no confirm dialog.
    clearSteamGridDbArtwork(titleId, target);
}

void WiiUMenuApp::applyLocalArtwork(const std::string& path) {
    if (!m_steamGridDbPicker || !m_steamGridDbPicker->isActive()) return;
    auto& i18n = nxui::I18n::instance();
    if (m_steamGridDbApplyFuture.valid() || m_steamGridDb.running()) {
        m_steamGridDbPicker->setMessage(i18n.tr(
            "settings.steamgriddb.already_running",
            "A SteamGridDB operation is already running."), false);
        return;
    }
    const std::uint64_t titleId = m_steamGridDbPicker->titleId();
    auto kind = m_steamGridDbPicker->artworkKind();
    if (m_steamGridDbPicker->destKind() == SteamGridDbManager::ArtworkKind::Rail)
        kind = SteamGridDbManager::ArtworkKind::Rail;
    const int cols = m_steamGridDbPicker->slotCols();
    const int rows = m_steamGridDbPicker->slotRows();
    SteamGridDbManager::saveLastArtSource(titleId, "local");

    auto progress = std::make_shared<SteamGridDbApplyProgressShared>();
    progress->message = i18n.tr("game.artwork.local_applying", "Applying local file...");
    m_steamGridDbApplyProgress = progress;
    m_steamGridDbApplyProgressUiRevision = 0;
    if (m_progressDialog) {
        m_progressDialog->setTheme(&m_theme);
        m_progressDialog->setCancellable(true, [this]() {
            cancelSteamGridDbApply();
        });
        raiseProgressDialogAboveOverlays();
        m_progressDialog->show(i18n.tr("game.artwork.local_title", "Applying artwork"),
                               progress->message, 0.f);
        focusManager().setFocus(m_progressDialog.get());
    }
    m_steamGridDbApplyFuture = std::async(std::launch::async,
        [titleId, kind, cols, rows, path, progress]() {
            return SteamGridDbManager::applyLocalFile(
                titleId, path, kind, cols, rows,
                [progress](const std::string& message, float value) {
                    std::lock_guard<std::mutex> lock(progress->mutex);
                    progress->message = message;
                    progress->progress01 = value;
                    ++progress->revision;
                },
                [progress]() { return progress->cancelRequested.load(); });
        });
}

void WiiUMenuApp::editSteamGridDbPickerQuery() {
    if (!m_steamGridDbPicker || !m_steamGridDbPicker->isActive()) return;
    if (m_steamGridDbPicker->source() != SteamGridDbPickerScreen::Source::SteamGridDb)
        return;
    ArtTarget target;
    target.kind = m_steamGridDbPicker->destKind() == SteamGridDbManager::ArtworkKind::Rail
        ? SteamGridDbManager::ArtworkKind::Rail
        : m_steamGridDbPicker->artworkKind();
    target.cols = m_steamGridDbPicker->slotCols();
    target.rows = m_steamGridDbPicker->slotRows();
    const std::uint64_t titleId = m_steamGridDbPicker->titleId();
    const std::string title = m_steamGridDbPicker->title();
    // Prefer the picker's live search string (survives match-folder drill-in).
    const std::string initial = !m_steamGridDbPicker->query().empty()
        ? m_steamGridDbPicker->query()
        : SteamGridDbManager::savedSearchQuery(titleId);
    requestTextEntry("SteamGridDB",
        nxui::I18n::instance().tr("settings.steamgriddb.search_name", "Search name"),
        initial,
        128, false, [this, target, titleId, title](const std::string& value) {
            if (value.empty() || titleId == 0)
                return;
            SteamGridDbManager::saveSearchQuery(titleId, value);
            // Always top-level browse — exits any match folder and refreshes the list.
            openSteamGridDbPickerForTitle(titleId, title, target, value);
        });
}

void WiiUMenuApp::applySteamGridDbCandidate(
    const SteamGridDbManager::BrowseResult& browse,
    const SteamGridDbManager::Candidate& candidate) {
    if (m_steamGridDbApplyFuture.valid() || m_steamGridDb.running()) return;
    auto progress = std::make_shared<SteamGridDbApplyProgressShared>();
    progress->message = nxui::I18n::instance().tr(
        "settings.steamgriddb.download_start", "Starting download...");
    m_steamGridDbApplyProgress = progress;
    m_steamGridDbApplyProgressUiRevision = 0;
    if (m_progressDialog) {
        m_progressDialog->setTheme(&m_theme);
        m_progressDialog->setCancellable(true, [this]() {
            cancelSteamGridDbApply();
        });
        raiseProgressDialogAboveOverlays();
        m_progressDialog->show(nxui::I18n::instance().tr(
            "settings.steamgriddb.download_title", "Downloading artwork"),
            progress->message, 0.f);
        focusManager().setFocus(m_progressDialog.get());
    }

    // Customize wallpaper: download Hero art into the pending slot (not title cache).
    if (m_customizePendingSlot >= 0) {
        const int slotIndex = m_customizePendingSlot;
        m_steamGridDbApplyFuture = std::async(std::launch::async,
            [candidate, progress, slotIndex]() {
                SteamGridDbManager::ApplyResult result;
                result.kind = SteamGridDbManager::ArtworkKind::Hero;
                auto aborted = [&]() {
                    return progress->cancelRequested.load();
                };
                try {
                    if (aborted()) {
                        result.cancelled = true;
                        result.message = "Cancelled";
                        return result;
                    }
                    if (candidate.url.empty())
                        throw std::runtime_error(nxui::I18n::instance().tr(
                            "settings.steamgriddb.error_download_failed",
                            "Artwork download failed"));
                    if (progress) {
                        std::lock_guard<std::mutex> lock(progress->mutex);
                        progress->message = nxui::I18n::instance().tr(
                            "settings.steamgriddb.downloading_wallpaper",
                            "Downloading wallpaper...");
                        progress->progress01 = 0.05f;
                        ++progress->revision;
                    }
                    auto downloadProgress = [&](std::uint64_t downloaded,
                                                std::uint64_t total) {
                        if (!progress) return;
                        const float network = total > 0
                            ? std::clamp(static_cast<float>(downloaded)
                                             / static_cast<float>(total),
                                         0.f, 1.f)
                            : 0.f;
                        std::lock_guard<std::mutex> lock(progress->mutex);
                        progress->message = nxui::I18n::instance().tr(
                            "settings.steamgriddb.downloading_wallpaper",
                            "Downloading wallpaper...");
                        progress->progress01 = 0.05f + network * 0.85f;
                        ++progress->revision;
                    };
                    auto bytes = themeshop::http::getBytes(
                        candidate.url, {}, downloadProgress, aborted,
                        /*allowParallel=*/true);
                    if (aborted()) {
                        result.cancelled = true;
                        result.message = "Cancelled";
                        return result;
                    }
                    const auto slot =
                        static_cast<themeshop::customize::WallpaperSlot>(
                            std::clamp(slotIndex, 0, 3));
                    if (bytes.empty()
                        || !themeshop::customize::importImageBytes(slot, bytes))
                        throw std::runtime_error(nxui::I18n::instance().tr(
                            "themeshop.customize.wallpaper_save_failed",
                            "Couldn't save wallpaper"));
                    result.success = true;
                    result.message = nxui::I18n::instance().tr(
                        "themeshop.customize.wallpaper_applied", "Wallpaper applied");
                    if (progress) {
                        std::lock_guard<std::mutex> lock(progress->mutex);
                        progress->message = result.message;
                        progress->progress01 = 1.f;
                        ++progress->revision;
                    }
                } catch (const std::exception& ex) {
                    result.success = false;
                    result.message = ex.what();
                } catch (...) {
                    result.success = false;
                    result.message = nxui::I18n::instance().tr(
                        "themeshop.customize.wallpaper_apply_failed",
                        "Couldn't apply wallpaper");
                }
                return result;
            });
        return;
    }

    const int slotCols = m_steamGridDbPicker ? m_steamGridDbPicker->slotCols() : 0;
    const int slotRows = m_steamGridDbPicker ? m_steamGridDbPicker->slotRows() : 0;
    SteamGridDbManager::BrowseResult applyBrowse = browse;
    if (m_steamGridDbPicker
        && m_steamGridDbPicker->destKind() == SteamGridDbManager::ArtworkKind::Rail)
        applyBrowse.kind = SteamGridDbManager::ArtworkKind::Rail;
    m_steamGridDbApplyFuture = std::async(std::launch::async,
        [applyBrowse, candidate, progress, slotCols, slotRows]() {
        return SteamGridDbManager::applyCandidate(
            applyBrowse, candidate,
            [progress](const std::string& message, float value) {
                std::lock_guard<std::mutex> lock(progress->mutex);
                progress->message = message;
                progress->progress01 = value;
                ++progress->revision;
            },
            [progress]() {
                return progress->cancelRequested.load();
            },
            slotCols, slotRows);
    });
}

void WiiUMenuApp::syncSteamGridDb() {
    for (auto it = m_steamGridDbRetiredBrowses.begin();
         it != m_steamGridDbRetiredBrowses.end();) {
        if (it->valid()
            && it->wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            it->get(); // discard abandoned browse
            it = m_steamGridDbRetiredBrowses.erase(it);
        } else {
            ++it;
        }
    }
    if (m_steamGridDbBrowseFuture.valid()
        && m_steamGridDbBrowseFuture.wait_for(std::chrono::seconds(0))
            == std::future_status::ready) {
        const std::uint64_t futureGen = m_steamGridDbBrowseFutureGeneration;
        auto result = m_steamGridDbBrowseFuture.get();
        // Abandon results from a browse that X Search already replaced.
        if (futureGen != m_steamGridDbBrowseGeneration)
            return;
        if (m_steamGridDbPicker && m_steamGridDbPicker->isActive()
            && m_steamGridDbPicker->titleId() == result.titleId) {
            if (result.query.empty())
                result.query = m_steamGridDbPicker->query();
            m_steamGridDbPicker->setResult(std::move(result));
            focusManager().setFocus(m_steamGridDbPicker.get());
        }
    }
    if (m_steamGridDbApplyProgress) {
        std::string message;
        float progress01 = 0.f;
        std::uint64_t revision = 0;
        {
            std::lock_guard<std::mutex> lock(m_steamGridDbApplyProgress->mutex);
            message = m_steamGridDbApplyProgress->message;
            progress01 = m_steamGridDbApplyProgress->progress01;
            revision = m_steamGridDbApplyProgress->revision;
        }
        if (revision != m_steamGridDbApplyProgressUiRevision && m_progressDialog) {
            m_steamGridDbApplyProgressUiRevision = revision;
            m_progressDialog->updateState(message, progress01);
        }
        if (m_progressDialog && m_progressDialog->isActive()) {
            raiseProgressDialogAboveOverlays();
            if (focusManager().current() != m_progressDialog.get())
                focusManager().setFocus(m_progressDialog.get());
        }
    }
    if (m_steamGridDbApplyFuture.valid()
        && m_steamGridDbApplyFuture.wait_for(std::chrono::seconds(0))
            == std::future_status::ready) {
        const auto result = m_steamGridDbApplyFuture.get();
        if (m_customizePendingSlot >= 0) {
            const int slotIndex = m_customizePendingSlot;
            m_customizePendingSlot = -1;
            if (m_progressDialog) m_progressDialog->hide();
            m_steamGridDbApplyProgress.reset();
            m_steamGridDbApplyProgressUiRevision = 0;
            if (result.success) {
                if (!m_config.customizeBackgroundOverride) {
                    m_config.customizeBackgroundOverride = true;
                    m_config.save();
                    if (m_themeShop)
                        m_themeShop->setCustomizeBackgroundOverrideState(true);
                }
                invalidateCustomizeWallpaperThumbs();
                m_forceThemeResourceReload = true;
                rebuildThemeFromColors();
                syncLockCustomizeWallpaper();
                refreshCustomizeThemeShopState();
                if (m_themeShop)
                    m_themeShop->rebuildCurrentTab();
                if (m_steamGridDbPicker && m_steamGridDbPicker->isActive())
                    m_steamGridDbPicker->hide();
                if (m_themeShop && m_themeShop->isActive())
                    focusManager().setFocus(m_themeShop.get());
            } else if (result.cancelled) {
                if (m_steamGridDbPicker && m_steamGridDbPicker->isActive()) {
                    m_steamGridDbPicker->setMessage(
                        nxui::I18n::instance().tr(
                            "settings.steamgriddb.cancelled",
                            "Artwork download cancelled."),
                        false);
                    focusManager().setFocus(m_steamGridDbPicker.get());
                }
            } else if (m_steamGridDbPicker && m_steamGridDbPicker->isActive()) {
                m_steamGridDbPicker->setMessage(
                    result.message.empty()
                        ? nxui::I18n::instance().tr(
                              "themeshop.customize.wallpaper_apply_failed",
                              "Couldn't apply wallpaper")
                        : result.message,
                    false);
                focusManager().setFocus(m_steamGridDbPicker.get());
            }
            (void)slotIndex;
        } else if (result.success) {
            // Wide tiles and recent widgets can still be referenced by frames
            // already submitted to deko3d. Drain them before destroying their
            // old textures after a manual artwork replacement.
            DebugLog::log("[steamgriddb-ui] draining GPU before replacing artwork title=%016lX",
                          static_cast<unsigned long>(result.titleId));
            if (m_grid) {
                for (const auto& icon : m_grid->allIcons()) {
                    if (!icon || icon->titleId() != result.titleId) continue;
                    icon->setWideGameTextures(nullptr, nullptr);
                    icon->setTallGamePoster(nullptr);
                }
            }
            app().gpu().waitIdle();
#ifdef NXUI_BACKEND_DEKO3D
            app().renderer().reclaimReleasedTextureSlotsAfterIdle();
#endif
            m_gameArtwork.erase(result.titleId);
            if (m_recentWidgetAssetTitleId == result.titleId) {
                m_recentWidgetAssetTitleId = 0;
                m_recentWidgetHero.reset();
                m_recentWidgetLogo.reset();
                m_recentWidgetIcon.reset();
            }
            if ((result.kind == SteamGridDbManager::ArtworkKind::Icon
                 || result.kind == SteamGridDbManager::ArtworkKind::GridSquare
                 || result.kind == SteamGridDbManager::ArtworkKind::Poster) && m_grid) {
                m_folderCoverCache.erase(result.titleId);
                m_folderPeekCache.erase(result.titleId);
                m_folderPeekBorrowed.erase(result.titleId);
                const bool preferPoster = preferSingleRowPosters();
                const bool isFolderArt = result.titleId >= kFolderTitleIdPrefix;
                for (const auto& icon : m_grid->allIcons()) {
                    if (!icon || icon->titleId() != result.titleId) continue;
                    const int cols = icon->gridSpanColumns();
                    const int rows = icon->gridSpanRows();
                    const bool tallPosterTile =
                        switchu::widgets::isTallPosterGameTile(cols, rows);
                    const bool posterFrame = tallPosterTile
                        ? steamgriddb::slots::hasFaceArt(result.titleId, cols, rows)
                        : (preferPoster
                           && SteamGridDbManager::hasPoster(result.titleId));
                    if (icon->entryKind() == GridEntryKind::Folder
                        || icon->entryKind() == GridEntryKind::Application)
                        icon->setPosterFrame(posterFrame);
                    break;
                }
                m_grid->invalidateLineLayout();
                if (!isFolderArt) {
                    streamerReloadTitle(result.titleId, m_grid->currentPage(),
                                               m_grid->iconsPerPage(), app().gpu(),
                                               app().renderer(), m_grid->allIcons());
                }
                // Folder custom icon/poster: refresh cover tiles (+ enable Show
                // cover when applying an icon so grid/cover styles can use it).
                if (isFolderArt) {
                    if (result.kind == SteamGridDbManager::ArtworkKind::Icon
                        && !m_config.folderShowCover) {
                        m_config.folderShowCover = true;
                        if (m_configSaveFuture.valid())
                            m_configSaveFuture.wait();
                        m_configSaveFuture = m_threadPool.submit([config = m_config]() {
                            config.save();
                        });
                    }
                    if (m_openFolderId == 0)
                        applyDisplayModel(buildRootFolderModel(), result.titleId, false);
                    else
                        applyFolderCoversToIcons();
                    refreshArtworkOptions(result.titleId);
                } else {
                    invalidateFolderPeekCompositesForTitle(result.titleId);
                    applyFolderCoversToIcons();
                }
            } else {
                showFocusedSteamGridDbArtwork(true);
                if (result.titleId >= kFolderTitleIdPrefix)
                    refreshArtworkOptions(result.titleId);
            }
            if (result.kind == SteamGridDbManager::ArtworkKind::GridWide
                || result.kind == SteamGridDbManager::ArtworkKind::Hero
                || result.kind == SteamGridDbManager::ArtworkKind::WideHero
                || result.kind == SteamGridDbManager::ArtworkKind::Logo
                || result.kind == SteamGridDbManager::ArtworkKind::Poster) {
                if (m_grid) {
                    for (const auto& icon : m_grid->allIcons()) {
                        if (!icon || icon->titleId() != result.titleId) continue;
                        icon->setWideGameTextures(nullptr, nullptr);
                        icon->setTallGamePoster(nullptr);
                    }
                }
                app().gpu().waitIdle();
                m_gameArtwork.erase(result.titleId);
                const auto size = gameGridSize(result.titleId, AppLayoutMode::Grid);
                if (switchu::widgets::isLandscapeWideGameTile(size)
                    || switchu::widgets::isTallPosterGameTile(size))
                    ensureGameArtwork(result.titleId, /*forceReload=*/true);
            }
            if (result.kind != SteamGridDbManager::ArtworkKind::Rail
                && m_grid && m_openFolderId == 0 &&
                gameGridSize(result.titleId, AppLayoutMode::Grid) !=
                    switchu::widgets::WidgetSize{1, 1})
                applyDisplayModel(buildRootFolderModel(), result.titleId, false);
            // Folder faces: drop peeks once poster / poster-wide is present and
            // attach game-artwork when the decode finishes.
            if (m_grid && result.titleId >= kFolderTitleIdPrefix)
                applyFolderCoversToIcons();
            if (m_gameOptions && m_gameOptions->isActive()
                && m_gameOptionsTitleId == result.titleId) {
                // Updates Artwork rows + header chip (system + title).
                refreshArtworkOptions(result.titleId);
            }
            // Rail pins / system chrome keep GPU faces in m_sideRailTitleIcons;
            // erase so sync reloads from disk (grid reloadTitle never touches rails).
            // Note: system ids are 0xF3… — do not use <kFolderTitleIdPrefix (0xF1…).
            if ((result.kind == SteamGridDbManager::ArtworkKind::Icon
                 || result.kind == SteamGridDbManager::ArtworkKind::GridSquare
                 || result.kind == SteamGridDbManager::ArtworkKind::Poster
                 || result.kind == SteamGridDbManager::ArtworkKind::Rail)
                && (switchu::siderail::holdsTitle(m_sideRail, result.titleId)
                    || (switchu::siderail::isSystemTitleId(result.titleId)
                        && switchu::siderail::holdsSystem(
                            m_sideRail,
                            switchu::siderail::systemIdFromTitleId(
                                result.titleId))))) {
                m_sideRailTitleIcons.erase(result.titleId);
                m_sideRailTitleContrastMasks.erase(result.titleId);
                m_sideRailTitleIconKeys.erase(result.titleId);
                syncSideRailTitleIcons();
            }
        }
        if (m_progressDialog) m_progressDialog->hide();
        m_steamGridDbApplyProgress.reset();
        m_steamGridDbApplyProgressUiRevision = 0;
        auto toast = [&](const std::string& msg) {
            if (m_gameOptions && m_gameOptions->isActive())
                m_gameOptions->requestToast(msg, 2.6f);
            else if (m_folderOptions && m_folderOptions->isActive())
                m_folderOptions->requestToast(msg, 2.6f);
            else if (m_settings) m_settings->requestToast(msg, 2.6f);
        };
        if (result.success) {
            // Close the picker after a successful apply so the user lands back
            // on game/folder options with the new artwork visible.
            if (m_steamGridDbPicker && m_steamGridDbPicker->isActive())
                m_steamGridDbPicker->hide();
            if (!result.message.empty()) toast(result.message);
        } else if (result.cancelled) {
            toast(nxui::I18n::instance().tr(
                "settings.steamgriddb.cancelled", "Artwork download cancelled."));
            if (m_steamGridDbPicker && m_steamGridDbPicker->isActive())
                focusManager().setFocus(m_steamGridDbPicker.get());
        } else if (m_steamGridDbPicker && m_steamGridDbPicker->isActive()) {
            m_steamGridDbPicker->setMessage(result.message, false);
            focusManager().setFocus(m_steamGridDbPicker.get());
        }
    }

    const auto state = m_steamGridDb.status();
    if (state.revision != m_steamGridDbUiRevision) {
        m_steamGridDbUiRevision = state.revision;
        if (m_settings) {
            m_settings->setSteamGridDbProgress(
                state.running, state.finished, state.completed, state.total,
                state.matched, state.failed, state.currentTitle, state.message);
        }
        if (state.running && m_steamGridDbWasRunning && m_progressDialog) {
            m_progressDialog->updateState(
                state.message.empty() ? state.currentTitle : state.message,
                state.progress01);
            if (focusManager().current() != m_progressDialog.get())
                focusManager().setFocus(m_progressDialog.get());
        }
        if (state.lastCompletedTitleId != 0
            && state.lastCompletedTitleId != m_steamGridDbLastCompletedTitleId) {
            m_steamGridDbLastCompletedTitleId = state.lastCompletedTitleId;
            if (m_grid && m_grid->focusManager().current()) {
                auto* focused = m_grid->focusManager().current();
                if (focused->tag() == "glossy_icon"
                    && static_cast<GlossyIcon*>(focused)->titleId() == state.lastCompletedTitleId) {
                    showFocusedSteamGridDbArtwork(true);
                }
            }
        }
    }

    if (m_steamGridDbWasRunning && !state.running && state.finished) {
        m_steamGridDbWasRunning = false;
        if (m_progressDialog) m_progressDialog->hide();
        // The scan wrote new files under steamgriddb/; drop the backdrop caches
        // so the focused hero and the prefetch ring pick them up immediately
        // instead of serving a set (or a "no artwork" verdict) from before.
        if (m_steamGridDbBackdrop)
            m_steamGridDbBackdrop->invalidateArtworkCaches();
        showFocusedSteamGridDbArtwork(true);
        const bool preferPosterTiles =
            m_appLayoutMode == AppLayoutMode::DynamicLine
            && m_config.steamGridDbEnabled
            && m_config.steamGridDbShowPosterInDynamicLine;
        if (state.matched > 0 && m_grid
            && (state.selectedKind == SteamGridDbManager::ArtworkKind::Icon
                || state.selectedKind == SteamGridDbManager::ArtworkKind::Poster
                || state.selectedKind == SteamGridDbManager::ArtworkKind::GridWide
                || preferPosterTiles)) {
            // forceReload releases the pool texture used by the panel header;
            // detach it first so the overlay never renders a stale pointer.
            if (m_gameOptions) m_gameOptions->setGameIcon(nullptr);
            // Also re-mark per-tile Poster frames so new poster.img files get
            // tall cells immediately (without a grid ↔ single-row toggle).
            syncSingleRowPosterPresentation(true);
        }
        if (state.matched > 0 && m_grid) {
            for (const auto& icon : m_grid->allIcons()) {
                if (!icon || icon->entryKind() != GridEntryKind::Application)
                    continue;
                const auto tid = icon->titleId();
                const int cols = icon->gridSpanColumns();
                const int rows = icon->gridSpanRows();
                if (switchu::widgets::isLandscapeWideGameTile(cols, rows)
                    || switchu::widgets::isTallPosterGameTile(cols, rows)) {
                    m_gameArtwork.erase(tid);
                    ensureGameArtwork(tid);
                } else if (preferPosterIconData(tid) && !preferPosterTiles) {
                    streamerReloadTitle(tid, m_grid->currentPage(),
                                               m_grid->iconsPerPage(),
                                               app().gpu(), app().renderer(),
                                               m_grid->allIcons());
                }
            }
        }
        if (m_gameOptions && m_gameOptions->isActive() && m_gameOptionsTitleId != 0)
            refreshGameOptionsHeaderIcon(m_gameOptionsTitleId);
        if (state.selectedKind != SteamGridDbManager::ArtworkKind::None
            && m_gameOptions && m_gameOptions->isActive()) {
            m_gameOptions->requestToast(state.message, 3.2f);
        }
        if (m_settings && m_settings->isActive()) {
            const bool cancelled = state.cancelled
                || state.message.find("cancelled") != std::string::npos;
            m_settings->requestToast(
                cancelled
                    ? nxui::I18n::instance().tr("settings.steamgriddb.scan_cancelled",
                                                "Artwork scan cancelled.")
                    : trFormat("settings.steamgriddb.scan_summary",
                               "{matched} artwork sets found, {failed} missing.",
                               {{"{matched}", std::to_string(state.matched)},
                                {"{failed}", std::to_string(state.failed)}}),
                3.2f);
            focusManager().setFocus(m_settings.get());
        }
    }
}

AppLayoutMode WiiUMenuApp::presentationLayoutMode() const {
    // During prefetch the logical mode is already single-row, but tiles and
    // hero must keep the previous arrangement until the morph commits.
    if (m_layoutTransition.kind == LayoutTransitionKind::PrefetchThenMorph)
        return m_layoutTransition.visualMode;
    if (m_grid)
        return m_grid->layoutMode();
    return m_appLayoutMode;
}

void WiiUMenuApp::applySteamGridDbHeroPresentation() {
    if (!m_steamGridDbBackdrop)
        return;
    int w = 640;
    int h = 360;
    switch (m_config.steamGridDbHeroQuality) {
        case 0: w = 0; h = 0; break;
        case 1: w = 320; h = 180; break;
        case 3: w = 1280; h = 720; break;
        default: break;
    }
    const bool portrait = m_homeLayout.isPortrait();
    // Match Customize Hero: landscape slot ↔ wide canvas, portrait slot ↔ tall
    // canvas. Baking the crop onto the same aspect as the preview keeps HOME
    // 1:1 with what you framed (a wide canvas + second cover-fill on Flip-Grip
    // was shifting the subject off-centre).
    if (portrait && w > 0 && h > 0 && w > h)
        std::swap(w, h);
    m_steamGridDbBackdrop->setPortraitBackdrop(portrait);
    m_steamGridDbBackdrop->setHeroCanvas(w, h);
    m_steamGridDbBackdrop->setHeroBlur(m_config.steamGridDbHeroBlur);
    m_steamGridDbBackdrop->setGridHeroMaskOpacity(
        static_cast<float>(std::clamp(m_config.steamGridDbHeroGridMask, 0, 100)) / 100.f);
    m_steamGridDbBackdrop->setGridHeroMaskColors(m_theme.background, m_theme.backgroundAccent,
                                                   m_theme.mode == nxui::ThemeMode::Dark);
    m_steamGridDbBackdrop->setHeroSwitchEffect(
        std::clamp(m_config.heroSwitchEffect, 0, 9));
    m_steamGridDbBackdrop->setHeroViewSwitchEffect(
        std::clamp(m_config.heroViewSwitchEffect, 0, 9));
}

bool WiiUMenuApp::steamGridDbArtworkAllowedHere() const {
    if (!m_config.steamGridDbEnabled)
        return false;
    if (m_openFolderId != 0)
        return m_config.steamGridDbShowInFolders;
    if (presentationLayoutMode() == AppLayoutMode::DynamicLine)
        return m_config.steamGridDbShowInDynamicLine;
    return m_config.steamGridDbShowInGrid;
}

void WiiUMenuApp::updateHeroSwitchDirectionFromFocus(nxui::Widget* focused) {
    if (!m_steamGridDbBackdrop || !focused)
        return;
    const bool isGameIcon = focused->tag() == "glossy_icon";
    std::uint64_t tid = 0;
    if (isGameIcon)
        tid = static_cast<GlossyIcon*>(focused)->titleId();
    const nxui::Rect rr = focused->focusRect();
    if (rr.width <= 1.f && rr.height <= 1.f)
        return;
    const float cx = rr.x + rr.width * 0.5f;
    const float cy = rr.y + rr.height * 0.5f;
    const bool enteringAnotherGame = m_hasLastHeroFocus && isGameIcon
        && tid != m_lastHeroFocusTitleId;
    const bool leavingGameToChrome = m_hasLastHeroFocus && !isGameIcon
        && m_lastHeroFocusTitleId != 0;
    if (enteringAnotherGame || leavingGameToChrome) {
        int dirX = 0, dirY = 0;
        // Prefer the actual navigation direction while the cursor is moving.
        // Dynamic-line tiles move horizontally, and their widget rects can lag
        // the animated carousel position, so input direction is the reliable
        // cursor-linked source there.
        {
            const auto& input = app().input();
            auto down = [&input](nxui::Button a, nxui::Button b) {
                return input.isDown(a) || input.isDown(b)
                    || input.isHeld(a) || input.isHeld(b);
            };
            if (down(nxui::Button::DDown, nxui::Button::LStickD)) dirY = 1;
            else if (down(nxui::Button::DUp, nxui::Button::LStickU)) dirY = -1;
            else if (down(nxui::Button::DLeft, nxui::Button::LStickL)) dirX = -1;
            else if (down(nxui::Button::DRight, nxui::Button::LStickR)) dirX = 1;
        }
        const bool fromChrome = m_lastHeroFocusTitleId == 0;
        if (dirX == 0 && dirY == 0 && fromChrome && m_grid) {
            // Chained focus moves can change without a fresh isDown frame.
            const nxui::Rect gr = m_grid->rect();
            const bool above = m_lastHeroFocusY < gr.y;
            const bool below = m_lastHeroFocusY > gr.y + gr.height;
            const bool left = m_lastHeroFocusX < gr.x;
            const bool right = m_lastHeroFocusX > gr.x + gr.width;
            if (above) dirY = 1;          // top bar -> grid: slide down
            else if (below) dirY = -1;
            else if (left) dirX = 1;      // side rail -> grid: slide right
            else if (right) dirX = -1;
        }
        if (dirX == 0 && dirY == 0) {
            const float dx = cx - m_lastHeroFocusX;
            const float dy = cy - m_lastHeroFocusY;
            if (std::abs(dx) > 1.f || std::abs(dy) > 1.f) {
                if (std::abs(dx) >= std::abs(dy))
                    dirX = dx > 0.f ? 1 : -1;
                else
                    dirY = dy > 0.f ? 1 : -1;
            }
        }
        if (dirX != 0 || dirY != 0)
            m_steamGridDbBackdrop->setHeroSwitchDirection(
                static_cast<float>(dirX), static_cast<float>(dirY));
    }
    // Non-game chrome (rail, avatar, clock, switch-view, quick settings) is
    // recorded with titleId 0 so returning from it to any game — even the same
    // game as before — recomputes the cursor-linked slide direction.
    m_lastHeroFocusTitleId = isGameIcon ? tid : 0;
    m_lastHeroFocusX = cx;
    m_lastHeroFocusY = cy;
    m_hasLastHeroFocus = true;
}

void WiiUMenuApp::syncHeroCarouselState() {
    if (!m_steamGridDbBackdrop)
        return;
    bool active = false;
    float offset = 0.f;
    int focusIndex = -1;
    std::uint64_t focusHeroTitleId = 0;
    if (m_grid
        && presentationLayoutMode() == AppLayoutMode::DynamicLine
        && m_grid->isDynamicLine()
        && !m_grid->isLayoutMorphing()
        && m_layoutTransition.kind == LayoutTransitionKind::Idle
        && m_navigator.route() == switchu::navigation::Route::Home
        && !m_editMode
        && !m_lockViewActive
        && !m_startLocked
        && !leaveSplashActive()
        && !frameTapArtSuppressed()
        && steamGridDbArtworkAllowedHere()
        && !(m_dialog && m_dialog->isActive())
        && !(m_quickSettings && m_quickSettings->isActive())
        && !(m_textEntry && m_textEntry->isActive())
        && !(m_settings && m_settings->isActive())
        && !(m_themeShop && m_themeShop->isActive())
        && !(m_gameOptions && m_gameOptions->isActive())
        && !(m_folderOptions && m_folderOptions->isActive())
        && !(m_userSelect && m_userSelect->isActive())
        && !(m_heroCustomize && m_heroCustomize->isActive())
        && !(m_paletteCustomize && m_paletteCustomize->isActive())
        && !(m_steamGridDbPicker && m_steamGridDbPicker->isActive())) {
        auto* focusIcon = m_grid->focusManager().current();
        if (focusIcon && focusIcon->tag() == "glossy_icon") {
            focusIndex = m_grid->focusedGlobalIndex();
            if (focusIndex >= 0 && focusIndex < m_model.count()) {
                active = true;
                offset = m_grid->lineScrollOffset();
                const auto& entry = m_model.at(focusIndex);
                if (entry.isApplication()) {
                    focusHeroTitleId = entry.titleId;
                } else if (entry.isFolder()) {
                    // Only the identity is needed to anchor an already uploaded
                    // set. Presence is checked when choosing the focused artwork.
                    focusHeroTitleId = folderTitleId(entry.folderId);
                }
            }
        }
    }
    m_steamGridDbBackdrop->setHeroCarouselState(active, offset, focusIndex,
                                               focusHeroTitleId);
}

void WiiUMenuApp::showFocusedSteamGridDbArtwork(bool forceReload) {
    if (!m_steamGridDbBackdrop) return;
    syncHeroCarouselState();
    // Dynamic-line navigation keeps its focused tile in the grid's own focus
    // manager; the global focus can lag behind (or point at the grid widget)
    // while stepping through the single-row carousel.
    nxui::Widget* focusedNow = focusManager().current();
    if (m_appLayoutMode == AppLayoutMode::DynamicLine && m_grid) {
        const bool globalIsChrome = focusedNow != nullptr
            && focusedNow->tag() != "glossy_icon"
            && focusedNow != m_grid.get();
        if (!globalIsChrome) {
            if (auto* lineCur = m_grid->focusManager().current();
                lineCur && lineCur->tag() == "glossy_icon")
                focusedNow = lineCur;
        }
    }
    updateHeroSwitchDirectionFromFocus(focusedNow);
    // Battery Saver / Frame Tap memory request: heroes (~8 MiB) stay down.
    // All call sites (splash handoff, morph, focus) hit this. A viewer that
    // only watches HOME keeps the focused hero.
    if (frameTapArtSuppressed()) {
        m_steamGridDbBackdrop->setPreloadPaused(true);
        m_steamGridDbBackdrop->releaseGpuArtwork();
        m_steamGridDbBackdrop->setEnabled(false);
        m_steamGridDbBackdrop->showTitle(0, true);
        syncHeroBackdropPresentation();
        return;
    }
    if (!steamGridDbArtworkAllowedHere()) {
        m_steamGridDbBackdrop->setEnabled(false);
        m_steamGridDbBackdrop->showTitle(0, forceReload);
        syncHeroBackdropPresentation();
        return;
    }
    m_steamGridDbBackdrop->setEnabled(true);
    m_steamGridDbBackdrop->setLayoutMode(presentationLayoutMode());

    std::uint64_t heroTitleId = 0;
    std::uint64_t logoTitleId = 0;
    std::vector<SteamGridDbBackdrop::PreloadTitle> nearbyTitles;
    bool overrideFolderHeroes = false;

    // Both focus and prefetch use the current view, including unsaved edits.
    auto heroSpan = [this](std::uint64_t id) {
        if (presentationLayoutMode() == AppLayoutMode::DynamicLine)
            return switchu::widgets::WidgetSize{2, 3};
        return gameGridSize(id, AppLayoutMode::Grid);
    };
    auto selectedPath = [&](std::uint64_t id) {
        if (id >= kFolderTitleIdPrefix) return SteamGridDbManager::heroPath(id);
        const auto size = heroSpan(id);
        return SteamGridDbManager::displayHeroPathForSpan(id, size.columns, size.rows);
    };
    auto folderHasHero = &SteamGridDbManager::hasHeroFile;
    auto titleHasHero = [&](std::uint64_t id) {
        return SteamGridDbManager::hasHeroAtPath(id, selectedPath(id));
    };

    // Hero blur / grid-mask sliders peek HOME while adjusting: keep showing the
    // last focused game's hero even though the cursor now sits on Settings.
    const bool previewPeek = !m_editMode && m_lastGameHeroTitleId != 0
        && m_settings && m_settings->heroArtworkPreviewPeeking();

    // Plus (Game Options) opened from a game tile/rail pin: keep that game's
    // hero visible behind the overlay instead of treating overlay focus as
    // non-game chrome and closing the hero.
    const bool gameOptionsPeek = !m_editMode
        && m_gameOptions && m_gameOptions->isActive()
        && m_gameOptionsTitleId != 0
        && m_gameOptionsTitleId < kFolderTitleIdPrefix
        && !switchu::siderail::isSystemTitleId(m_gameOptionsTitleId)
        && !switchu::widgets::isWidgetTitleId(m_gameOptionsTitleId);

    // Lock screen overlays HOME: keep the return game's hero alive underneath
    // so unlocking reveals it already settled (no exit/enter jitter).
    const bool lockPeek = !m_editMode
        && (m_lockViewActive || m_startLocked)
        && m_lockReturnTitleId != 0
        && m_lockReturnTitleId < kFolderTitleIdPrefix
        && !switchu::siderail::isSystemTitleId(m_lockReturnTitleId)
        && !switchu::widgets::isWidgetTitleId(m_lockReturnTitleId);

    // Cursor on any non-grid chrome (side rail, avatar, clock, switch-view,
    // quick-settings, etc.): force no game hero backdrop. Without this the
    // grid's last focused index kept the previous game's hero visible.
    const bool focusSuppressesHero = !previewPeek && !gameOptionsPeek && !lockPeek
        && !m_editMode
        && focusedNow != nullptr && focusedNow->tag() != "glossy_icon";

    // While carrying a title, keep its hero — hopping focus across slots for
    // placement would otherwise thrash hero loads and lag the folder.
    if (previewPeek) {
        heroTitleId = m_lastGameHeroTitleId;
        logoTitleId = m_lastGameHeroTitleId < kFolderTitleIdPrefix
            ? m_lastGameHeroTitleId : 0;
    } else if (gameOptionsPeek) {
        const std::uint64_t titleId = m_gameOptionsTitleId;
        heroTitleId = titleId;
        logoTitleId = titleId;
        if (m_openFolderId != 0) {
            const auto* folder = m_folderStore.find(m_openFolderId);
            const std::uint64_t folderPseudo = folderTitleId(m_openFolderId);
            const bool hasFolderHero = folderHasHero(folderPseudo);
            const bool overrideFolderHero =
                folder && folder->overrideTitleHeroes && hasFolderHero;
            if (overrideFolderHero)
                heroTitleId = folderPseudo;
            else if (hasFolderHero && !titleHasHero(titleId))
                heroTitleId = folderPseudo;
        }
    } else if (lockPeek) {
        const std::uint64_t titleId = m_lockReturnTitleId;
        heroTitleId = titleId;
        logoTitleId = titleId;
        if (m_openFolderId != 0) {
            const auto* folder = m_folderStore.find(m_openFolderId);
            const std::uint64_t folderPseudo = folderTitleId(m_openFolderId);
            const bool hasFolderHero = folderHasHero(folderPseudo);
            const bool overrideFolderHero =
                folder && folder->overrideTitleHeroes && hasFolderHero;
            if (overrideFolderHero)
                heroTitleId = folderPseudo;
            else if (hasFolderHero && !titleHasHero(titleId))
                heroTitleId = folderPseudo;
        }
    } else if (m_editMode && m_editHeldTitleId != 0
        && m_editHeldTitleId < kFolderTitleIdPrefix
        && !switchu::widgets::isWidgetTitleId(m_editHeldTitleId)) {
        heroTitleId = m_editHeldTitleId;
        logoTitleId = m_editHeldTitleId;
    } else if (m_grid && !focusSuppressesHero) {
        const int focused = m_grid->focusedGlobalIndex();
        if (focused >= 0 && focused < m_model.count()) {
            const auto& entry = m_model.at(focused);
            if (entry.isFolder()) {
                const std::uint64_t folderPseudo = folderTitleId(entry.folderId);
                if (folderHasHero(folderPseudo))
                    heroTitleId = folderPseudo;
                logoTitleId = 0;
            } else if (entry.isApplication()) {
                const std::uint64_t titleId = entry.titleId;
                logoTitleId = titleId;
                heroTitleId = titleId;
                if (m_openFolderId != 0) {
                    const auto* folder = m_folderStore.find(m_openFolderId);
                    const std::uint64_t folderPseudo = folderTitleId(m_openFolderId);
                    const bool hasFolderHero = folderHasHero(folderPseudo);
                    overrideFolderHeroes = folder
                        && folder->overrideTitleHeroes
                        && hasFolderHero;
                    if (overrideFolderHeroes)
                        heroTitleId = folderPseudo;
                    else if (hasFolderHero && !titleHasHero(titleId))
                        heroTitleId = folderPseudo;
                }
            }
        }

        // Folder focus: skip neighbour-app hero preload. Those titles are often
        // pages away on a folder-dense shelf and compete with icon/folder decode
        // workers (#251). Focused folder/app hero still updates above.
        const bool focusIsFolder = focused >= 0 && focused < m_model.count()
            && m_model.at(focused).isFolder();
        if (!overrideFolderHeroes && !focusIsFolder && m_deferBackdropPreloadSec <= 0.f) {
            nearbyTitles.reserve(8);
            for (int distance = 1; focused >= 0 && nearbyTitles.size() < 8
                                   && distance < m_model.count(); ++distance) {
                for (int direction : {1, -1}) {
                    const int index = focused + direction * distance;
                    if (index < 0 || index >= m_model.count()) continue;
                    const auto& near = m_model.at(index);
                    if (!near.isApplication() || near.titleId == 0) continue;
                    const auto size = heroSpan(near.titleId);
                    nearbyTitles.push_back({near.titleId, size.columns, size.rows, {}});
                    if (nearbyTitles.size() >= 8) break;
                }
            }
        }
    }
    if (!previewPeek && !gameOptionsPeek && !lockPeek && heroTitleId != 0)
        m_lastGameHeroTitleId = heroTitleId;
    if (heroTitleId != 0)
        m_steamGridDbBackdrop->setHeroPathOverride(heroTitleId, selectedPath(heroTitleId));
    m_steamGridDbBackdrop->showArtwork(heroTitleId, logoTitleId, forceReload);
    m_steamGridDbBackdrop->setPreloadTitles(std::move(nearbyTitles));
    syncSteamGridDbLogoArea();
    updateHeroAwareChrome();
}

void WiiUMenuApp::createGameOptions() {
    if (m_gameOptions) return;
    m_gameOptions = std::make_shared<GameOptionsScreen>();
    if (m_overlayLayer) m_overlayLayer->addChild(m_gameOptions);
    m_gameOptions->setFont(&m_fontNormal);
    m_gameOptions->setIconFont(&m_fontMaterial);
    m_gameOptions->setSmallFont(&m_fontSmall);
    m_gameOptions->setTheme(&m_theme);
    m_gameOptions->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_gameOptions->setInstantCursorMotion(m_config.cursorMotionMode == 1);
    m_gameOptions->setAccessibilityVoiceEnabled(m_config.accessibilityEnabled);
    m_gameOptions->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                     m_config.accessibilitySpeakPosition);
    m_gameOptions->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_gameOptions->onActivateSfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_gameOptions->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_gameOptions->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_gameOptions->onAccessibilityStructuredAnnouncement(
        [this](const std::string& context, const std::string& position,
               const std::string& summary, bool forceRepeat, bool forceContext) {
            m_accessibility.announceStructuredFocus(context, position, summary, forceRepeat, forceContext);
        });
    m_gameOptions->onTileSizePreviewChange([this](bool enabled) {
        if (m_config.tileSizePreview == enabled)
            return;
        m_config.tileSizePreview = enabled;
        m_config.save();
        if (m_folderOptions)
            m_folderOptions->setTileSizePreviewState(enabled);
    });
    m_gameOptions->onArtworkChanged([this]() {
        if (m_steamGridDbBackdrop)
            showFocusedSteamGridDbArtwork(false);
    });
    m_gameOptions->onTabRemember([this](int tab) {
        if (!m_config.rememberMenuPosition)
            return;
        if (m_config.rememberedGameOptionsTab == tab)
            return;
        m_config.rememberedGameOptionsTab = std::max(0, tab);
        m_config.save();
    });
    m_gameOptions->onClosed([this]() {
        m_navigator.routeDidClose(switchu::navigation::Route::GameOptions);
        // Tint shortcut opens Theme Shop while this sheet is still closing.
        if (m_themeShop && m_themeShop->isActive()) {
            m_dialogReturnFocus = nullptr;
            focusManager().setFocus(m_themeShop.get());
            return;
        }
        if (m_gameOptionsMembershipChanged) {
            m_gameOptionsMembershipChanged = false;
            saveMenuLayout();
            if (m_openFolderId == 0) {
                const std::uint64_t focusTarget =
                    isTitleOnActiveHome(m_gameOptionsTitleId) ? m_gameOptionsTitleId : 0;
                applyDisplayModel(buildRootFolderModel(), focusTarget, false);
            } else {
                const std::uint64_t focusTarget =
                    m_folderStore.containsTitle(m_openFolderId, m_gameOptionsTitleId)
                        ? m_gameOptionsTitleId
                        : 0;
                applyDisplayModel(buildOpenFolderModel(m_openFolderId), focusTarget, false);
            }
        }

        // Rail-opened options: return to the button that opened the menu
        // (grid focusTitle fails for rail-only / system ids → used to snap top-left).
        if (isCurrentFocusableWidget(m_dialogReturnFocus)) {
            focusManager().setFocus(m_dialogReturnFocus);
            m_dialogReturnFocus = nullptr;
            paceShelfAfterOverlayClose();
            return;
        }
        m_dialogReturnFocus = nullptr;

        if (switchu::siderail::isSystemTitleId(m_gameOptionsTitleId)) {
            const auto sys = switchu::siderail::systemIdFromTitleId(m_gameOptionsTitleId);
            if (sideRailsShown()) {
                if (AppletButton* btn = m_sidebar.findButtonForSystem(sys)) {
                    focusManager().setFocus(btn);
                    paceShelfAfterOverlayClose();
                    return;
                }
            }
        }
        if (sideRailsShown()) {
            if (AppletButton* btn = m_sidebar.findButtonForTitle(m_gameOptionsTitleId)) {
                focusManager().setFocus(btn);
                paceShelfAfterOverlayClose();
                return;
            }
        }

        // After uninstall, forgetUninstalledTitle already parked focus (and may
        // have rewritten m_gameOptionsTitleId). Prefer the live grid cursor when
        // the original title is gone so we do not snap to the first tile.
        const bool titleStillPresent = m_gameOptionsTitleId != 0
            && findTitleIndex(m_gameOptionsTitleId) >= 0;
        if (titleStillPresent && focusTitle(m_gameOptionsTitleId)) {
            if (auto* focused = m_grid->focusManager().current())
                focusManager().setFocus(focused);
        } else if (m_grid) {
            if (auto* focused = m_grid->focusManager().current())
                focusManager().setFocus(focused);
            else
                ensureHomeTitleFocus(0);
        }
        paceShelfAfterOverlayClose();
    });
}

void WiiUMenuApp::createFolderOptions() {
    if (m_folderOptions) return;
    m_folderOptions = std::make_shared<FolderOptionsScreen>();
    if (m_overlayLayer) m_overlayLayer->addChild(m_folderOptions);
    m_folderOptions->setFont(&m_fontNormal);
    m_folderOptions->setSmallFont(&m_fontSmall);
    m_folderOptions->setIconFont(&m_fontMaterial);
    m_folderOptions->setTheme(&m_theme);
    m_folderOptions->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_folderOptions->setInstantCursorMotion(m_config.cursorMotionMode == 1);
    m_folderOptions->setAccessibilityVoiceEnabled(m_config.accessibilityEnabled);
    m_folderOptions->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                       m_config.accessibilitySpeakPosition);
    m_folderOptions->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_folderOptions->onActivateSfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_folderOptions->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_folderOptions->onToggleSfx([this](bool on) {
        m_audio.playSfx(on ? Sfx::ThemeToggle : Sfx::ToggleOff);
    });
    m_folderOptions->setRenderContext(&app().gpu(), &app().renderer(), &m_threadPool);
    m_folderOptions->onTextEntryRequest(
        [this](const std::string& title, const std::string& guide,
               const std::string& initial, int maxLength,
               TabbedOverlayScreen::TextEntryAcceptCb onAccept) {
            requestTextEntry(title, guide, initial, maxLength, false,
                             std::move(onAccept));
        });
    m_folderOptions->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_folderOptions->onAccessibilityStructuredAnnouncement(
        [this](const std::string& context, const std::string& position,
               const std::string& summary, bool forceRepeat, bool forceContext) {
            m_accessibility.announceStructuredFocus(context, position, summary,
                                                    forceRepeat, forceContext);
        });
    m_folderOptions->onTileSizePreviewChange([this](bool enabled) {
        if (m_config.tileSizePreview == enabled)
            return;
        m_config.tileSizePreview = enabled;
        m_config.save();
        if (m_gameOptions)
            m_gameOptions->setTileSizePreviewState(enabled);
    });
    m_folderOptions->onArtworkChanged([this]() {
        if (m_steamGridDbBackdrop)
            showFocusedSteamGridDbArtwork(false);
    });
    m_folderOptions->onTabRemember([this](int tab) {
        if (!m_config.rememberMenuPosition)
            return;
        if (m_config.rememberedFolderOptionsTab == tab)
            return;
        m_config.rememberedFolderOptionsTab = std::max(0, tab);
        m_config.save();
    });
    m_folderOptions->onClosed([this]() {
        if (m_folderColorSavePending) {
            m_folderColorSavePending = false;
            const std::uint32_t fid = m_folderColorSaveFolderId;
            m_folderColorSaveFolderId = 0;
            saveFoldersOrReport("folder_color");
            refreshFolderPeekComposite(fid);
        }
        m_navigator.routeDidClose(switchu::navigation::Route::FolderOptions);
        paceShelfAfterOverlayClose();
        if (m_folderOptionsMembershipChanged) {
            m_folderOptionsMembershipChanged = false;
            saveMenuLayout();
            if (m_openFolderId == 0) {
                applyDisplayModel(buildRootFolderModel(),
                                  folderTitleId(m_folderOptionsId), false);
            } else {
                applyDisplayModel(buildOpenFolderModel(m_openFolderId), 0, false);
            }
        }
        if (focusTitle(folderTitleId(m_folderOptionsId))) {
            if (auto* focused = m_grid->focusManager().current())
                focusManager().setFocus(focused);
        }
    });
}

void WiiUMenuApp::createAutoThemeScreen() {
    if (m_autoThemeScreen) return;
    m_autoThemeScreen = std::make_shared<AutoThemeScreen>();
    if (m_overlayLayer) m_overlayLayer->addChild(m_autoThemeScreen);
    m_autoThemeScreen->setFont(&m_fontNormal);
    m_autoThemeScreen->setSmallFont(&m_fontSmall);
    m_autoThemeScreen->setTheme(&m_theme);
    m_autoThemeScreen->setAccessibilityVoiceEnabled(m_config.accessibilityEnabled);
    m_autoThemeScreen->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                         m_config.accessibilitySpeakPosition);
    m_autoThemeScreen->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_autoThemeScreen->onActivateSfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_autoThemeScreen->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_autoThemeScreen->onToggleSfx([this](bool on) {
        m_audio.playSfx(on ? Sfx::ThemeToggle : Sfx::ToggleOff);
    });
    m_autoThemeScreen->onSliderSfx([this](bool up) {
        m_audio.playSfx(up ? Sfx::SliderUp : Sfx::SliderDown);
    });
    m_autoThemeScreen->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_autoThemeScreen->onAccessibilityStructuredAnnouncement(
        [this](const std::string& context, const std::string& position,
               const std::string& summary, bool forceRepeat, bool forceContext) {
            m_accessibility.announceStructuredFocus(context, position, summary,
                                                    forceRepeat, forceContext);
        });
    m_autoThemeScreen->onChanged([this](const AutoThemeScreen::State& st) {
        m_config.autoThemeMode = st.mode == 1 ? "manual"
                               : (st.mode == 2 ? "geo" : (st.mode == 3 ? "native" : "off"));
        m_config.autoThemeDayPreset = st.dayPreset;
        m_config.autoThemeNightPreset = st.nightPreset;
        m_config.autoThemeDayStartHour = std::clamp(st.dayStartHour, 0, 23);
        m_config.autoThemeNightStartHour = std::clamp(st.nightStartHour, 0, 23);
        m_config.autoThemeSyncNative = st.syncNative;
        m_config.autoThemeNativeDayDark = st.nativeDayDark;
        m_config.autoThemeNativeNightDark = st.nativeNightDark;
        applyAutoThemeConfig();
        maybeFetchGeoLocation();
        evaluateAutoTheme(true);
        refreshAutoThemeSummary();
        pushGeoDisplayToScreen();
    });
    m_autoThemeScreen->onClosed([this]() {
        if (m_configSaveFuture.valid())
            m_configSaveFuture.wait();
        m_configSaveFuture = m_threadPool.submit([cfg = m_config]() { cfg.save(); });
        DebugLog::log("[config] save queued");
        // Return to the Theme Shop it was opened from.
        if (m_themeShop && m_themeShop->isActive()) {
            m_navigator.navigate(switchu::navigation::Route::ThemeShop);
            m_themeShop->rebuildCurrentTab();
            focusManager().setFocus(m_themeShop.get());
        } else {
            m_navigator.routeDidClose(switchu::navigation::Route::AutoTheme);
        }
    });
}

void WiiUMenuApp::syncLockElementStyles() {
    if (!m_lockScreen)
        return;
    auto make = [](bool visible, int x, int y, int scale,
                   bool useThemeColor, int hue, int sat, int light) {
        LockScreen::ElementStyle st;
        st.visible = visible;
        st.x = x >= 0 ? static_cast<float>(std::clamp(x, 0, 100)) : -1.f;
        st.y = y >= 0 ? static_cast<float>(std::clamp(y, 0, 100)) : -1.f;
        st.scale = std::clamp(scale, 50, 200) / 100.f;
        st.useThemeColor = useThemeColor;
        st.hue = std::clamp(hue, 0, 360) / 360.f;
        st.sat = std::clamp(sat, 0, 100) / 100.f;
        st.light = std::clamp(light, 0, 100) / 100.f;
        return st;
    };
    LockScreen::ElementStyles styles;
    styles.clock = make(m_config.lockShowClock, m_config.lockClockX, m_config.lockClockY,
                        m_config.lockClockScale, m_config.lockClockUseThemeColor,
                        m_config.lockClockHue, m_config.lockClockSat, m_config.lockClockLight);
    styles.date = make(m_config.lockShowDate, m_config.lockDateX, m_config.lockDateY,
                       m_config.lockDateScale, m_config.lockDateUseThemeColor,
                       m_config.lockDateHue, m_config.lockDateSat, m_config.lockDateLight);
    styles.battery = make(m_config.lockShowBattery, m_config.lockBatteryX,
                          m_config.lockBatteryY, m_config.lockBatteryScale,
                          m_config.lockBatteryUseThemeColor,
                          m_config.lockBatteryHue, m_config.lockBatterySat,
                          m_config.lockBatteryLight);
    styles.hint = make(m_config.lockShowHint, m_config.lockHintX, m_config.lockHintY,
                       m_config.lockHintScale, m_config.lockHintUseThemeColor,
                       m_config.lockHintHue, m_config.lockHintSat, m_config.lockHintLight);
    m_lockScreen->setElementStyles(styles);
}

void WiiUMenuApp::adjustLockElementFromPreview(int element, LockScreen::PreviewAdjust action) {
    static const int kDefaultX[4] = { 50, 50, 91, 50 };
    static const int kDefaultY[4] = { 25, 13, 8, 50 };
    const int el = std::clamp(element, 0, 3);
    auto mutate = [&](auto&& fn) {
        switch (el) {
            case 0: fn(m_config.lockShowClock, m_config.lockClockX, m_config.lockClockY,
                       m_config.lockClockScale, m_config.lockClockUseThemeColor,
                       m_config.lockClockHue, m_config.lockClockSat, m_config.lockClockLight);
                    break;
            case 1: fn(m_config.lockShowDate, m_config.lockDateX, m_config.lockDateY,
                       m_config.lockDateScale, m_config.lockDateUseThemeColor,
                       m_config.lockDateHue, m_config.lockDateSat, m_config.lockDateLight);
                    break;
            case 2: fn(m_config.lockShowBattery, m_config.lockBatteryX, m_config.lockBatteryY,
                       m_config.lockBatteryScale, m_config.lockBatteryUseThemeColor,
                       m_config.lockBatteryHue, m_config.lockBatterySat, m_config.lockBatteryLight);
                    break;
            default: fn(m_config.lockShowHint, m_config.lockHintX, m_config.lockHintY,
                        m_config.lockHintScale, m_config.lockHintUseThemeColor,
                        m_config.lockHintHue, m_config.lockHintSat, m_config.lockHintLight);
                     break;
        }
    };
    mutate([&](bool& vis, int& x, int& y, int& scale, bool& useTheme,
               int& hue, int& sat, int& light) {
        switch (action) {
            case LockScreen::PreviewAdjust::MoveLeft:
                m_lockPreviewX[el] = std::max(0.f, m_lockPreviewX[el] - 1.f);
                x = std::clamp(static_cast<int>(std::lround(m_lockPreviewX[el])), 0, 100);
                break;
            case LockScreen::PreviewAdjust::MoveRight:
                m_lockPreviewX[el] = std::min(100.f, m_lockPreviewX[el] + 1.f);
                x = std::clamp(static_cast<int>(std::lround(m_lockPreviewX[el])), 0, 100);
                break;
            case LockScreen::PreviewAdjust::MoveUp:
                m_lockPreviewY[el] = std::max(0.f, m_lockPreviewY[el] - 1.f);
                y = std::clamp(static_cast<int>(std::lround(m_lockPreviewY[el])), 0, 100);
                break;
            case LockScreen::PreviewAdjust::MoveDown:
                m_lockPreviewY[el] = std::min(100.f, m_lockPreviewY[el] + 1.f);
                y = std::clamp(static_cast<int>(std::lround(m_lockPreviewY[el])), 0, 100);
                break;
            case LockScreen::PreviewAdjust::SizeDown:
                m_lockPreviewScale[el] = std::max(50.f, m_lockPreviewScale[el] - 1.f);
                scale = std::clamp(static_cast<int>(std::lround(m_lockPreviewScale[el])),
                                   50, 200);
                break;
            case LockScreen::PreviewAdjust::SizeUp:
                m_lockPreviewScale[el] = std::min(200.f, m_lockPreviewScale[el] + 1.f);
                scale = std::clamp(static_cast<int>(std::lround(m_lockPreviewScale[el])),
                                   50, 200);
                break;
            case LockScreen::PreviewAdjust::ToggleVisible:
                vis = !vis;
                break;
            case LockScreen::PreviewAdjust::ToggleColorEdit:
                if (useTheme) {
                    useTheme = false;
                    if (sat <= 0) { sat = 70; light = 65; }
                }
                m_lockPreviewHue[el] = static_cast<float>(std::clamp(hue, 0, 360));
                m_lockPreviewSat[el] = static_cast<float>(std::clamp(sat, 0, 100));
                m_lockPreviewLight[el] = static_cast<float>(std::clamp(light, 0, 100));
                break;
            case LockScreen::PreviewAdjust::CycleColor:
                if (useTheme) {
                    useTheme = false;
                    if (sat <= 0) { sat = 70; light = 65; }
                } else {
                    hue += 18;
                    if (hue > 360) {
                        hue = 0;
                        sat += 20;
                        if (sat > 100) {
                            sat = 70;
                            light = (light <= 20) ? 100 : light - 20;
                        }
                    }
                }
                break;
            default:
                break;
        }
    });
    if (action != LockScreen::PreviewAdjust::SelectPrev
        && action != LockScreen::PreviewAdjust::SelectNext) {
        syncLockElementStyles();
    }
}

void WiiUMenuApp::nudgeLockElementFromPreview(int element, float dx, float dy) {
    const int el = std::clamp(element, 0, 3);
    if (dx == 0.f && dy == 0.f)
        return;
    auto mutate = [&](auto&& fn) {
        switch (el) {
            case 0: fn(m_config.lockShowClock, m_config.lockClockX, m_config.lockClockY,
                       m_config.lockClockScale, m_config.lockClockUseThemeColor,
                       m_config.lockClockHue, m_config.lockClockSat, m_config.lockClockLight);
                    break;
            case 1: fn(m_config.lockShowDate, m_config.lockDateX, m_config.lockDateY,
                       m_config.lockDateScale, m_config.lockDateUseThemeColor,
                       m_config.lockDateHue, m_config.lockDateSat, m_config.lockDateLight);
                    break;
            case 2: fn(m_config.lockShowBattery, m_config.lockBatteryX, m_config.lockBatteryY,
                       m_config.lockBatteryScale, m_config.lockBatteryUseThemeColor,
                       m_config.lockBatteryHue, m_config.lockBatterySat, m_config.lockBatteryLight);
                    break;
            default: fn(m_config.lockShowHint, m_config.lockHintX, m_config.lockHintY,
                        m_config.lockHintScale, m_config.lockHintUseThemeColor,
                        m_config.lockHintHue, m_config.lockHintSat, m_config.lockHintLight);
                     break;
        }
    };
    bool changed = false;
    mutate([&](bool&, int& x, int& y, int&, bool&, int&, int&, int&) {
        const float nx = std::clamp(m_lockPreviewX[el] + dx, 0.f, 100.f);
        const float ny = std::clamp(m_lockPreviewY[el] + dy, 0.f, 100.f);
        const int ix = std::clamp(static_cast<int>(std::lround(nx)), 0, 100);
        const int iy = std::clamp(static_cast<int>(std::lround(ny)), 0, 100);
        m_lockPreviewX[el] = nx;
        m_lockPreviewY[el] = ny;
        if (ix != x || iy != y) {
            x = ix;
            y = iy;
            changed = true;
        }
    });
    if (changed)
        syncLockElementStyles();
}

void WiiUMenuApp::nudgeLockElementScaleFromPreview(int element, float dScale) {
    const int el = std::clamp(element, 0, 3);
    if (dScale == 0.f)
        return;
    auto mutate = [&](auto&& fn) {
        switch (el) {
            case 0: fn(m_config.lockShowClock, m_config.lockClockX, m_config.lockClockY,
                       m_config.lockClockScale, m_config.lockClockUseThemeColor,
                       m_config.lockClockHue, m_config.lockClockSat, m_config.lockClockLight);
                    break;
            case 1: fn(m_config.lockShowDate, m_config.lockDateX, m_config.lockDateY,
                       m_config.lockDateScale, m_config.lockDateUseThemeColor,
                       m_config.lockDateHue, m_config.lockDateSat, m_config.lockDateLight);
                    break;
            case 2: fn(m_config.lockShowBattery, m_config.lockBatteryX, m_config.lockBatteryY,
                       m_config.lockBatteryScale, m_config.lockBatteryUseThemeColor,
                       m_config.lockBatteryHue, m_config.lockBatterySat, m_config.lockBatteryLight);
                    break;
            default: fn(m_config.lockShowHint, m_config.lockHintX, m_config.lockHintY,
                        m_config.lockHintScale, m_config.lockHintUseThemeColor,
                        m_config.lockHintHue, m_config.lockHintSat, m_config.lockHintLight);
                     break;
        }
    };
    bool changed = false;
    mutate([&](bool&, int&, int&, int& scale, bool&, int&, int&, int&) {
        const float ns = std::clamp(m_lockPreviewScale[el] + dScale, 50.f, 200.f);
        const int is = std::clamp(static_cast<int>(std::lround(ns)), 50, 200);
        m_lockPreviewScale[el] = ns;
        if (is != scale) {
            scale = is;
            changed = true;
        }
    });
    if (changed)
        syncLockElementStyles();
}

void WiiUMenuApp::adjustLockElementColorFromPreview(int element, int metric,
                                                    float delta) {
    const int el = std::clamp(element, 0, 3);
    const int m = std::clamp(metric, 0, 2);
    if (delta == 0.f)
        return;
    auto mutate = [&](auto&& fn) {
        switch (el) {
            case 0: fn(m_config.lockShowClock, m_config.lockClockX, m_config.lockClockY,
                       m_config.lockClockScale, m_config.lockClockUseThemeColor,
                       m_config.lockClockHue, m_config.lockClockSat, m_config.lockClockLight);
                    break;
            case 1: fn(m_config.lockShowDate, m_config.lockDateX, m_config.lockDateY,
                       m_config.lockDateScale, m_config.lockDateUseThemeColor,
                       m_config.lockDateHue, m_config.lockDateSat, m_config.lockDateLight);
                    break;
            case 2: fn(m_config.lockShowBattery, m_config.lockBatteryX, m_config.lockBatteryY,
                       m_config.lockBatteryScale, m_config.lockBatteryUseThemeColor,
                       m_config.lockBatteryHue, m_config.lockBatterySat, m_config.lockBatteryLight);
                    break;
            default: fn(m_config.lockShowHint, m_config.lockHintX, m_config.lockHintY,
                        m_config.lockHintScale, m_config.lockHintUseThemeColor,
                        m_config.lockHintHue, m_config.lockHintSat, m_config.lockHintLight);
                     break;
        }
    };
    bool changed = false;
    mutate([&](bool&, int&, int&, int&, bool& useTheme, int& hue, int& sat, int& light) {
        if (useTheme) {
            useTheme = false;
            if (sat <= 0) { sat = 70; light = 65; }
            m_lockPreviewHue[el] = static_cast<float>(std::clamp(hue, 0, 360));
            m_lockPreviewSat[el] = static_cast<float>(std::clamp(sat, 0, 100));
            m_lockPreviewLight[el] = static_cast<float>(std::clamp(light, 0, 100));
            changed = true;
        }
        if (m == 0) {
            const float nh = std::clamp(m_lockPreviewHue[el] + delta, 0.f, 360.f);
            const int ih = std::clamp(static_cast<int>(std::lround(nh)), 0, 360);
            m_lockPreviewHue[el] = nh;
            if (ih != hue) { hue = ih; changed = true; }
        } else if (m == 1) {
            const float ns = std::clamp(m_lockPreviewSat[el] + delta, 0.f, 100.f);
            const int is = std::clamp(static_cast<int>(std::lround(ns)), 0, 100);
            m_lockPreviewSat[el] = ns;
            if (is != sat) { sat = is; changed = true; }
        } else {
            const float nl = std::clamp(m_lockPreviewLight[el] + delta, 0.f, 100.f);
            const int il = std::clamp(static_cast<int>(std::lround(nl)), 0, 100);
            m_lockPreviewLight[el] = nl;
            if (il != light) { light = il; changed = true; }
        }
    });
    if (changed)
        syncLockElementStyles();
}

void WiiUMenuApp::openLockPreview() {
    if (!m_lockScreen || !m_lockCustomizeScreen) return;
    m_lockPreviewActive = true;
    auto initPos = [this](int el, int x, int y) {
        static const int kDefaultX[4] = { 50, 50, 91, 50 };
        static const int kDefaultY[4] = { 25, 13, 8, 50 };
        m_lockPreviewX[el] = static_cast<float>(x >= 0 ? x : kDefaultX[el]);
        m_lockPreviewY[el] = static_cast<float>(y >= 0 ? y : kDefaultY[el]);
    };
    auto initStyle = [this](int el, int scale, int hue, int sat, int light) {
        m_lockPreviewScale[el] = static_cast<float>(std::clamp(scale, 50, 200));
        m_lockPreviewHue[el] = static_cast<float>(std::clamp(hue, 0, 360));
        m_lockPreviewSat[el] = static_cast<float>(std::clamp(sat, 0, 100));
        m_lockPreviewLight[el] = static_cast<float>(std::clamp(light, 0, 100));
    };
    initPos(0, m_config.lockClockX, m_config.lockClockY);
    initPos(1, m_config.lockDateX, m_config.lockDateY);
    initPos(2, m_config.lockBatteryX, m_config.lockBatteryY);
    initPos(3, m_config.lockHintX, m_config.lockHintY);
    initStyle(0, m_config.lockClockScale, m_config.lockClockHue, m_config.lockClockSat,
              m_config.lockClockLight);
    initStyle(1, m_config.lockDateScale, m_config.lockDateHue, m_config.lockDateSat,
              m_config.lockDateLight);
    initStyle(2, m_config.lockBatteryScale, m_config.lockBatteryHue, m_config.lockBatterySat,
              m_config.lockBatteryLight);
    initStyle(3, m_config.lockHintScale, m_config.lockHintHue, m_config.lockHintSat,
              m_config.lockHintLight);
    syncLockElementStyles();
    syncLockCustomizeWallpaper();
    m_lockScreen->setSuspendedTitle(std::string(), false);
    m_lockScreen->setGameArt({}, 0, 0);
    m_lockScreen->setGameIcon({}, 0, 0);
    m_lockScreen->setPreviewElement(m_lockCustomizeScreen->currentTabIndex());
    m_lockScreen->setPreviewMode(
        true, [this]() { closeLockPreview(); },
        [this](int element, LockScreen::PreviewAdjust action) {
            adjustLockElementFromPreview(element, action);
        },
        [this](int element, float dx, float dy) {
            nudgeLockElementFromPreview(element, dx, dy);
        },
        [this](int element, int metric, float delta) {
            adjustLockElementColorFromPreview(element, metric, delta);
        },
        [this](int element, float delta) {
            nudgeLockElementScaleFromPreview(element, delta);
        });
    // Bring Lock above the customization overlay so it is a true fullscreen preview.
    if (m_overlayLayer) {
        m_overlayLayer->removeChild(m_lockScreen.get());
        m_overlayLayer->addChild(m_lockScreen);
    }
    if (m_bgLayer) m_bgLayer->setVisible(true);
    m_lockScreen->rearmInput();
    m_lockScreen->show(/*instant=*/true);
    sampleConsoleBatteryNow();
    focusManager().setFocus(m_lockScreen.get());
}

void WiiUMenuApp::closeLockPreview() {
    if (!m_lockPreviewActive) return;
    m_lockPreviewActive = false;
    if (m_lockScreen) {
        m_lockScreen->setPreviewMode(false);
        m_lockScreen->hide();
    }
    if (m_overlayLayer && m_lockCustomizeScreen) {
        // Put the customization panel back on top and restore focus.
        m_overlayLayer->removeChild(m_lockCustomizeScreen.get());
        m_overlayLayer->addChild(m_lockCustomizeScreen);
        m_lockCustomizeScreen->refreshState(lockCustomizeStateFromConfig());
    }
    if (m_lockCustomizeScreen) {
        focusManager().setFocus(m_lockCustomizeScreen.get());
    }
    if (m_bgLayer) m_bgLayer->setVisible(true);
    if (m_contentLayer) m_contentLayer->setVisible(true);
    if (m_configSaveFuture.valid())
        m_configSaveFuture.wait();
    m_configSaveFuture = m_threadPool.submit([cfg = m_config]() { cfg.save(); });
}

void WiiUMenuApp::createLockCustomizeScreen() {
    if (m_lockCustomizeScreen) return;
    m_lockCustomizeScreen = std::make_shared<LockCustomizeScreen>();
    if (m_overlayLayer) m_overlayLayer->addChild(m_lockCustomizeScreen);
    m_lockCustomizeScreen->setFont(&m_fontNormal);
    m_lockCustomizeScreen->setSmallFont(&m_fontSmall);
    m_lockCustomizeScreen->setTheme(&m_theme);
    m_lockCustomizeScreen->setAccessibilityVoiceEnabled(m_config.accessibilityEnabled);
    m_lockCustomizeScreen->setAccessibilitySpeechPreferences(
        m_config.accessibilitySpeakHints, m_config.accessibilitySpeakPosition);
    m_lockCustomizeScreen->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_lockCustomizeScreen->onActivateSfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_lockCustomizeScreen->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_lockCustomizeScreen->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_lockCustomizeScreen->onPreview([this]() { openLockPreview(); });
    m_lockCustomizeScreen->onChanged([this](const LockCustomizeScreen::State& st) {
        auto copy = [](const LockCustomizeScreen::ElementState& e, bool& vis,
                       int& x, int& y, int& scale, bool& useTheme,
                       int& hue, int& sat, int& light) {
            vis = e.visible; x = e.x; y = e.y; scale = e.scale;
            useTheme = e.useThemeColor; hue = e.hue; sat = e.sat; light = e.light;
        };
        copy(st.clock, m_config.lockShowClock, m_config.lockClockX, m_config.lockClockY,
             m_config.lockClockScale, m_config.lockClockUseThemeColor,
             m_config.lockClockHue, m_config.lockClockSat, m_config.lockClockLight);
        copy(st.date, m_config.lockShowDate, m_config.lockDateX, m_config.lockDateY,
             m_config.lockDateScale, m_config.lockDateUseThemeColor,
             m_config.lockDateHue, m_config.lockDateSat, m_config.lockDateLight);
        copy(st.battery, m_config.lockShowBattery, m_config.lockBatteryX,
             m_config.lockBatteryY, m_config.lockBatteryScale,
             m_config.lockBatteryUseThemeColor, m_config.lockBatteryHue,
             m_config.lockBatterySat, m_config.lockBatteryLight);
        copy(st.hint, m_config.lockShowHint, m_config.lockHintX, m_config.lockHintY,
             m_config.lockHintScale, m_config.lockHintUseThemeColor,
             m_config.lockHintHue, m_config.lockHintSat, m_config.lockHintLight);
        syncLockElementStyles();
    });
    m_lockCustomizeScreen->onClosed([this]() {
        if (m_configSaveFuture.valid())
            m_configSaveFuture.wait();
        m_configSaveFuture = m_threadPool.submit([cfg = m_config]() { cfg.save(); });
        if (m_themeShop && m_themeShop->isActive()) {
            m_navigator.navigate(switchu::navigation::Route::ThemeShop);
            m_themeShop->rebuildCurrentTab();
            focusManager().setFocus(m_themeShop.get());
        } else {
            m_navigator.routeDidClose(switchu::navigation::Route::LockCustomize);
        }
    });
}

LockCustomizeScreen::State WiiUMenuApp::lockCustomizeStateFromConfig() const {
    LockCustomizeScreen::State st;
    auto fill = [](LockCustomizeScreen::ElementState& e, bool v, int x, int y,
                   int scale, bool useTheme, int hue, int sat, int light) {
        e.visible = v; e.x = x; e.y = y; e.scale = scale;
        e.useThemeColor = useTheme; e.hue = hue; e.sat = sat; e.light = light;
    };
    fill(st.clock, m_config.lockShowClock, m_config.lockClockX, m_config.lockClockY,
         m_config.lockClockScale, m_config.lockClockUseThemeColor,
         m_config.lockClockHue, m_config.lockClockSat, m_config.lockClockLight);
    fill(st.date, m_config.lockShowDate, m_config.lockDateX, m_config.lockDateY,
         m_config.lockDateScale, m_config.lockDateUseThemeColor,
         m_config.lockDateHue, m_config.lockDateSat, m_config.lockDateLight);
    fill(st.battery, m_config.lockShowBattery, m_config.lockBatteryX,
         m_config.lockBatteryY, m_config.lockBatteryScale,
         m_config.lockBatteryUseThemeColor, m_config.lockBatteryHue,
         m_config.lockBatterySat, m_config.lockBatteryLight);
    fill(st.hint, m_config.lockShowHint, m_config.lockHintX, m_config.lockHintY,
         m_config.lockHintScale, m_config.lockHintUseThemeColor,
         m_config.lockHintHue, m_config.lockHintSat, m_config.lockHintLight);
    return st;
}

void WiiUMenuApp::openLockCustomizeSettings() {
    createLockCustomizeScreen();
    if (!m_lockCustomizeScreen) return;
    LockCustomizeScreen::State st = lockCustomizeStateFromConfig();
    m_lockCustomizeScreen->setTheme(&m_theme);
    m_lockCustomizeScreen->configure(st);
    m_navigator.navigate(switchu::navigation::Route::LockCustomize);
    m_lockCustomizeScreen->show();
    focusManager().setFocus(m_lockCustomizeScreen.get());
    m_audio.playSfx(Sfx::ModalShow);
}

void WiiUMenuApp::openAutoThemeSettings() {
    ensureAllThemePresets();
    createAutoThemeScreen();
    if (!m_autoThemeScreen) return;

    std::vector<AutoThemeScreen::PresetOption> presets;
    presets.reserve(m_allPresets.size());
    auto& i18nPreset = nxui::I18n::instance();
    for (const auto& p : m_allPresets) {
        AutoThemeScreen::PresetOption opt;
        opt.id = p.id.empty() ? p.name : p.id;
        opt.name = p.name;
        if (p.name == "Default Light")
            opt.name = i18nPreset.tr("autotheme.preset_light", "Light (Default Light)");
        else if (p.name == "Default Dark")
            opt.name = i18nPreset.tr("autotheme.preset_dark", "Dark (Default Dark)");
        presets.push_back(std::move(opt));
    }

    AutoThemeScreen::State st;
    st.mode = m_config.autoThemeMode == "manual" ? 1
            : (m_config.autoThemeMode == "geo" ? 2
            : (m_config.autoThemeMode == "native" ? 3 : 0));
    st.syncNative = m_config.autoThemeSyncNative;
    st.nativeDayDark = m_config.autoThemeNativeDayDark;
    st.nativeNightDark = m_config.autoThemeNativeNightDark;
    st.dayPreset = m_config.autoThemeDayPreset;
    st.nightPreset = m_config.autoThemeNightPreset;
    st.dayStartHour = m_config.autoThemeDayStartHour;
    st.nightStartHour = m_config.autoThemeNightStartHour;
    st.geoResolved = m_config.autoThemeGeoResolved;
    st.geoCity = m_config.autoThemeGeoResolved
        ? (m_config.autoThemeGeoCity.empty()
               ? fmt::format("{:.2f}, {:.2f}", m_config.autoThemeGeoLat, m_config.autoThemeGeoLon)
               : m_config.autoThemeGeoCity)
        : std::string();

    m_autoThemeScreen->setTheme(&m_theme);
    m_autoThemeScreen->configure(st, std::move(presets));
    pushGeoDisplayToScreen(); // fill in computed sunrise/sunset

    m_navigator.navigate(switchu::navigation::Route::AutoTheme);
    m_autoThemeScreen->show();
    focusManager().setFocus(m_autoThemeScreen.get());
    m_audio.playSfx(Sfx::ModalShow);
}

void WiiUMenuApp::refreshAutoThemeSummary() {
    if (!m_themeShop) return;
    auto& i18n = nxui::I18n::instance();
    std::string summary;
    if (m_config.autoThemeMode == "manual") {
        summary = fmt::format("{} ({:02d}:00 / {:02d}:00)",
                              i18n.tr("autotheme.summary.manual", "Manual hours"),
                              std::clamp(m_config.autoThemeDayStartHour, 0, 23),
                              std::clamp(m_config.autoThemeNightStartHour, 0, 23));
    } else if (m_config.autoThemeMode == "geo") {
        summary = i18n.tr("autotheme.summary.geo", "Geolocation (IP)");
    } else if (m_config.autoThemeMode == "native") {
        summary = i18n.tr("autotheme.summary.native", "Native Switch theme");
    } else {
        summary = i18n.tr("autotheme.summary.off", "Off");
    }
    m_themeShop->setAutoThemeSummary(summary);
}

void WiiUMenuApp::createControllerTest() {
    if (m_controllerTest) return;
    m_controllerTest = std::make_shared<ControllerTestScreen>();
    if (m_overlayLayer) m_overlayLayer->addChild(m_controllerTest);
    m_controllerTest->setFont(&m_fontNormal);
    m_controllerTest->setSmallFont(&m_fontSmall);
    m_controllerTest->setTheme(&m_theme);
    m_controllerTest->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_controllerTest->setInput(&app().input());
    m_controllerTest->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_controllerTest->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_controllerTest->onClosed([this]() {
        if (m_navigator.route() == switchu::navigation::Route::ControllerTest) {
            if (m_settings && m_settings->isActive())
                m_navigator.navigate(switchu::navigation::Route::Settings);
            else
                m_navigator.resetToHome();
        }
        if (m_settings && m_settings->isActive())
            focusManager().setFocus(m_settings.get());
    });
}

void WiiUMenuApp::createProfileCarousel() {
    if (m_profileCarousel) return;
    m_profileCarousel = std::make_shared<ProfileCarouselScreen>();
    if (m_overlayLayer) m_overlayLayer->addChild(m_profileCarousel);
    m_profileCarousel->setFont(&m_fontNormal);
    m_profileCarousel->setSmallFont(&m_fontSmall);
    m_profileCarousel->setTheme(&m_theme);
    m_profileCarousel->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_profileCarousel->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_profileCarousel->onLockSfx([this]() { m_audio.playSfx(Sfx::ConfirmPositive); });
    m_profileCarousel->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_profileCarousel->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_profileCarousel->onLockProfile([this](std::optional<AccountUid> uid) {
        setLockedProfile(uid);
    });
    m_profileCarousel->onOpenProfile([this](AccountUid uid) {
        m_audio.playSfx(Sfx::Activate);
        m_profileCarousel->hide();
#ifdef SWITCHU_MENU
        // The leave capture waits for the carousel to finish fading out.
        scheduleLeaveCapture([this, uid]() { m_launcher.launchUserPage(uid); });
#else
        (void)uid;
#endif
    });
    m_profileCarousel->onAddUser([this]() {
        m_audio.playSfx(Sfx::Activate);
        m_profileCarousel->hide();
#ifdef SWITCHU_MENU
        scheduleLeaveCapture([this]() { m_launcher.launchUserCreator(); });
#endif
    });
    m_profileCarousel->onClosed([this]() {
        if (m_navigator.route() != switchu::navigation::Route::ProfileSelect)
            return;
        m_navigator.resetToHome();
        if (m_profileLock)
            focusManager().setFocus(m_profileLock.get());
    });
}

void WiiUMenuApp::openProfileCarousel() {
    createProfileCarousel();
    if (!m_profileCarousel || m_profileCarousel->isActive())
        return;
    refreshProfileLockButton();
    m_navigator.navigate(switchu::navigation::Route::ProfileSelect);
    m_profileCarousel->show();
    focusManager().setFocus(m_profileCarousel.get());
}

void WiiUMenuApp::createThemeShop() {
    if (m_themeShop) return;

    auto showThemeShopInfo = [this](const std::string& title, const std::string& message) {
        if (!m_dialog) return;
        m_dialogReturnFocus = focusManager().current();
        m_dialog->show(title, message,
                       {{nxui::I18n::instance().tr("button.ok", "OK"), {}, true}});
        focusManager().setFocus(m_dialog.get());
    };
    auto queueThemeTransfer = [this, showThemeShopInfo](const std::string& themeId, bool applyAfterInstall) {
        if (!m_themeShop)
            return;

        const auto* entry = m_themeShop->findCommunityThemeEntry(themeId);
        if (!entry) {
            auto& i18n = nxui::I18n::instance();
            showThemeShopInfo(i18n.tr("sidebar.theme_shop", "Theme Shop"),
                              i18n.tr("themeshop.community.selected_missing",
                                      "The selected community theme is no longer available in the catalog."));
            return;
        }

        ThemeCatalogClient::Entry entryCopy = *entry;
        ThemePackageInstaller::Mode mode = applyAfterInstall
            ? ThemePackageInstaller::Mode::InstallAndApply
            : ThemePackageInstaller::Mode::InstallOnly;
        std::string destination = ThemePackageInstaller::destinationRootFor(entryCopy.id, mode);

        auto startTransfer = [this, entryCopy, applyAfterInstall]() {
            startThemePackageTransfer(entryCopy, applyAfterInstall);
        };

        // Finish any in-flight uninstall before we decide "already installed".
        if (m_themeDeleteFuture.valid()) {
            m_themeDeleteFuture.wait();
            m_themeDeleteFuture = {};
        }

        // Only a real package (theme.json) counts. Empty/orphan folders left by a
        // failed async delete used to trigger a bogus "Replace Installed Theme".
        const bool packagePresent = pathExists(joinPath(destination, "theme.json"));
        if (!packagePresent) {
            if (pathExists(destination)) {
                const bool cleaned = removeDirectoryRecursive(destination);
                DebugLog::log("[themeshop] cleared orphan theme folder before install: %s (%s)",
                              safeLogPath(destination), cleaned ? "ok" : "failed");
            }
            startTransfer();
            return;
        }

        auto& i18n = nxui::I18n::instance();
        if (!m_dialog) {
            startTransfer();
            return;
        }

        m_dialogReturnFocus = focusManager().current();
        m_dialog->show(
            applyAfterInstall
                ? i18n.tr("themeshop.community.overwrite_apply_title", "Replace And Apply Theme")
                : i18n.tr("themeshop.community.overwrite_install_title", "Replace Installed Theme"),
            applyAfterInstall
                ? i18n.tr("themeshop.community.overwrite_apply_message",
                          "A package with this theme ID is already installed. Replace it with the GitHub version, then apply it?")
                : i18n.tr("themeshop.community.overwrite_install_message",
                          "A package with this theme ID is already installed. Replace it with the version from GitHub?"),
            {
                {i18n.tr("button.cancel", "Cancel"), {}, true},
                {i18n.tr("button.replace", "Replace"), [startTransfer]() { startTransfer(); }, true}
            },
            1,
            {});
        focusManager().setFocus(m_dialog.get());
    };
    auto clearCompletedThemeTransferState = [this]() {
        if (!m_themePackageTransfer)
            return;

        bool isRunning = false;
        {
            std::lock_guard<std::mutex> lk(m_themePackageTransfer->mutex);
            isRunning = m_themePackageTransfer->state.isRunning();
        }

        if (isRunning)
            return;

        m_themePackageTransfer.reset();
        m_themePackageTransferUiRevision = 0;
        m_themePackageTransferHandledRevision = 0;
        if (m_themeShop) {
            ThemeTransferState cleared;
            m_themeShop->setPackageTransferState(cleared, {}, false);
        }
    };

    m_themeShop = std::make_shared<ThemeShopScreen>();
    if (m_overlayLayer) {
        m_overlayLayer->addChild(m_themeShop);
    }
    m_themeShop->setFont(&m_fontNormal);
    m_themeShop->setSmallFont(&m_fontSmall);
    m_themeShop->setIconFont(&m_fontMaterial);
    m_themeShop->setTheme(&m_theme);
    m_themeShop->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_themeShop->setInstantCursorMotion(m_config.cursorMotionMode == 1);
    m_themeShop->setThreadPool(&m_threadPool);
    m_themeShop->setRenderContext(&app().gpu(), &app().renderer());
    m_themeShop->setMusicState(m_audio.isPlaying(), m_audio.volume(), m_audio.sfxVolume());
    m_themeShop->setGridLayoutState(m_config.gridColumns, m_config.gridRows);
    m_themeShop->setActionHintStyleState(m_config.actionHintStyle);
    m_themeShop->setSortLargeTilesState(m_config.sortLargeTiles);
    m_themeShop->setBatterySaverState(m_config.batterySaver);
    m_themeShop->setLockScreenState(m_config.lockScreenEnabled);
    m_themeShop->setPowerButtonAction(m_config.powerButtonAction);
    m_themeShop->setLockScreenClockFontState(m_config.lockScreenClockFont);
    m_themeShop->setLockClockFontContext(
        SD_ASSETS,
        m_loadedRegularFontPath.empty()
            ? std::string(SD_ASSETS) + "/fonts/DejaVuSans.ttf"
            : m_loadedRegularFontPath);
    {
        PerfProbe probeFonts("themeshop.refreshState lockClockFonts", 8);
        refreshLockClockFontEntries();
    }
    m_themeShop->setFrameTapLiteEngaged(false);
    m_themeShop->setIconContrastAdaptState(m_config.iconContrastAdapt);
    m_themeShop->setLockScreenTransitionState(m_config.lockScreenTransition);
    m_themeShop->setLockScreenZoomDirState(m_config.lockScreenZoomDir);
    m_themeShop->setLockScreenWipeDirState(m_config.lockScreenWipeDir);
    {
        PerfProbe probeAuth("themeshop.refreshState lockAuth", 8);
        syncLockAuthToThemeShop();
    }
    m_themeShop->setThemeLockClockFontOverrideState(m_config.themeLockClockFontOverride);
    m_themeShop->setThemeIconPackOverrideState(m_config.themeIconPackOverride);
    m_themeShop->setCustomizeBackgroundOverrideState(m_config.customizeBackgroundOverride);
    m_themeShop->setCustomizePaletteOverrideState(m_config.customizePaletteOverride);
    m_themeShop->setCustomizePageState(m_config.rememberedCustomizePage);
    // Opening the shop refreshes this, so keep it off the HOME return path.
    if (m_deferredInitialAssetFrames == 0)
        refreshCustomizeThemeShopState();
    m_themeShop->setThemeMusicOverrideState(m_config.themeMusicOverride);
    m_themeShop->setThemeMusicAddToPlaylistState(m_config.themeMusicAddToPlaylist);
    m_themeShop->setThemeMusicPlayOnApplyState(m_config.themeMusicPlayOnApply);
    m_themeShop->setMusicResumePositionState(m_config.musicResumePosition);
    m_themeShop->setThemeMatchAccent(m_activeColors.accentH,
                                     m_activeColors.accentS,
                                     m_activeColors.accentL);
    {
        std::unordered_map<std::string, ThemeShopScreen::IconPackTintState> tints;
        for (const auto& [packId, tint] : m_config.iconPackTints) {
            ThemeShopScreen::IconPackTintState state;
            state.enabled = tint.enabled;
            state.flatten = tint.flatten;
            state.grayscale = tint.grayscale;
            state.matchTheme = tint.matchTheme;
            state.hue = tint.hue;
            state.sat = tint.sat;
            state.light = tint.light;
            tints[packId] = state;
        }
        m_themeShop->setIconPackTintState(tints);
    }
    m_themeShop->setInputSource(&app().input());
    refreshAutoThemeSummary();
    m_themeShop->setCursorMotionModeState(m_config.cursorMotionMode);
    m_themeShop->setShowPageArrowsState(m_config.showPageArrows);
    m_themeShop->setInfiniteScrollGridState(m_config.infiniteScrollGrid);
    m_themeShop->setInfiniteScrollDynamicLineState(m_config.infiniteScrollDynamicLine);
    m_themeShop->setPageEdgeJumpHoldState(m_config.pageEdgeJumpHold);
    m_themeShop->setGiftWrapNewInstallsState(m_config.giftWrapNewInstalls);
    m_themeShop->setHideSideRailsState(m_config.hideSideRails);
    m_themeShop->setRememberMenuPositionState(m_config.rememberMenuPosition);
    m_themeShop->setBackgroundShapesState(m_config.backgroundShapesEnabled);
    m_themeShop->setPageTransitionModeState(m_config.pageTransitionMode);
    m_themeShop->setLaunchAnimationStyleState(m_config.launchAnimationStyle);
    m_themeShop->setAccessibilityVoiceEnabled(m_config.accessibilityEnabled);
    m_themeShop->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                   m_config.accessibilitySpeakPosition);
    m_themeShop->onSearchRequest([this](const std::string& current) {
        requestTextEntry(nxui::I18n::instance().tr("hint.search", "Search"),
            nxui::I18n::instance().tr("themeshop.search.guide", "Search themes"),
            current, 64, false, [this](const std::string& query) {
                if (m_themeShop) m_themeShop->setSearchQuery(query);
            });
    });

    m_themeShop->onMusicEnabledChange([this](bool enabled) {
        m_config.musicEnabled = enabled;
        if (enabled)
            m_audio.play();
        else
            m_audio.pause();
        persistMusicPlaybackState(false);
        m_config.save();
    });
    m_themeShop->onMusicVolumeChange([this](float v) {
        m_audio.setVolume(v);
        m_config.musicVolume = v;
    });
    m_themeShop->onSfxVolumeChange([this](float v) {
        m_audio.setSfxVolume(v);
        m_config.sfxVolume = v;
    });
    m_themeShop->onGridColumnsChange([this](int cols) {
        cols = std::clamp(cols, 1, 8);
        if (m_config.gridColumns == cols)
            return;
        m_config.gridColumns = cols;
        reflowHomeGrid();
    });
    m_themeShop->onGridRowsChange([this](int rows) {
        rows = std::clamp(rows, 1, 5);
        if (m_config.gridRows == rows)
            return;
        m_config.gridRows = rows;
        reflowHomeGrid();
    });
    m_themeShop->onActionHintStyleChange([this](int style) {
        m_config.actionHintStyle = style == 0 ? "panel" : "capsules";
    });
    m_themeShop->onSortLargeTilesChange([this](bool enabled) {
        if (m_config.sortLargeTiles == enabled)
            return;
        m_config.sortLargeTiles = enabled;
        m_config.save();
        reflowHomeGrid();
    });
    m_themeShop->onBatterySaverChange([this](bool enabled) {
        applyBatterySaver(enabled);
    });
    m_themeShop->onLockScreenChange([this](bool enabled) {
        if (m_config.lockScreenEnabled == enabled)
            return;
        auto apply = [this, enabled]() {
            m_config.lockScreenEnabled = enabled;
            m_config.save();
            if (m_quickSettings)
                m_quickSettings->setLockScreenEnabled(enabled);
            if (m_themeShop)
                m_themeShop->setLockScreenState(enabled);
#ifdef SWITCHU_MENU
            switchu::menu::smi_cmd::setLockScreen(enabled, m_config.powerButtonAction);
#endif
        };
        // Turning Lock off skips Sign-in on the next boot/sleep/wake. If a
        // secret is set, require it even when "Require Sign-in to change
        // settings" is off — otherwise anyone on HOME can disable Lock.
        if (!enabled && m_lockAuthStore.isEnabled()) {
            if (m_themeShop)
                m_themeShop->setLockScreenState(true);
            gateLockAuthSettingsChange(std::move(apply), true);
            return;
        }
        apply();
    });
    m_themeShop->onPowerButtonActionChange([this](int action) {
        action = std::clamp(action, 0, 2);
        if (m_config.powerButtonAction == action)
            return;
        m_config.powerButtonAction = action;
        m_config.save();
#ifdef SWITCHU_MENU
        switchu::menu::smi_cmd::setLockScreen(m_config.lockScreenEnabled, action);
#endif
    });
    m_themeShop->onLockScreenClockFontChange([this](const std::string& id) {
        if (m_config.lockScreenClockFont == id)
            return;
        m_config.lockScreenClockFont = id;
        m_config.save();
        applyLockScreenClockFont();
    });
    m_themeShop->onLockAuthSetup([this](int mode) {
        beginLockAuthEnroll(mode);
    });
    m_themeShop->onLockAuthDisable([this]() {
        beginLockAuthDisable();
    });
    m_themeShop->onLockAuthGuardChange([this](bool enabled) {
        if (!m_lockAuthStore.isEnabled()) {
            m_config.lockAuthGuardSettings = enabled;
            m_config.save();
            return;
        }
        if (!m_config.lockAuthGuardSettings && enabled) {
            m_config.lockAuthGuardSettings = true;
            m_config.save();
            syncLockAuthToThemeShop();
            return;
        }
        if (m_config.lockAuthGuardSettings && !enabled) {
            gateLockAuthSettingsChange([this]() {
                m_config.lockAuthGuardSettings = false;
                m_config.save();
                syncLockAuthToThemeShop();
            });
            syncLockAuthToThemeShop();
            return;
        }
        m_config.lockAuthGuardSettings = enabled;
        m_config.save();
    });
    m_themeShop->onAutoThemeOpen([this]() { openAutoThemeSettings(); });
    m_themeShop->onShowPageArrowsChange([this](bool enabled) {
        if (m_config.showPageArrows == enabled)
            return;
        m_config.showPageArrows = enabled;
        m_config.save();
    });
    m_themeShop->onInfiniteScrollGridChange([this](bool enabled) {
        if (m_config.infiniteScrollGrid == enabled)
            return;
        m_config.infiniteScrollGrid = enabled;
        m_iconStreamer.setPageWrap(infiniteScrollActive());
        m_config.save();
    });
    m_themeShop->onInfiniteScrollDynamicLineChange([this](bool enabled) {
        if (m_config.infiniteScrollDynamicLine == enabled)
            return;
        m_config.infiniteScrollDynamicLine = enabled;
        if (m_grid)
            m_grid->setLineWrap(enabled);
        m_iconStreamer.setPageWrap(infiniteScrollActive());
        m_config.save();
    });
    m_themeShop->onPageEdgeJumpHoldChange([this](bool enabled) {
        if (m_config.pageEdgeJumpHold == enabled)
            return;
        m_config.pageEdgeJumpHold = enabled;
        m_config.save();
    });
    m_themeShop->onGiftWrapNewInstallsChange([this](bool enabled) {
        setGiftWrapNewInstalls(enabled);
    });
    m_themeShop->onHideSideRailsChange([this](bool hidden) {
        setHideSideRails(hidden);
    });
    m_themeShop->onRememberMenuPositionChange([this](bool enabled) {
        if (m_config.rememberMenuPosition == enabled)
            return;
        m_config.rememberMenuPosition = enabled;
        m_config.save();
    });
    m_themeShop->onBackgroundShapesChange([this](bool enabled) {
        if (m_config.backgroundShapesEnabled == enabled)
            return;
        m_config.backgroundShapesEnabled = enabled;
        m_config.save();
        if (m_background) {
            auto backgroundConfig = m_background->config();
            backgroundConfig.shapesEnabled = enabled;
            m_background->setConfig(backgroundConfig);
        }
    });
    m_themeShop->onCursorMotionModeChange([this](int mode) {
        m_config.cursorMotionMode = std::clamp(mode, 0, 1);
        syncCursorMotionForInput();
        updateCursor();
    });
    m_themeShop->onPageTransitionModeChange([this](int mode) {
        m_config.pageTransitionMode = std::clamp(mode, 0, 1);
        if (m_grid)
            m_grid->setSlideTransition(m_config.pageTransitionMode == 0);
        m_config.save();
    });
    m_themeShop->onLaunchAnimationStyleChange([this](int style) {
        m_config.launchAnimationStyle = std::clamp(style, 0, 1);
        m_config.save();
    });
    m_themeShop->onNextTrack([this]() {
        m_audio.nextTrack();
        m_audio.playSfx(Sfx::ConfirmPositive);
    });
    m_themeShop->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_themeShop->onActivateSfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_themeShop->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_themeShop->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_themeShop->onAccessibilityStructuredAnnouncement([this](const std::string& context,
                                                              const std::string& position,
                                                              const std::string& summary,
                                                              bool forceRepeat,
                                                              bool forceContext) {
        m_accessibility.announceStructuredFocus(context, position, summary, forceRepeat, forceContext);
    });
    m_themeShop->onToggleSfx([this](bool on) {
        m_audio.playSfx(on ? Sfx::ThemeToggle : Sfx::ToggleOff);
    });
    m_themeShop->onSliderSfx([this](bool up) {
        m_audio.playSfx(up ? Sfx::SliderUp : Sfx::SliderDown);
    });
    m_themeShop->onNetConnectRequest([this]() {
        m_pendingNetConnect = true;
        if (m_themeShop) m_themeShop->hide();
        m_navigator.resetToHome();
    });
        m_themeShop->onIconContrastAdaptChange([this](bool enabled) {
        if (m_config.iconContrastAdapt == enabled)
            return;
        m_config.iconContrastAdapt = enabled;
        m_config.save();
        syncColourIconContrast();
    });
    m_themeShop->onLockScreenTransitionChange([this](int mode) {
        mode = std::clamp(mode, 0, 3);
        if (m_config.lockScreenTransition == mode)
            return;
        m_config.lockScreenTransition = mode;
        m_config.save();
        if (m_lockScreen)
            m_lockScreen->setTransition(static_cast<LockScreen::Transition>(mode));
    });
    m_themeShop->onLockScreenZoomDirChange([this](int dir) {
        dir = std::clamp(dir, 0, 1);
        if (m_config.lockScreenZoomDir == dir)
            return;
        m_config.lockScreenZoomDir = dir;
        m_config.save();
        if (m_lockScreen)
            m_lockScreen->setZoomDir(dir);
    });
    m_themeShop->onLockScreenWipeDirChange([this](int dir) {
        dir = std::clamp(dir, 0, 3);
        if (m_config.lockScreenWipeDir == dir)
            return;
        m_config.lockScreenWipeDir = dir;
        m_config.save();
        if (m_lockScreen)
            m_lockScreen->setWipeDir(dir);
    });
    m_themeShop->onLockElementsCustomize([this]() { openLockCustomizeSettings(); });
    m_themeShop->onThemeLockClockFontOverrideChange([this](bool enabled) {
        if (m_config.themeLockClockFontOverride == enabled)
            return;
        m_config.themeLockClockFontOverride = enabled;
        m_config.save();
    });
    m_themeShop->onThemeIconPackOverrideChange([this](bool enabled) {
        if (m_config.themeIconPackOverride == enabled)
            return;
        m_config.themeIconPackOverride = enabled;
        m_config.save();
    });
    m_themeShop->onCustomizeBackgroundOverrideChange([this](bool enabled) {
        if (m_config.customizeBackgroundOverride == enabled)
            return;
        m_config.customizeBackgroundOverride = enabled;
        themeshop::customize::setExternalWallpaperOverride(enabled);
        m_config.save();
        m_forceThemeResourceReload = true;
        rebuildThemeFromColors();
        syncLockCustomizeWallpaper();
        refreshCustomizeThemeShopState();
        if (m_themeShop)
            m_themeShop->rebuildCurrentTab();
    });
    m_themeShop->onCustomizePaletteOverrideChange([this](bool enabled) {
        if (m_config.customizePaletteOverride == enabled)
            return;
        m_config.customizePaletteOverride = enabled;
        if (enabled) {
            if (themeshop::customize::hasSavedPalette())
                m_activeColors = themeshop::customize::loadPalette();
            else
                themeshop::customize::savePalette(m_activeColors);
            if (themeshop::customize::hasSavedMode())
                m_activeMode = themeshop::customize::loadMode(m_activeMode);
            else
                themeshop::customize::saveMode(m_activeMode);
        } else if (ThemePreset* preset = findPresetPtr(m_activePresetName)) {
            m_activeColors = preset->colors;
            m_activeMode = preset->mode;
        }
        m_config.save();
        // Match-theme pack tints (incl. side-rail title faces) follow active accent.
        rematchIconPackTintsToTheme(/*syncSidebar=*/false);
        applyActivePackHslToSidebar();
        rebuildThemeFromColors();
        syncColourIconContrast();
        refreshCustomizeThemeShopState();
    });
    m_themeShop->onCustomizeModeChange([this](int modeIndex) {
        const nxui::ThemeMode mode = modeIndex
            ? nxui::ThemeMode::Light
            : nxui::ThemeMode::Dark;
        themeshop::customize::saveMode(mode);
        m_activeMode = mode;
        // Mode rides with the palette override layer.
        if (!m_config.customizePaletteOverride) {
            m_config.customizePaletteOverride = true;
            if (!themeshop::customize::hasSavedPalette())
                themeshop::customize::savePalette(m_activeColors);
            m_config.save();
            if (m_themeShop)
                m_themeShop->setCustomizePaletteOverrideState(true);
        }
        rebuildThemeFromColors();
        refreshCustomizeThemeShopState();
        if (m_themeShop)
            m_themeShop->rebuildCurrentTab();
    });
    m_themeShop->onCustomizePageChange([this](int page) {
        m_config.rememberedCustomizePage = std::clamp(page, 0, 1);
        m_config.save();
    });
    m_themeShop->onCustomizeWallpaperSelect([this](int slot) {
        openCustomizeWallpaperPicker(slot);
    });
    m_themeShop->onCustomizeWallpaperAdjust([this](int slot) {
        openCustomizeWallpaperAdjust(slot);
    });
    m_themeShop->onCustomizeWallpaperClear([this](int slot) {
        clearCustomizeWallpaperSlot(slot);
    });
    m_themeShop->onCustomizePaletteAdjust([this](int colorIndex) {
        openCustomizePaletteAdjust(colorIndex);
    });
    m_themeShop->onCustomizeUiFontChange([this](const std::string& regular,
                                               const std::string& small) {
        themeshop::customize::saveUiFontIds(regular, small);
        if (m_config.customizeBackgroundOverride) {
            m_forceThemeResourceReload = true;
            rebuildThemeFromColors();
        }
    });
    m_themeShop->onCustomizePaletteChange([this](const ThemeColorSet& colors) {
        themeshop::customize::savePalette(colors);
        if (m_config.customizePaletteOverride) {
            m_activeColors = colors;
            rematchIconPackTintsToTheme(/*syncSidebar=*/false);
            applyActivePackHslToSidebar();
            rebuildThemeFromColors();
            syncColourIconContrast();
        }
    });
    m_themeShop->onCustomizePaletteReset([this]() {
        themeshop::customize::clearPalette();
        if (ThemePreset* preset = findPresetPtr(m_activePresetName))
            m_activeColors = preset->colors;
        if (m_config.customizePaletteOverride) {
            rematchIconPackTintsToTheme(/*syncSidebar=*/false);
            applyActivePackHslToSidebar();
            rebuildThemeFromColors();
            syncColourIconContrast();
        }
        refreshCustomizeThemeShopState();
        if (m_themeShop)
            m_themeShop->rebuildCurrentTab();
    });
    m_themeShop->onThemeMusicOverrideChange([this](bool enabled) {
        if (m_config.themeMusicOverride == enabled)
            return;
        m_config.themeMusicOverride = enabled;
        m_config.save();
    });
    m_themeShop->onThemeMusicAddToPlaylistChange([this](bool enabled) {
        if (m_config.themeMusicAddToPlaylist == enabled)
            return;
        m_config.themeMusicAddToPlaylist = enabled;
        m_config.save();
    });
    m_themeShop->onThemeMusicPlayOnApplyChange([this](bool enabled) {
        if (m_config.themeMusicPlayOnApply == enabled)
            return;
        m_config.themeMusicPlayOnApply = enabled;
        m_config.save();
    });
    m_themeShop->onMusicResumePositionChange([this](bool enabled) {
        if (m_config.musicResumePosition == enabled)
            return;
        m_config.musicResumePosition = enabled;
        m_audio.setResumePositionEnabled(enabled);
        m_config.save();
    });
    m_themeShop->onIconPackTintChange([this](const std::string& packId,
                                             const ThemeShopScreen::IconPackTintState& tint) {
        AppConfig::IconPackTint cfg;
        cfg.enabled = tint.enabled;
        cfg.flatten = tint.flatten;
        cfg.grayscale = tint.grayscale;
        cfg.matchTheme = tint.matchTheme;
        cfg.hue = std::clamp(tint.hue, 0.f, 1.f);
        cfg.sat = std::clamp(tint.sat, 0.f, 1.f);
        cfg.light = std::clamp(tint.light, 0.f, 1.f);
        const AppConfig::IconPackTint previous = m_config.iconPackTintFor(packId);
        if (previous.enabled == cfg.enabled
            && previous.flatten == cfg.flatten
            && previous.grayscale == cfg.grayscale
            && previous.matchTheme == cfg.matchTheme
            && std::fabs(previous.hue - cfg.hue) < 0.0005f
            && std::fabs(previous.sat - cfg.sat) < 0.0005f
            && std::fabs(previous.light - cfg.light) < 0.0005f)
            return;
        m_config.setIconPackTint(packId, cfg);
        m_config.save();
        const std::string activeId = m_config.iconPack.empty()
            ? switchu::icons::kDefaultPackId : m_config.iconPack;
        const std::string id = packId.empty() ? switchu::icons::kDefaultPackId : packId;
        if (id == activeId)
            syncColourIconContrast();
    });
    m_themeShop->onIconPackApply([this](const std::string& packId) {
        applyIconPack(packId);
    });
    m_themeShop->onIconPackDownload([this](const std::string& packId) {
        const auto* entry = findCatalogIconEntry(packId);
        if (!entry)
            return;
        startIconPackTransfer(*entry, false);
    });
    m_themeShop->onIconPackDownloadApply([this](const std::string& packId) {
        const auto* entry = findCatalogIconEntry(packId);
        if (!entry)
            return;
        startIconPackTransfer(*entry, true);
    });
    m_themeShop->onIconPackDelete([this](const std::string& packId) {
        auto& i18n = nxui::I18n::instance();
        if (!m_dialog) return;
        m_dialogReturnFocus = focusManager().current();
        m_dialog->show(
            i18n.tr("themeshop.icons.remove", "Remove Icon Pack"),
            i18n.tr("themeshop.icons.remove_confirm",
                    "Delete this icon pack from the console?"),
            {{i18n.tr("button.cancel", "Cancel"), {}, false},
             {i18n.tr("themeshop.installed.remove_confirm_yes", "Remove"),
              [this, packId]() { removeIconPack(packId); }, true}});
        focusManager().setFocus(m_dialog.get());
    });
    m_themeShop->onIconCatalogUpdated([this]() {
        // Only the Icons list depends on the catalog; skip the theme scan.
        refreshThemeShopIconPackEntries();
    });
    m_themeShop->onThemeShopApply([this](const std::string& presetId) {
        DebugLog::log("[theme-apply] request from Theme Shop: preset=%s", presetId.c_str());
        ThemePreset* preset = findPresetPtr(presetId);
        if (!preset) {
            DebugLog::log("[theme-apply] preset not found: %s", presetId.c_str());
            return;
        }

        activateThemePreset(preset, true);
    });
    m_themeShop->onThemeShopDelete([this](const std::string& presetId) {
        auto& i18n = nxui::I18n::instance();
        ThemePreset* preset = findPresetPtr(presetId);
        if (!preset || preset->source == ThemePresetSource::BuiltIn) {
            if (!m_dialog) return;
            m_dialogReturnFocus = focusManager().current();
            m_dialog->show(
                i18n.tr("themeshop.installed.remove", "Remove Theme"),
                i18n.tr("settings.theme.builtin_readonly", "Built-in presets cannot be modified."),
                {{ i18n.tr("button.ok", "OK"), {}, true }});
            focusManager().setFocus(m_dialog.get());
            return;
        }

        if (!m_dialog) {
            deletePreset(presetId);
            return;
        }
        m_dialogReturnFocus = focusManager().current();
        m_dialog->show(
            i18n.tr("themeshop.installed.remove", "Remove Theme"),
            i18n.tr("themeshop.installed.remove_confirm",
                    "Remove this theme from the console?"),
            {{i18n.tr("button.cancel", "Cancel"), {}, false},
             {i18n.tr("themeshop.installed.remove_confirm_yes", "Remove"),
              [this, presetId]() { deletePreset(presetId); }, true}});
        focusManager().setFocus(m_dialog.get());
    });
    m_themeShop->onThemeShopDownload([queueThemeTransfer](const std::string& themeId) {
        queueThemeTransfer(themeId, false);
    });
    m_themeShop->onThemeShopDownloadInstall([queueThemeTransfer](const std::string& themeId) {
        queueThemeTransfer(themeId, true);
    });
    m_themeShop->onDialogRequest([this](const std::string& title,
                                        const std::string& msg,
                                        std::vector<ThemeShopScreen::DialogButtonDef> buttons) {
        if (!m_dialog) return;
        std::vector<OverlayDialog::ButtonDef> dlgButtons;
        bool preserveReturnFocus = (m_dialog && m_dialog->isActive() && focusManager().current() == m_dialog.get() && m_dialogReturnFocus != nullptr);
        for (size_t i = 0; i < buttons.size(); ++i) {
            auto cb = buttons[i].onPress;
            bool isLast = (i == buttons.size() - 1);
            if (buttons.size() == 1) {
                dlgButtons.push_back({buttons[i].label, [this, cb]() {
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    m_dialog->hide();
                    if (cb) cb();
                }, true});
            } else if (isLast) {
                dlgButtons.push_back({buttons[i].label, [cb]() { if (cb) cb(); }, true});
            } else {
                dlgButtons.push_back({buttons[i].label, [this, cb]() {
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    m_dialog->hide();
                    if (cb) cb();
                }, true});
            }
        }
        if (!preserveReturnFocus)
            m_dialogReturnFocus = focusManager().current();
        m_dialog->show(title, msg, std::move(dlgButtons));
        focusManager().setFocus(m_dialog.get());
    });
    m_themeShop->onTabRemember([this](int tab) {
        if (!m_config.rememberMenuPosition)
            return;
        if (m_config.rememberedThemeShopTab == tab)
            return;
        m_config.rememberedThemeShopTab = std::max(0, tab);
    });
    m_themeShop->onClosed([this, clearCompletedThemeTransferState]() {
        m_navigator.routeDidClose(switchu::navigation::Route::ThemeShop);
        // Never block HOME on a mid-flight config write — queue after ready only.
        if (m_configSaveFuture.valid()
            && m_configSaveFuture.wait_for(std::chrono::milliseconds(0))
                == std::future_status::ready) {
            m_configSaveFuture.get();
        }
        m_configSaveFuture = m_threadPool.submit([cfg = m_config]() {
            cfg.save();
        });
        DebugLog::log("[config] save queued");
        clearCompletedThemeTransferState();
        // Theme Shop reclaim drops Frame Tap browse to focus-only. Boot remount
        // grace only restores when m_ftRemountBrowseRestored is still false, so
        // closing the shop has to put posters and neighbour tiles back itself.
        // A fresh NeedHeadroom hold keeps the art down until remount grace.
        if (m_frameTapLightActive
            && m_iconStreamer.pageCacheRadiusCap() == 0
            && !(m_ftHeadroomHoldActive && !m_ftRemountBrowseRestored)) {
            restoreFrameTapLightBrowse("theme-shop-close");
        }
        // Same soft-land as Settings / Game Options — Theme Shop used to dump
        // straight into full shelf streamer + hero preload after a GPU-busy hide.
        paceShelfAfterOverlayClose();
        if (isCurrentFocusableWidget(m_sidebar.themeShopButton())) {
            m_suppressNextNavigateSfx = true;
            focusManager().setFocus(m_sidebar.themeShopButton());
        }
    });

}

namespace {

void appendThemeRootFingerprint(const char* rootDir, std::string& sig) {
    std::error_code ec;
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(rootDir, ec)) {
        if (ec)
            break;
        if (!entry.is_directory(ec)) {
            ec.clear();
            continue;
        }
        names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        const std::string manifest = std::string(rootDir) + "/" + name + "/theme.json";
        std::uint64_t size = 0;
        ec.clear();
        if (std::filesystem::is_regular_file(manifest, ec))
            size = static_cast<std::uint64_t>(std::filesystem::file_size(manifest, ec));
        sig += name;
        sig += ':';
        sig += std::to_string(size);
        sig += ';';
    }
}

std::string themePresetFingerprint() {
    std::string sig;
    std::error_code ec;
    constexpr const char* kUserPresetsPath = "sdmc:/config/SwitchU/theme_presets.ini";
    if (std::filesystem::is_regular_file(kUserPresetsPath, ec))
        sig += std::to_string(static_cast<std::uint64_t>(
            std::filesystem::file_size(kUserPresetsPath, ec)));
    else
        sig += '0';
    sig += '|';
    appendThemeRootFingerprint(kShopThemesDir, sig);
    sig += '|';
    appendThemeRootFingerprint(kManualThemesDir, sig);
    return sig;
}

} // namespace

void WiiUMenuApp::loadStartupThemePresets() {
    const auto started = std::chrono::steady_clock::now();
    std::vector<ThemePreset> presets = ThemePreset::builtInPresets();
    auto userPresets = ThemePreset::loadUserPresets();
    presets.insert(presets.end(), userPresets.begin(), userPresets.end());

    std::vector<std::string> wanted{m_config.themePreset};
    if (m_config.autoThemeMode == "manual" || m_config.autoThemeMode == "geo") {
        wanted.push_back(m_config.autoThemeDayPreset);
        wanted.push_back(m_config.autoThemeNightPreset);
    }
    bool complete = true;
    for (const std::string& id : wanted) {
        if (id.empty())
            continue;
        const bool known = std::any_of(presets.begin(), presets.end(),
            [&](const ThemePreset& p) { return p.id == id || p.name == id; });
        if (known)
            continue;
        ThemePreset preset;
        if (!ThemePreset::loadInstalledPackage(id, preset)) {
            complete = false;
            break;
        }
        presets.push_back(std::move(preset));
    }

    // A font picked from another theme needs that theme's package.
    auto fontKnown = [&](const std::string& fontId) {
        if (fontId.empty())
            return true;
        const auto entries = switchu::lockfonts::buildEntries(presets);
        return std::any_of(entries.begin(), entries.end(),
            [&](const switchu::lockfonts::Entry& e) { return e.id == fontId; });
    };
    if (complete && !fontKnown(m_config.lockScreenClockFont))
        complete = false;
    if (complete && m_config.customizeBackgroundOverride
        && !fontKnown(themeshop::customize::loadUiFontId()))
        complete = false;
    // The audio worker only consults the preset list for package sound that
    // is not found in its own install folder.
    if (complete && m_config.soundPreset.rfind("package:", 0) == 0
        && resolveThemeSoundBase(ThemePreset::resolveInstalledThemePath(m_config.soundPreset)).empty())
        complete = false;

    if (!complete) {
        reloadThemePresets();
        return;
    }
    m_allPresets = std::move(presets);
    m_themePresetFingerprint.clear();
    m_themePresetsPartial = true;
    refreshLockClockFontEntries();
    DebugLog::log("[return] startup themes count=%zu in %ldms", m_allPresets.size(),
                  static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - started).count()));
}

void WiiUMenuApp::pollThemePresetScan() {
    if (!m_themePresetScanFuture.valid()
        || m_themePresetScanFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    ensureAllThemePresets();
}

void WiiUMenuApp::ensureAllThemePresets() {
    if (!m_themePresetsPartial)
        return;
    if (!m_themePresetScanFuture.valid() || !m_themePresetScan) {
        reloadThemePresets();
        return;
    }
    try {
        m_themePresetScanFuture.get();
    } catch (...) {
        reloadThemePresets();
        return;
    }
    auto scan = std::move(m_themePresetScan);
    m_allPresets = std::move(scan->presets);
    m_themePresetFingerprint = std::move(scan->fingerprint);
    m_themePresetsPartial = false;
    switchu::lockfonts::primeThemeFonts(m_allPresets, std::move(scan->themeFonts));
    refreshLockClockFontEntries();
    DebugLog::log("[return] all themes ready count=%zu", m_allPresets.size());
}

void WiiUMenuApp::reloadThemePresets() {
    m_themePresetsPartial = false;
    m_themePresetScan.reset();
    if (m_themePresetScanFuture.valid())
        m_themePresetScanFuture = {};
    const std::string fingerprint = themePresetFingerprint();
    if (!m_allPresets.empty() && fingerprint == m_themePresetFingerprint)
        return;
    m_allPresets = ThemePreset::builtInPresets();
    auto userPresets = ThemePreset::loadUserPresets();
    auto installedPackages = ThemePreset::loadInstalledPackages();
    m_allPresets.insert(m_allPresets.end(), userPresets.begin(), userPresets.end());
    m_allPresets.insert(m_allPresets.end(), installedPackages.begin(), installedPackages.end());
    m_themePresetFingerprint = fingerprint;
    refreshLockClockFontEntries();
}

void WiiUMenuApp::startThemePackageTransfer(const ThemeCatalogClient::Entry& entry, bool installMode) {
    syncThemePackageTransfer();

    if (m_themePackageTransferFuture.valid()
        && m_themePackageTransferFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (m_themeShop) {
            auto& i18n = nxui::I18n::instance();
            m_themeShop->requestToast(i18n.tr("themeshop.community.transfer_busy",
                                              "Another theme transfer is already running."),
                                      2.5f);
        }
        return;
    }

    auto shared = std::make_shared<ThemePackageTransferShared>();
    shared->themeId = entry.id;
    shared->installMode = installMode;
    shared->destinationPath = ThemePackageInstaller::destinationRootFor(
        entry.id,
        installMode ? ThemePackageInstaller::Mode::InstallAndApply
                    : ThemePackageInstaller::Mode::InstallOnly);
    auto& i18n = nxui::I18n::instance();
    const std::string preparingLabel = installMode
        ? i18n.tr("themeshop.transfer.prepare_apply", "Preparing download + apply...")
        : i18n.tr("themeshop.transfer.prepare_install", "Preparing download + install...");
    const std::string unknownTransferError = i18n.tr("themeshop.transfer.unknown_error", "Unknown transfer error");
    shared->state.begin(preparingLabel);
    shared->revision = 1;

    m_themePackageTransfer = shared;
    m_themePackageTransferUiRevision = 0;
    m_themePackageTransferHandledRevision = 0;

    if (m_themeShop)
        m_themeShop->setPackageTransferState(shared->state, shared->themeId, shared->installMode);
    // Theme Shop shows on-card / thin-sheet progress — skip the modal so we
    // don't steal focus or pressure the Community preview GPU budget.
    const bool inlineThemeShopProgress = m_themeShop && m_themeShop->isActive();
    if (m_progressDialog && !inlineThemeShopProgress) {
        m_progressDialog->setTheme(&m_theme);
        m_progressDialog->show(i18n.tr("themeshop.transfer.dialog_title", "Downloading Theme"),
                               preparingLabel,
                               -1.f);
        focusManager().setFocus(m_progressDialog.get());
    }

    const std::string catalogUrl = m_themeShop
        ? m_themeShop->communityCatalogUrl()
        : ThemeCatalogClient::kDefaultCatalogUrl;
    ThemePackageInstaller::Mode mode = installMode
        ? ThemePackageInstaller::Mode::InstallAndApply
        : ThemePackageInstaller::Mode::InstallOnly;

    DebugLog::log("[themeshop] package transfer start: id=%s apply=%d",
                  entry.id.c_str(),
                  installMode ? 1 : 0);

    m_themePackageTransferFuture = m_threadPool.submit([shared, catalogUrl, entry, mode, unknownTransferError]() {
        try {
            auto result = ThemePackageInstaller::run(
                catalogUrl,
                entry,
                mode,
                [shared](std::string label, float progress) {
                    std::lock_guard<std::mutex> lk(shared->mutex);
                    shared->state.update(std::move(label), progress);
                    ++shared->revision;
                });

            std::lock_guard<std::mutex> lk(shared->mutex);
            shared->destinationPath = result.destinationPath;
            shared->state.succeed(result.message);
            ++shared->revision;
            DebugLog::log("[themeshop] package transfer success: %s", result.themeId.c_str());
        } catch (const std::exception& ex) {
            std::lock_guard<std::mutex> lk(shared->mutex);
            shared->state.fail(ex.what());
            ++shared->revision;
            DebugLog::log("[themeshop] package transfer failed: %s", ex.what());
        } catch (...) {
            std::lock_guard<std::mutex> lk(shared->mutex);
            shared->state.fail(unknownTransferError);
            ++shared->revision;
            DebugLog::log("[themeshop] package transfer failed: unknown error");
        }
    });
}

const ThemeCatalogClient::IconEntry* WiiUMenuApp::findCatalogIconEntry(
    const std::string& packId) const {
    if (!m_themeShop)
        return nullptr;
    const auto& icons = m_themeShop->catalogIconEntries();
    for (const auto& icon : icons) {
        if (icon.id == packId)
            return &icon;
    }
    return nullptr;
}

void WiiUMenuApp::startIconPackTransfer(const ThemeCatalogClient::IconEntry& entry,
                                        bool applyAfter) {
    syncThemePackageTransfer();

    if (m_themePackageTransferFuture.valid()
        && m_themePackageTransferFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (m_themeShop) {
            auto& i18n = nxui::I18n::instance();
            m_themeShop->requestToast(i18n.tr("themeshop.community.transfer_busy",
                                              "Another theme transfer is already running."),
                                      2.5f);
        }
        return;
    }
    if (!m_themeShop)
        return;

    auto& i18n = nxui::I18n::instance();
    auto shared = std::make_shared<ThemePackageTransferShared>();
    shared->themeId = entry.id;
    shared->installMode = applyAfter;
    shared->isIconPack = true;
    shared->destinationPath =
        switchu::icons::IconPackInstaller::destinationRootFor(entry.id);
    const std::string preparingLabel =
        i18n.tr("themeshop.icons.prepare_download", "Preparing icon pack download...");
    const std::string unknownTransferError =
        i18n.tr("themeshop.transfer.unknown_error", "Unknown transfer error");
    shared->state.begin(preparingLabel);
    shared->revision = 1;

    m_themePackageTransfer = shared;
    m_themePackageTransferUiRevision = 0;
    m_themePackageTransferHandledRevision = 0;

    m_themeShop->setPackageTransferState(shared->state, shared->themeId, true);
    const bool inlineThemeShopProgress = m_themeShop->isActive();
    if (m_progressDialog && !inlineThemeShopProgress) {
        m_progressDialog->setTheme(&m_theme);
        m_progressDialog->show(i18n.tr("themeshop.icons.dialog_title", "Downloading Icon Pack"),
                               preparingLabel,
                               -1.f);
        focusManager().setFocus(m_progressDialog.get());
    }

    const std::string catalogUrl = m_themeShop->communityCatalogUrl();
    DebugLog::log("[icon-install] transfer start: id=%s apply=%d",
                  entry.id.c_str(), applyAfter ? 1 : 0);

    m_themePackageTransferFuture = m_threadPool.submit(
        [shared, catalogUrl, entry, unknownTransferError]() {
            try {
                auto result = switchu::icons::IconPackInstaller::install(
                    catalogUrl,
                    entry,
                    [shared](std::string label, float progress) {
                        std::lock_guard<std::mutex> lk(shared->mutex);
                        shared->state.update(std::move(label), progress);
                        ++shared->revision;
                    });

                std::lock_guard<std::mutex> lk(shared->mutex);
                shared->destinationPath = result.destinationPath;
                shared->state.succeed(result.message);
                ++shared->revision;
                DebugLog::log("[icon-install] transfer success: %s", result.packId.c_str());
            } catch (const std::exception& ex) {
                std::lock_guard<std::mutex> lk(shared->mutex);
                shared->state.fail(ex.what());
                ++shared->revision;
                DebugLog::log("[icon-install] transfer failed: %s", ex.what());
            } catch (...) {
                std::lock_guard<std::mutex> lk(shared->mutex);
                shared->state.fail(unknownTransferError);
                ++shared->revision;
                DebugLog::log("[icon-install] transfer failed: unknown error");
            }
        });
}

void WiiUMenuApp::removeIconPack(const std::string& packId) {
    if (packId.empty())
        return;
    auto& i18n = nxui::I18n::instance();

    if (resolvedIconPackId() == packId) {
        // Fall back to Default before the glyphs disappear.
        applyIconPack(switchu::icons::kDefaultPackId);
    }

    if (!switchu::icons::IconPackInstaller::remove(packId)) {
        if (m_themeShop)
            m_themeShop->requestToast(
                i18n.tr("themeshop.icons.remove_failed", "Could not remove this icon pack."), 2.8f);
        return;
    }

    m_config.iconPackTints.erase(packId);
    m_config.save();
    invalidateThemeShopScanCache();
    if (m_themeShop)
        m_themeShop->invalidateIconPackPreviews();
    refreshThemeShopState();
    if (m_themeShop && m_themeShop->detailOpen())
        m_themeShop->closeDetailView();
    if (m_themeShop)
        m_themeShop->requestToast(
            i18n.tr("themeshop.icons.removed", "Icon pack removed."), 2.4f);
}

void WiiUMenuApp::extractThemeIconPack(const std::string& packId, const std::string& themeRoot) {
    if (packId.empty() || themeRoot.empty())
        return;

    const std::string themeFolder = themeFolderFromInstallPath(themeRoot);
    std::string targetPackId = packId;
    std::string themeName;
    std::string themeAuthor;
    {
        // Prefer theme.icons.packId when present (e.g. Atmosphere → atmos).
        nlohmann::json manifest;
        std::ifstream input(joinPath(themeRoot, "theme.json"));
        if (input) {
            try {
                input >> manifest;
            } catch (...) {
                manifest = nlohmann::json{};
            }
        }
        if (manifest.is_object()) {
            readJsonString(manifest, "name", themeName);
            readJsonString(manifest, "author", themeAuthor);
            auto readPackId = [&](const nlohmann::json& iconsNode) {
                if (!iconsNode.is_object())
                    return;
                for (const char* key : {"packId", "pack_id", "pack", "iconPack", "icon_pack"}) {
                    std::string value;
                    if (readJsonString(iconsNode, key, value)) {
                        targetPackId = std::move(value);
                        return;
                    }
                }
            };
            if (auto icons = manifest.find("icons"); icons != manifest.end())
                readPackId(*icons);
            if (auto theme = manifest.find("theme"); theme != manifest.end() && theme->is_object()) {
                if (auto icons = theme->find("icons"); icons != theme->end())
                    readPackId(*icons);
            }
        }
    }

    const std::string sourceDir = themeRoot + "/assets/icons";
    const std::string destDir =
        switchu::icons::IconPackInstaller::destinationRootFor(targetPackId);

    // Companion pack already on the console (builtin atmos, prior download):
    // drop the theme-local copy and any slug-named orphan clone.
    const std::string existing =
        switchu::icons::resolvePackIconsDirectory(SD_ASSETS, targetPackId);
    if (!existing.empty()) {
        std::error_code ec;
        if (switchu::icons::iconDirLooksUsable(sourceDir))
            std::filesystem::remove_all(sourceDir, ec);
        if (!themeFolder.empty() && themeFolder != targetPackId) {
            const std::string orphan =
                switchu::icons::IconPackInstaller::destinationRootFor(themeFolder);
            if (orphan != existing && pathExists(orphan)) {
                std::filesystem::remove_all(orphan, ec);
        invalidateThemeShopScanCache();
                DebugLog::log("[icon-pack] removed orphan theme clone pack=%s",
                              themeFolder.c_str());
            }
            if (m_config.iconPack == themeFolder) {
                m_config.iconPack = targetPackId;
                m_config.save();
            }
        }
        DebugLog::log("[icon-pack] theme icons skipped; pack %s already present at %s",
                      targetPackId.c_str(), existing.c_str());
        return;
    }

    if (!switchu::icons::iconDirLooksUsable(sourceDir))
        return;

    std::error_code ec;
    std::filesystem::create_directories(destDir, ec);

    int copied = 0;
    for (const auto& entry : std::filesystem::directory_iterator(sourceDir, ec)) {
        if (ec || !entry.is_regular_file(ec))
            continue;
        const std::string name = entry.path().filename().string();
        if (name.size() < 4 || name.compare(name.size() - 4, 4, ".png") != 0)
            continue; // skip the theme's own *_disabled markers

        std::ifstream input(entry.path(), std::ios::binary);
        if (!input)
            continue;
        std::string bytes((std::istreambuf_iterator<char>(input)),
                          std::istreambuf_iterator<char>());
        std::ofstream output(destDir + "/" + name, std::ios::binary | std::ios::trunc);
        if (!output)
            continue;
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (output)
            ++copied;
    }

    if (copied == 0) {
        DebugLog::log("[icon-pack] theme icons copy failed: %s", sourceDir.c_str());
        return;
    }

    writeIconPackManifest(destDir, targetPackId,
                          themeName.empty() ? targetPackId : themeName,
                          themeAuthor);

    // The pack now lives in the shared icon directory: drop the copy inside the
    // theme so it is not listed twice.
    std::filesystem::remove_all(sourceDir, ec);
    if (!themeFolder.empty() && themeFolder != targetPackId) {
        const std::string orphan =
            switchu::icons::IconPackInstaller::destinationRootFor(themeFolder);
        if (pathExists(orphan))
            std::filesystem::remove_all(orphan, ec);
        invalidateThemeShopScanCache();
    }
    DebugLog::log("[icon-pack] theme icons extracted: theme=%s pack=%s files=%d",
                  themeFolder.c_str(), targetPackId.c_str(), copied);
}

void WiiUMenuApp::syncThemePackageTransfer() {
    auto shared = m_themePackageTransfer;
    if (!shared)
        return;

    bool futureReady = false;
    if (m_themePackageTransferFuture.valid()
        && m_themePackageTransferFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        m_themePackageTransferFuture.get();
        futureReady = true;
    }

    ThemeTransferState state;
    std::string themeId;
    bool installMode = false;
    bool isIconPack = false;
    std::uint64_t revision = 0;
    std::string destinationPath;
    {
        std::lock_guard<std::mutex> lk(shared->mutex);
        state = shared->state;
        themeId = shared->themeId;
        installMode = shared->installMode;
        isIconPack = shared->isIconPack;
        revision = shared->revision;
        destinationPath = shared->destinationPath;
    }

    if (revision != m_themePackageTransferUiRevision) {
        if (m_themeShop)
            m_themeShop->setPackageTransferState(state, themeId, installMode);
        const bool inlineThemeShopProgress = m_themeShop && m_themeShop->isActive();
        if (m_progressDialog && state.isRunning() && !inlineThemeShopProgress) {
            auto& i18n = nxui::I18n::instance();
            m_progressDialog->updateState(
                state.label().empty()
                    ? i18n.tr("themeshop.transfer.downloading", "Downloading theme...")
                    : state.label(),
                state.progress01());
            if (focusManager().current() != m_progressDialog.get())
                focusManager().setFocus(m_progressDialog.get());
        }
        m_themePackageTransferUiRevision = revision;
    }

    if (!futureReady || revision == m_themePackageTransferHandledRevision)
        return;
    invalidateThemeShopScanCache();

    if (state.isReady() && isIconPack) {
        auto& i18n = nxui::I18n::instance();
        DebugLog::log("[icon-install] transfer ready: id=%s apply=%d destination=%s",
                      themeId.c_str(), installMode ? 1 : 0, safeLogPath(destinationPath));
        if (installMode)
            applyIconPack(themeId);
        else
            refreshThemeShopState();
        state.succeed(i18n.tr("themeshop.icons.installed", "Icon pack installed."));
        if (m_themeShop)
            m_themeShop->setPackageTransferState(state, themeId, installMode);
    }

    if (state.isReady() && !isIconPack) {
        DebugLog::log("[theme-apply] transfer ready: id=%s installMode=%d destination=%s",
                      themeId.c_str(),
                      installMode ? 1 : 0,
                      safeLogPath(destinationPath));

        // Older theme packages still bundle sidebar glyphs. Move them into the
        // shared icon directory so they show up as a normal downloaded pack
        // (and keep working after the theme is removed).
        extractThemeIconPack(themeId, destinationPath);
        if (m_themeShop)
            m_themeShop->invalidateIconPackPreviews();

        reloadThemePresets();
        DebugLog::log("[theme-apply] presets reloaded after transfer: count=%zu", m_allPresets.size());

        auto& i18n = nxui::I18n::instance();
        std::string successMessage;
        if (installMode) {
            ThemePreset* preset = findPresetPtr("package:" + themeId);
            if (preset) {
                m_forceThemeResourceReload = !preset->fonts.regularPath.empty()
                    || !preset->fonts.smallPath.empty()
                    || !preset->background.imagePath.empty();
                if (!preset->icons.basePath.empty())
                    m_sidebar.invalidateAssetsCache();
                DebugLog::log("[theme-apply] auto-applying installed package: id=%s", themeId.c_str());
                activateThemePreset(preset, true);
                successMessage = i18n.tr("themeshop.transfer.installed_applied", "Theme installed and applied.");
            } else {
                DebugLog::log("[theme-apply] auto-apply failed, preset missing after install: id=%s", themeId.c_str());
                refreshThemeShopState();
                successMessage = i18n.tr("themeshop.transfer.installed_apply_failed",
                                         "Theme installed, but it could not be applied automatically.");
            }
        } else {
            DebugLog::log("[theme-apply] install-only transfer complete: id=%s", themeId.c_str());
            refreshThemeShopState();
            successMessage = i18n.tr("themeshop.transfer.installed", "Theme installed.");
        }

        state.succeed(successMessage);
        if (m_themeShop)
            m_themeShop->setPackageTransferState(state, themeId, installMode);
    }

    if (m_themeShop && !state.label().empty())
        m_themeShop->requestToast(state.label(), state.hasFailed() ? 3.5f : 2.8f);
    if (m_progressDialog && m_progressDialog->isActive()) {
        m_progressDialog->updateState(state.label(), state.progress01());
        m_progressDialog->hide();
        if (m_themeShop && m_themeShop->isActive())
            focusManager().setFocus(m_themeShop.get());
    }

    m_themePackageTransferHandledRevision = revision;
}

namespace {

// Theme Shop list scans (theme.json parse, sound/sfx dirs, pack discovery,
// preview mosaics) are SD-bound: ~350 ms the first time. The menu cold-starts
// on every HOME, so an in-process cache only helps if it is filled before the
// user opens the shop. warmThemeShopScan() fills it on a worker thread while
// the HOME screen is idle; the leaf lookups below hold one mutex so a main
// thread call either hits the cache or waits for the worker's in-flight leaf.
struct PresetScan {
    std::string cover;
    bool hasMusic = false;
    bool hasSounds = false;
    std::int64_t sortStamp = 0;
};
struct PackScan {
    std::string cover;
    std::int64_t sortStamp = 0;
};

std::mutex g_scanMutex;
std::unordered_map<std::string, PresetScan> g_presetScan;
std::unordered_map<std::string, PackScan> g_packScan;
std::optional<std::vector<switchu::icons::IconPackInfo>> g_sdPacks;
std::optional<std::vector<switchu::icons::IconPackInfo>> g_themePacks;

// Call whenever themes or icon packs may have changed on disk.
void invalidateThemeShopScanCache() {
    std::lock_guard<std::mutex> lk(g_scanMutex);
    g_presetScan.clear();
    g_packScan.clear();
    g_sdPacks.reset();
    g_themePacks.reset();
    switchu::icons::invalidateThemePackDiscovery();
}

PresetScan scanPreset(const ThemePreset& preset) {
    if (preset.installPath.empty())
        return {};
    std::lock_guard<std::mutex> lk(g_scanMutex);
    auto it = g_presetScan.find(preset.installPath);
    if (it != g_presetScan.end())
        return it->second;
    PresetScan scan;
    scan.cover = installedThemePreviewPath(preset);
    const std::string soundBase = resolveThemeSoundBase(preset.installPath);
    const std::string root = soundBase.empty() ? preset.installPath : soundBase;
    scan.hasMusic = pathExists(root + "/music");
    scan.hasSounds = pathExists(root + "/sfx");
    // Sidecar from Theme Shop install, else theme.json / folder mtime.
    scan.sortStamp = themeshop::resolveSortStamp(preset.installPath, "theme.json");
    g_presetScan.emplace(preset.installPath, scan);
    return scan;
}

PackScan scanPack(const switchu::icons::IconPackInfo& pack) {
    const std::string key = pack.id + '|' + pack.directory;
    std::lock_guard<std::mutex> lk(g_scanMutex);
    auto it = g_packScan.find(key);
    if (it != g_packScan.end())
        return it->second;
    PackScan scan;
    scan.cover = switchu::icons::ensurePackPreview(pack.directory, pack.id);
    if (!pack.directory.empty())
        scan.sortStamp = themeshop::resolveSortStamp(pack.directory, "pack.json");
    g_packScan.emplace(key, scan);
    return scan;
}

std::vector<switchu::icons::IconPackInfo> cachedSdPacks() {
    std::lock_guard<std::mutex> lk(g_scanMutex);
    if (!g_sdPacks)
        g_sdPacks = switchu::icons::discoverPacks(SD_ASSETS);
    return *g_sdPacks;
}

std::vector<switchu::icons::IconPackInfo> cachedThemePacks() {
    std::lock_guard<std::mutex> lk(g_scanMutex);
    if (!g_themePacks)
        g_themePacks = switchu::icons::discoverThemePacks();
    return *g_themePacks;
}

} // namespace

void WiiUMenuApp::warmThemeShopScan() {
    if (m_themeShopScanWarmStarted)
        return;
    m_themeShopScanWarmStarted = true;
    if (m_themePresetsPartial) {
        m_themePresetScan = std::make_shared<ThemePresetScan>();
        m_themePresetScanFuture = m_threadPool.submit(
            [state = m_themePresetScan, builtIns = ThemePreset::builtInPresets()]() {
            ThemePresetScan& scan = *state;
            scan.fingerprint = themePresetFingerprint();
            scan.presets = builtIns;
            auto userPresets = ThemePreset::loadUserPresets();
            auto installed = ThemePreset::loadInstalledPackages();
            scan.presets.insert(scan.presets.end(), userPresets.begin(), userPresets.end());
            scan.presets.insert(scan.presets.end(), installed.begin(), installed.end());
            scan.themeFonts = switchu::lockfonts::themePackageEntries(scan.presets);
        });
        // Warm the shop scan on a later tick, once the full list is in.
        m_themeShopScanWarmStarted = false;
        return;
    }
    (void)m_threadPool.submit([presets = m_allPresets]() {
        const auto t0 = std::chrono::steady_clock::now();
        for (const auto& preset : presets)
            (void)scanPreset(preset);
        for (const auto& pack : cachedSdPacks())
            (void)scanPack(pack);
        for (const auto& pack : cachedThemePacks())
            (void)scanPack(pack);
        DebugLog::log("[themeshop] scan cache warmed in %lldms",
                      static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0).count()));
    });
}

std::vector<ThemeShopScreen::ThemeShopEntry> WiiUMenuApp::buildThemeShopEntries() {
    std::vector<ThemeShopScreen::ThemeShopEntry> entries;
    entries.reserve(m_allPresets.size());

    ThemePreset* activePreset = findPresetPtr(m_activePresetName);
    std::string activeId = activePreset ? (activePreset->id.empty() ? activePreset->name : activePreset->id)
                                        : m_activePresetName;

    for (const auto& preset : m_allPresets) {
        ThemeShopScreen::ThemeShopEntry entry;
        entry.id = preset.id.empty() ? preset.name : preset.id;
        entry.name = preset.name;
        entry.author = preset.author;
        entry.version = preset.version;
        entry.source = sourceLabel(preset.source);
        if (preset.soundPreset.rfind("package:", 0) == 0)
            entry.soundPreset = nxui::I18n::instance().tr(
                "themeshop.installed.sound_bundled", "Bundled");
        else if (preset.soundPreset == "wiiu")
            entry.soundPreset = "Wii U";
        else
            entry.soundPreset = preset.soundPreset;
        const PresetScan scan = scanPreset(preset);
        entry.coverPath = scan.cover;
        entry.active = (entry.id == activeId);
        entry.removable = (preset.source != ThemePresetSource::BuiltIn);
        {
            const std::string folder = themeFolderFromPreset(preset);
            const std::string companionId = resolvedThemeIconPackId(preset, folder);
            const std::string iconsDir = resolveThemeAssetPath(preset, preset.icons.basePath);
            entry.hasIcons = switchu::icons::iconDirLooksUsable(iconsDir);
            if (!entry.hasIcons && !companionId.empty()) {
                const std::string packDir =
                    switchu::icons::resolvePackIconsDirectory(SD_ASSETS, companionId);
                entry.hasIcons = switchu::icons::iconDirLooksUsable(packDir);
            }
            if (!entry.hasIcons && !folder.empty() && folder != companionId) {
                const std::string folderPackDir =
                    switchu::icons::resolvePackIconsDirectory(SD_ASSETS, folder);
                entry.hasIcons = switchu::icons::iconDirLooksUsable(folderPackDir);
            }
        }
        if (!preset.installPath.empty()) {
            entry.hasMusic = scan.hasMusic;
            entry.hasSounds = scan.hasSounds;
            entry.sortStamp = scan.sortStamp;
        }
        entries.push_back(std::move(entry));
    }

    return entries;
}


std::string WiiUMenuApp::resolvedIconPackId() const {
    const std::string configured = m_config.iconPack.empty()
        ? switchu::icons::kDefaultPackId : m_config.iconPack;
    if (m_iconPackResolveValid && configured == m_iconPackResolveCfg)
        return m_iconPackResolveResult;
    // Normalize legacy theme:package:<id> ids to theme:<folder>.
    const std::string normalized = switchu::icons::isThemePackId(configured)
        ? switchu::icons::makeThemePackId(configured)
        : configured;
    const std::string dir = switchu::icons::resolvePackIconsDirectory(SD_ASSETS, normalized);
    if (dir.empty()) {
        // Log once per distinct id — resolvedIconPackId is hit every frame.
        static std::string s_lastFailed;
        if (s_lastFailed != normalized) {
            s_lastFailed = normalized;
            DebugLog::log("[icon-pack] resolve failed pack=%s (configured=%s); healing to default",
                          normalized.c_str(), configured.c_str());
        }
        return switchu::icons::kDefaultPackId;
    }
    m_iconPackResolveCfg = configured;
    m_iconPackResolveResult = normalized;
    m_iconPackResolveValid = true;
    return normalized;
}

void WiiUMenuApp::persistMissingIconPackHeal() {
    const std::string configured = m_config.iconPack.empty()
        ? switchu::icons::kDefaultPackId : m_config.iconPack;
    if (configured == switchu::icons::kDefaultPackId)
        return;
    const std::string normalized = switchu::icons::isThemePackId(configured)
        ? switchu::icons::makeThemePackId(configured)
        : configured;
    if (!switchu::icons::resolvePackIconsDirectory(SD_ASSETS, normalized).empty())
        return;
    // Skip the rewrite if Default is unreachable too (SD/romfs not ready).
    if (switchu::icons::resolvePackIconsDirectory(
            SD_ASSETS, switchu::icons::kDefaultPackId).empty())
        return;
    DebugLog::log("[icon-pack] missing pack=%s; saved default", configured.c_str());
    m_config.iconPack = switchu::icons::kDefaultPackId;
    m_config.save();
}

std::string WiiUMenuApp::iconsDirectoryForPack(const std::string& packId) const {
    const std::string id = switchu::icons::isThemePackId(packId)
        ? switchu::icons::makeThemePackId(packId) : packId;
    if (!switchu::icons::isThemePackId(id))
        return {};
    return switchu::icons::resolvePackIconsDirectory(SD_ASSETS, id);
}

namespace {

// Packs that ship with SwitchU: always present, never removable from the shop.
bool isBuiltinIconPack(const std::string& packId) {
    return packId == switchu::icons::kDefaultPackId
        || packId == switchu::icons::kAtmosPackId;
}

} // namespace

std::vector<ThemeShopScreen::ThemeShopEntry> WiiUMenuApp::buildIconPackEntries() {
    std::vector<ThemeShopScreen::ThemeShopEntry> entries;
    const std::string activeId = resolvedIconPackId();

    // Companion pack ids claimed by installed themes (theme.icons.packId).
    std::unordered_map<std::string, std::string> companionByThemeFolder;
    std::unordered_set<std::string> companionPackIds;
    for (const auto& preset : m_allPresets) {
        if (preset.source != ThemePresetSource::InstalledPackage)
            continue;
        const std::string folder = themeFolderFromPreset(preset);
        if (folder.empty())
            continue;
        if (!preset.icons.packId.empty()) {
            companionByThemeFolder[folder] = preset.icons.packId;
            companionPackIds.insert(preset.icons.packId);
        }
    }

    // Heal slug-named clones when the theme now points at a companion pack.
    for (const auto& [folder, companionId] : companionByThemeFolder) {
        if (folder.empty() || folder == companionId)
            continue;
        const std::string companionDir =
            switchu::icons::resolvePackIconsDirectory(SD_ASSETS, companionId);
        if (companionDir.empty())
            continue;
        const std::string orphan =
            switchu::icons::IconPackInstaller::destinationRootFor(folder);
        if (!pathExists(orphan))
            continue;
        std::error_code ec;
        std::filesystem::remove_all(orphan, ec);
        invalidateThemeShopScanCache();
        DebugLog::log("[icon-pack] healed orphan clone pack=%s -> %s",
                      folder.c_str(), companionId.c_str());
        if (m_config.iconPack == folder) {
            m_config.iconPack = companionId;
            m_config.save();
        }
    }

    auto addPack = [&](const switchu::icons::IconPackInfo& pack) {
        // Hide theme-folder clones that duplicate a companion pack id.
        if (companionByThemeFolder.count(pack.id)
            && companionByThemeFolder[pack.id] != pack.id
            && companionPackIds.count(companionByThemeFolder[pack.id])) {
            const std::string& companion = companionByThemeFolder[pack.id];
            if (!switchu::icons::resolvePackIconsDirectory(SD_ASSETS, companion).empty())
                return;
        }

        const bool alreadyListed = std::any_of(
            entries.begin(), entries.end(),
            [&](const ThemeShopScreen::ThemeShopEntry& e) { return e.id == pack.id; });
        if (alreadyListed)
            return;

        ThemeShopScreen::ThemeShopEntry entry;
        entry.id = pack.id;
        entry.name = pack.name;
        entry.author = pack.author;
        entry.version = "1.0.0";
        entry.builtin = isBuiltinIconPack(pack.id);
        entry.source = pack.fromTheme
            ? nxui::I18n::instance().tr("settings.tabs.theme", "Theme")
            : (entry.builtin
                ? nxui::I18n::instance().tr("themeshop.source.builtin", "Built-in")
                : nxui::I18n::instance().tr("themeshop.tabs.installed", "Installed"));
        const PackScan packScan = scanPack(pack);
        entry.coverPath = packScan.cover;
        entry.active = (pack.id == activeId);
        // Downloaded / extracted packs on SD can be removed; builtins and
        // in-theme glyphs stay tied to their theme.
        entry.installed = true;
        entry.removable = !pack.fromTheme && !entry.builtin;
        entry.colourPack = pack.colourPack;
        if (!pack.directory.empty())
            entry.sortStamp = packScan.sortStamp;
        entries.push_back(std::move(entry));
    };

    for (const auto& pack : cachedSdPacks())
        addPack(pack);
    // Theme icon folders are discovered from disk the same way as SD packs.
    for (const auto& pack : cachedThemePacks())
        addPack(pack);

    // Online catalog: list every catalog pack (installed ones stay installed —
    // Icon Shop shows them with an Installed badge, like Theme Shop Community).
    if (m_themeShop) {
        const std::string& catalogUrl = m_themeShop->communityCatalogUrl();
        const std::size_t slash = catalogUrl.find_last_of('/');
        const std::string catalogBase =
            slash == std::string::npos ? std::string() : catalogUrl.substr(0, slash + 1);
        auto resolveCoverUrl = [&](const std::string& cover) -> std::string {
            if (cover.empty())
                return {};
            const bool absolute = cover.rfind("https://", 0) == 0
                || cover.rfind("http://", 0) == 0;
            return absolute ? cover : catalogBase + cover;
        };
        for (const auto& icon : m_themeShop->catalogIconEntries()) {
            auto existing = std::find_if(
                entries.begin(), entries.end(),
                [&](const ThemeShopScreen::ThemeShopEntry& e) { return e.id == icon.id; });
            if (existing != entries.end()) {
                // Enrich the on-console row so Icon Shop can list it.
                existing->catalog = true;
                if (!icon.name.empty())
                    existing->name = icon.name;
                if (!icon.author.empty())
                    existing->author = icon.author;
                if (!icon.version.empty())
                    existing->version = icon.version;
                if (!icon.description.empty())
                    existing->description = icon.description;
                existing->colourPack = icon.colour;
                // Keep both: Installed shelf uses coverPath (live mosaic + tint);
                // Icon Shop uses coverUrl (vanilla catalog art).
                existing->coverUrl = resolveCoverUrl(icon.cover);
                // Keep local install/mtime stamp for installed packs; catalog
                // dates are only for packs not yet on the console.
                continue;
            }
            // Catalog row whose theme companion is already installed as another id.
            if (!icon.theme.empty()) {
                std::string linkedPack;
                if (auto it = companionByThemeFolder.find(icon.theme);
                    it != companionByThemeFolder.end())
                    linkedPack = it->second;
                const bool themeCompanionInstalled = std::any_of(
                    entries.begin(), entries.end(),
                    [&](const ThemeShopScreen::ThemeShopEntry& e) {
                        return e.installed && (e.id == icon.theme
                            || (!linkedPack.empty() && e.id == linkedPack));
                    });
                if (themeCompanionInstalled)
                    continue;
            }

            ThemeShopScreen::ThemeShopEntry entry;
            entry.id = icon.id;
            entry.name = icon.name;
            entry.author = icon.author;
            entry.version = icon.version;
            entry.description = icon.description;
            entry.builtin = icon.builtin;
            entry.catalog = true;
            entry.installed = false;
            entry.removable = false;
            entry.active = false;
            entry.colourPack = icon.colour;
            entry.source = nxui::I18n::instance().tr("themeshop.source.shop", "Shop");
            entry.coverUrl = resolveCoverUrl(icon.cover);
            entry.sortStamp = icon.sortStamp;
            entries.push_back(std::move(entry));
        }
    }
    return entries;
}

std::string WiiUMenuApp::resolveActiveIconGlyphPath(const char* fileName) const {
    return switchu::icons::resolveGlyphPath(SD_ASSETS, resolvedIconPackId(), fileName);
}

void WiiUMenuApp::reloadSidebarIcons() {
    persistMissingIconPackHeal();
    const std::string packId = resolvedIconPackId();
    // Theme packs resolve to their on-disk icons dir; SD packs leave this empty
    // and SidebarManager loads from icons/<packId>/ via packId.
    const std::string customIconsBase = iconsDirectoryForPack(packId);
    const std::string fallbackPackId = switchu::icons::isThemePackId(packId)
        ? switchu::icons::kDefaultPackId : packId;
    DebugLog::log("[icon-pack] reload pack=%s custom=%s fallback=%s",
                  packId.c_str(),
                  customIconsBase.empty() ? "<empty>" : customIconsBase.c_str(),
                  fallbackPackId.c_str());
    m_sidebar.invalidateAssetsCache();
    m_sidebar.reloadAssets(app().gpu(), app().renderer(), SD_ASSETS, customIconsBase, fallbackPackId);
    // Pack reload resets system buttons to glyphs — reapply custom SGDB faces.
    syncSideRailTitleIcons();
    // The layout-flip chrome button uses the same pack, so refresh it too.
    if (m_layoutFlip) {
        m_layoutFlip->setIconHslAdjust(m_sidebar.iconHslAdjust());
        m_layoutFlip->setColourIconContrast(m_sidebar.colourIconContrast());
        m_layoutFlip->reloadIcon(app().gpu(), app().renderer(),
                                 resolveActiveIconGlyphPath(switchu::icons::kChangeViewFile));
    }
    if (m_orientationBtn) {
        m_orientationBtn->setIconHslAdjust(m_sidebar.iconHslAdjust());
        m_orientationBtn->setColourIconContrast(m_sidebar.colourIconContrast());
        m_orientationBtn->reloadIcon(app().gpu(), app().renderer(),
                                     resolveActiveIconGlyphPath(switchu::icons::kScreenRotateFile));
    }
}

void WiiUMenuApp::applyIconPack(const std::string& packId) {
    std::string id = packId.empty() ? switchu::icons::kDefaultPackId : packId;
    if (switchu::icons::isThemePackId(id))
        id = switchu::icons::makeThemePackId(id);
    else
        id = switchu::icons::canonicalizeIconPackId(id);
    const bool packChanged = m_config.iconPack != id;
    if (packChanged) {
        m_config.iconPack = id;
        m_config.save();
    }
    DebugLog::log("[icon-pack] apply pack=%s changed=%d", id.c_str(), packChanged ? 1 : 0);
    // Bake once with the pack's current HSL (avoid reload → sync → reload).
    applyActivePackHslToSidebar();
    reloadSidebarIcons();
    if (m_quickSettings)
        m_quickSettings->invalidateMusicControlIcons();
    syncColourIconContrast();
    refreshThemeShopState();
    if (m_themeShop)
        m_themeShop->requestToast(
            nxui::I18n::instance().tr("themeshop.icons.applied", "Icon pack applied."), 2.0f);
}

void WiiUMenuApp::refreshThemeShopIconPackEntries() {
    if (!m_themeShop) return;
    PerfProbe probe("themeshop.refreshIconPackEntries", 15);
    m_themeShop->setIconPackState(buildIconPackEntries(), resolvedIconPackId());
    m_themeShop->rebuildCurrentTab();
}

void WiiUMenuApp::refreshThemeShopState(bool rebuildTab, bool forceEntries) {
    if (!m_themeShop) return;
    ensureAllThemePresets();
    PerfProbe probeTotal("themeshop.refreshState total", 15);

    ThemePreset* activePreset = findPresetPtr(m_activePresetName);
    std::string activeId = activePreset ? (activePreset->id.empty() ? activePreset->name : activePreset->id)
                                        : m_activePresetName;

    // Normalize legacy theme:package:* ids without clobbering a valid selection.
    const std::string activePackId = resolvedIconPackId();
    if (m_config.iconPack != activePackId && switchu::icons::isThemePackId(m_config.iconPack)
        && activePackId != switchu::icons::kDefaultPackId) {
        m_config.iconPack = activePackId;
        m_config.save();
    }

    {
        PerfProbe probeTheme("themeshop.refreshState setTheme", 8);
        m_themeShop->setTheme(&m_theme);
    }
    m_themeShop->setMusicState(m_audio.isPlaying(), m_audio.volume(), m_audio.sfxVolume());
    m_themeShop->setGridLayoutState(m_config.gridColumns, m_config.gridRows);
    m_themeShop->setActionHintStyleState(m_config.actionHintStyle);
    m_themeShop->setSortLargeTilesState(m_config.sortLargeTiles);
    m_themeShop->setBatterySaverState(m_config.batterySaver);
    m_themeShop->setLockScreenState(m_config.lockScreenEnabled);
    m_themeShop->setPowerButtonAction(m_config.powerButtonAction);
    m_themeShop->setLockScreenClockFontState(m_config.lockScreenClockFont);
    m_themeShop->setLockClockFontContext(
        SD_ASSETS,
        m_loadedRegularFontPath.empty()
            ? std::string(SD_ASSETS) + "/fonts/DejaVuSans.ttf"
            : m_loadedRegularFontPath);
    {
        PerfProbe probeFonts("themeshop.refreshState lockClockFonts", 8);
        refreshLockClockFontEntries();
    }
    m_themeShop->setFrameTapLiteEngaged(false);
    m_themeShop->setIconContrastAdaptState(m_config.iconContrastAdapt);
    m_themeShop->setLockScreenTransitionState(m_config.lockScreenTransition);
    m_themeShop->setLockScreenZoomDirState(m_config.lockScreenZoomDir);
    m_themeShop->setLockScreenWipeDirState(m_config.lockScreenWipeDir);
    {
        PerfProbe probeAuth("themeshop.refreshState lockAuth", 8);
        syncLockAuthToThemeShop();
    }
    m_themeShop->setThemeLockClockFontOverrideState(m_config.themeLockClockFontOverride);
    m_themeShop->setThemeIconPackOverrideState(m_config.themeIconPackOverride);
    m_themeShop->setCustomizeBackgroundOverrideState(m_config.customizeBackgroundOverride);
    m_themeShop->setCustomizePaletteOverrideState(m_config.customizePaletteOverride);
    m_themeShop->setCustomizePageState(m_config.rememberedCustomizePage);
    refreshCustomizeThemeShopState();
    m_themeShop->setThemeMusicOverrideState(m_config.themeMusicOverride);
    m_themeShop->setThemeMusicAddToPlaylistState(m_config.themeMusicAddToPlaylist);
    m_themeShop->setThemeMusicPlayOnApplyState(m_config.themeMusicPlayOnApply);
    m_themeShop->setMusicResumePositionState(m_config.musicResumePosition);
    m_themeShop->setCursorMotionModeState(m_config.cursorMotionMode);
    m_themeShop->setShowPageArrowsState(m_config.showPageArrows);
    m_themeShop->setInfiniteScrollGridState(m_config.infiniteScrollGrid);
    m_themeShop->setInfiniteScrollDynamicLineState(m_config.infiniteScrollDynamicLine);
    m_themeShop->setPageEdgeJumpHoldState(m_config.pageEdgeJumpHold);
    m_themeShop->setGiftWrapNewInstallsState(m_config.giftWrapNewInstalls);
    m_themeShop->setHideSideRailsState(m_config.hideSideRails);
    m_themeShop->setRememberMenuPositionState(m_config.rememberMenuPosition);
    m_themeShop->setBackgroundShapesState(m_config.backgroundShapesEnabled);
    m_themeShop->setPageTransitionModeState(m_config.pageTransitionMode);
    m_themeShop->setLaunchAnimationStyleState(m_config.launchAnimationStyle);
    m_themeShop->setThemeMatchAccent(m_activeColors.accentH,
                                     m_activeColors.accentS,
                                     m_activeColors.accentL);
    {
        std::unordered_map<std::string, ThemeShopScreen::IconPackTintState> tints;
        for (const auto& [packId, tint] : m_config.iconPackTints) {
            ThemeShopScreen::IconPackTintState state;
            state.enabled = tint.enabled;
            state.flatten = tint.flatten;
            state.grayscale = tint.grayscale;
            state.matchTheme = tint.matchTheme;
            state.hue = tint.hue;
            state.sat = tint.sat;
            state.light = tint.light;
            tints[packId] = state;
        }
        m_themeShop->setIconPackTintState(tints);
    }
    // The entry scans stat / parse every installed theme and icon pack on the SD
    // card (~350 ms). Mutations call this with forceEntries=true; the open path
    // only rebuilds when the inputs the lists depend on actually changed.
    std::string entriesSig = m_activePresetName;
    entriesSig += '|';
    entriesSig += m_config.iconPack;
    for (const auto& preset : m_allPresets) {
        entriesSig += '|';
        entriesSig += preset.id.empty() ? preset.name : preset.id;
        entriesSig += '@';
        entriesSig += preset.installPath;
    }
    if (forceEntries || entriesSig != m_themeShopEntriesSig) {
        {
            PerfProbe probe("themeshop.refreshState themeEntries", 8);
            m_themeShop->setThemeShopState(buildThemeShopEntries(), activeId);
        }
        {
            PerfProbe probe("themeshop.refreshState iconPackEntries", 8);
            m_themeShop->setIconPackState(buildIconPackEntries(), activePackId);
        }
        m_themeShopEntriesSig = std::move(entriesSig);
    }
    if (rebuildTab) {
        PerfProbe probe("themeshop.refreshState rebuildCurrentTab", 8);
        m_themeShop->rebuildCurrentTab();
    }
}

void WiiUMenuApp::applyActivePackHslToSidebar() {
    const AppConfig::IconPackTint packTint = m_config.iconPackTintFor(resolvedIconPackId());
    switchu::icons::HslAdjust hsl;
    hsl.enabled = packTint.enabled;
    hsl.flatten = packTint.flatten;
    hsl.grayscale = packTint.grayscale;
    hsl.hue = std::clamp(packTint.hue, 0.f, 1.f);
    hsl.sat = std::clamp(packTint.sat, 0.f, 1.f);
    hsl.light = std::clamp(packTint.light, 0.f, 1.f);
    m_sidebar.setIconHslAdjust(hsl);
    if (m_layoutFlip)
        m_layoutFlip->setIconHslAdjust(hsl);
    if (m_orientationBtn)
        m_orientationBtn->setIconHslAdjust(hsl);
}

void WiiUMenuApp::activateThemePreset(ThemePreset* preset, bool applyBundledSound) {
    if (!preset) return;

    const std::string presetRef = preset->id.empty() ? preset->name : preset->id;
    if (m_themePresetsPartial) {
        ensureAllThemePresets();
        preset = findPresetPtr(presetRef);
        if (!preset) return;
    }
    DebugLog::log("[theme-apply] begin preset=%s name=%s source=%s installPath=%s applyBundledSound=%d soundPreset=%s",
                  presetRef.c_str(),
                  preset->name.c_str(),
                  themeSourceName(preset->source),
                  safeLogPath(preset->installPath),
                  applyBundledSound ? 1 : 0,
                  safeLogPath(preset->soundPreset));

    m_activePresetName = preset->id.empty() ? preset->name : preset->id;
    m_activeColors = preset->colors;
    m_activeMode = preset->mode;
    m_config.themePreset = m_activePresetName;

    // Applying a theme means "use this package." Customize layers stay on disk
    // but toggles turn off so wallpaper/palette/mode do not silently fight it.
    if (m_config.customizeBackgroundOverride || m_config.customizePaletteOverride) {
        DebugLog::log("[theme-apply] clearing Customize overrides (bg=%d palette=%d)",
                      m_config.customizeBackgroundOverride ? 1 : 0,
                      m_config.customizePaletteOverride ? 1 : 0);
        m_config.customizeBackgroundOverride = false;
        m_config.customizePaletteOverride = false;
        if (m_themeShop) {
            m_themeShop->setCustomizeBackgroundOverrideState(false);
            m_themeShop->setCustomizePaletteOverrideState(false);
        }
    }

    // Themes that ship icons become the active Icons-library pack (unless opted out).
    if (m_config.themeIconPackOverride) {
        std::string folder = themeFolderFromPreset(*preset);
        if (folder.empty())
            folder = presetRef;
        const std::string companionId = resolvedThemeIconPackId(*preset, folder);
        // Prefer theme.icons.packId (e.g. atmos), then folder extract, then theme:*.
        std::string selectedId;
        std::string selectedDir;
        auto tryPack = [&](const std::string& id) {
            if (id.empty() || !selectedId.empty())
                return;
            const std::string dir =
                switchu::icons::resolvePackIconsDirectory(SD_ASSETS, id);
            if (dir.empty())
                return;
            selectedId = id;
            selectedDir = dir;
        };
        tryPack(companionId);
        if (folder != companionId)
            tryPack(folder);
        tryPack(switchu::icons::makeThemePackId(folder));
        if (!selectedId.empty() && m_config.iconPack != selectedId) {
            m_config.iconPack = selectedId;
            DebugLog::log("[icon-pack] theme apply selected pack=%s dir=%s",
                          selectedId.c_str(), selectedDir.c_str());
        }
    } else {
        DebugLog::log("[icon-pack] theme apply skipped (icon override off): preset=%s",
                      presetRef.c_str());
    }

    // Lock clock: optionally follow a theme that ships fonts.
    if (m_config.themeLockClockFontOverride) {
        std::string nextFontId;
        if (!preset->fonts.regularPath.empty() || !preset->fonts.smallPath.empty()) {
            nextFontId = "theme";
        } else {
            const auto packageFonts = switchu::lockfonts::themePackageEntries({*preset});
            if (!packageFonts.empty())
                nextFontId = packageFonts.front().id;
        }
        if (!nextFontId.empty() && m_config.lockScreenClockFont != nextFontId) {
            m_config.lockScreenClockFont = nextFontId;
            DebugLog::log("[lock] theme apply clock font=%s", nextFontId.c_str());
            if (m_themeShop)
                m_themeShop->setLockScreenClockFontState(nextFontId);
            applyLockScreenClockFont();
        }
    }

    m_config.save();

    // Rematch Match-theme packs to the new accent before baking sidebar glyphs
    // so we only reloadAssets once (old path: bake → rematch → bake again).
    rematchIconPackTintsToTheme(/*syncSidebar=*/false);
    applyActivePackHslToSidebar();
    // Title-pin faces bake pack HSL into GPU textures. Rematch / accent change
    // must drop those caches before reload — otherwise sync hits a stale bake
    // (Sphaira remount was the accidental fix).
    invalidateSideRailPackTintedFaces();

    // Cancel in-flight Theme Shop preview workers so Apply does not fight
    // cover uploads for GPU / waitIdle under Applet pressure (Frame Tap).
    if (m_themeShop)
        m_themeShop->pausePreviewWorkForSleep();

    DebugLog::log("[theme-apply] rebuildThemeFromColors start: preset=%s", presetRef.c_str());
    rebuildThemeFromColors();
    DebugLog::log("[theme-apply] rebuildThemeFromColors done: preset=%s", presetRef.c_str());

    // HSL already applied above - sync should be a no-op reload when unchanged.
    syncColourIconContrast();

    // Sound already loads off-thread; queue after visuals so Apply returns sooner.
    // Theme Shop Options: replace playlist (legacy), merge into it, or leave alone.
    if (applyBundledSound && !preset->soundPreset.empty()) {
        if (m_config.themeMusicOverride) {
            DebugLog::log("[theme-apply] changeSoundPreset queued: preset=%s sound=%s",
                          presetRef.c_str(),
                          preset->soundPreset.c_str());
            m_config.soundPreset = preset->soundPreset;
            changeSoundPreset(preset->soundPreset);
        } else if (m_config.themeMusicAddToPlaylist) {
            const std::string base = resolveThemeSoundBase(preset->installPath);
            const std::string musicDir = base.empty() ? std::string() : (base + "/music");
            std::string album = "theme";
            if (!preset->installPath.empty()) {
                const auto pos = preset->installPath.find_last_of("/\\");
                album = "theme-" + ((pos == std::string::npos)
                    ? preset->installPath
                    : preset->installPath.substr(pos + 1));
            } else if (!presetRef.empty()) {
                album = "theme-" + presetRef;
            }
            std::error_code musicDirEc;
            if (!musicDir.empty() && std::filesystem::is_directory(musicDir, musicDirEc)
                && !m_presetChangePending && !m_themeMusicMergePending) {
                DebugLog::log("[theme-apply] merge theme music: dir=%s album=%s play=%d",
                              safeLogPath(musicDir),
                              album.c_str(),
                              (m_config.themeMusicPlayOnApply && m_config.musicEnabled) ? 1 : 0);
                m_themeMusicMergePending = true;
                m_themeMusicMergePlay = m_config.themeMusicPlayOnApply && m_config.musicEnabled;
                m_themeMusicMergeFirstIndex = m_audio.trackCount();
                m_audioFuture = m_threadPool.submit([this, musicDir, album]() {
                    const size_t n = appendMp3TracksFromDir(m_audio, musicDir, album);
                    DebugLog::log("[audio] merged %zu theme track(s) from %s",
                                  n, safeLogPath(musicDir));
                });
            } else {
                DebugLog::log("[theme-apply] merge theme music skipped: dir=%s pending=%d",
                              safeLogPath(musicDir),
                              (m_presetChangePending || m_themeMusicMergePending) ? 1 : 0);
            }
        } else {
            DebugLog::log("[theme-apply] bundled sound skipped by Options (override off, add off): preset=%s",
                          presetRef.c_str());
        }
    } else {
        DebugLog::log("[theme-apply] bundled sound skipped: preset=%s apply=%d soundPreset=%s",
                      presetRef.c_str(),
                      applyBundledSound ? 1 : 0,
                      safeLogPath(preset->soundPreset));
    }

    // Light shop refresh: update Applied badges / tints without rebuildCurrentTab.
    DebugLog::log("[theme-apply] refreshThemeShopState start: preset=%s (light)", presetRef.c_str());
    refreshThemeShopState(/*rebuildTab=*/false);
    DebugLog::log("[theme-apply] refreshThemeShopState done: preset=%s", presetRef.c_str());
    m_themeRenderDebugFrames = 6;
    if (m_themeShop)
        m_themeShop->requestRenderDiagnostics(6);
    m_audio.playSfx(Sfx::ThemeToggle);
    DebugLog::log("[theme-apply] complete preset=%s", presetRef.c_str());
}

void WiiUMenuApp::applyAutoThemeConfig() {
    using switchu::services::AutoThemeMode;
    using switchu::services::AutoThemeSettings;

    AutoThemeSettings settings;
    if (m_config.autoThemeMode == "manual")
        settings.mode = AutoThemeMode::ManualHours;
    else if (m_config.autoThemeMode == "geo")
        settings.mode = AutoThemeMode::Geolocation;
    else if (m_config.autoThemeMode == "native")
        settings.mode = AutoThemeMode::NativeInterface;
    else
        settings.mode = AutoThemeMode::Off;

    settings.dayPreset = m_config.autoThemeDayPreset;
    settings.nightPreset = m_config.autoThemeNightPreset;
    settings.dayStartHour = m_config.autoThemeDayStartHour;
    settings.nightStartHour = m_config.autoThemeNightStartHour;
    settings.syncNativeTheme = m_config.autoThemeSyncNative
        && settings.mode != AutoThemeMode::NativeInterface;
    settings.dayNativeDark = m_config.autoThemeNativeDayDark;
    settings.nightNativeDark = m_config.autoThemeNativeNightDark;

    m_autoTheme.configure(settings);

    // Seed the geolocation provider with the cached position, if any.
    if (m_config.autoThemeGeoResolved)
        m_autoTheme.setGeoLocation(switchu::services::GeoLocation{
            m_config.autoThemeGeoLat, m_config.autoThemeGeoLon});
    else
        m_autoTheme.setGeoLocation(std::nullopt);

    DebugLog::log("[auto-theme] configured: mode=%s day=%s night=%s dayStart=%d nightStart=%d",
                  m_config.autoThemeMode.c_str(),
                  safeLogPath(settings.dayPreset),
                  safeLogPath(settings.nightPreset),
                  settings.dayStartHour,
                  settings.nightStartHour);
}

void WiiUMenuApp::evaluateAutoTheme(bool force) {
    if (force)
        m_autoTheme.reset();

    const auto snapshot = m_clockService.refresh();
    auto desired = m_autoTheme.evaluate(snapshot);

    // Native ColorSetId sync runs independently of the SwitchU preset target.
    {
        using switchu::services::AutoThemeMode;
        const auto mode = m_autoTheme.mode();
        if (m_config.autoThemeSyncNative
            && mode != AutoThemeMode::Off
            && mode != AutoThemeMode::NativeInterface) {
            if (auto phase = m_autoTheme.lastPhase()) {
                const bool dark = m_autoTheme.nativeDarkForPhase(*phase);
                const ColorSetId want = dark ? ColorSetId_Dark : ColorSetId_Light;
                ColorSetId cur = ColorSetId_Light;
                if (R_SUCCEEDED(setsysGetColorSetId(&cur)) && cur != want)
                    setsysSetColorSetId(want);
            }
        }
    }

    if (!desired)
        return;

    if (*desired == m_activePresetName)
        return;

    ensureAllThemePresets();
    ThemePreset* preset = findPresetPtr(*desired);
    if (!preset) {
        DebugLog::log("[auto-theme] target preset not found: %s", desired->c_str());
        return;
    }

    DebugLog::log("[auto-theme] switching to preset=%s (hour=%u)",
                  desired->c_str(),
                  static_cast<unsigned>(snapshot.calendar.hour));
    // Auto switching keeps the current sound preset (applyBundledSound=false).
    activateThemePreset(preset, false);
}

void WiiUMenuApp::maybeFetchGeoLocation() {
    if (!m_autoTheme.needsGeoLocation() || m_geoFetchInFlight
        || m_geoFetchCooldownSec > 0.f)
        return;

    m_geoFetchInFlight = true;
    m_geoFetchResult = std::make_shared<GeoFetchResult>();
    DebugLog::log("[auto-theme][geo] starting IP geolocation lookup");
    auto result = m_geoFetchResult;
    m_geoFetchFuture = m_threadPool.submit([result]() {
        try {
            // The Switch has no GPS; approximate the position from the public IP.
            const std::string body = themeshop::http::getText(
                "http://ip-api.com/json/?fields=status,message,lat,lon,city");
            const auto j = nlohmann::json::parse(body);
            if (j.value("status", std::string()) == "success") {
                result->lat = j.value("lat", 0.0);
                result->lon = j.value("lon", 0.0);
                result->city = j.value("city", std::string());
                result->ok = true;
            } else {
                DebugLog::log("[auto-theme][geo] api status not success: %s",
                              j.value("message", std::string("?")).c_str());
            }
        } catch (const std::exception& ex) {
            DebugLog::log("[auto-theme][geo] lookup failed: %s", ex.what());
        } catch (...) {
            DebugLog::log("[auto-theme][geo] lookup failed: unknown error");
        }
    });
}

void WiiUMenuApp::pollGeoLocationFetch() {
    if (!m_geoFetchInFlight || !m_geoFetchFuture.valid())
        return;
    if (m_geoFetchFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;

    m_geoFetchFuture.get();
    const GeoFetchResult r = m_geoFetchResult ? *m_geoFetchResult : GeoFetchResult{};
    m_geoFetchResult.reset();
    m_geoFetchInFlight = false;

    if (!r.ok) {
        DebugLog::log("[auto-theme][geo] no location resolved (offline or API error)");
        // Do not hammer the lookup every frame while offline/blocked — each
        // failure used to queue another HTTP request immediately.
        m_geoFetchCooldownSec = 60.f;
        return;
    }
    m_geoFetchCooldownSec = 0.f;

    DebugLog::log("[auto-theme][geo] resolved lat=%.4f lon=%.4f city=%s",
                  r.lat, r.lon, r.city.c_str());

    m_config.autoThemeGeoResolved = true;
    m_config.autoThemeGeoLat = r.lat;
    m_config.autoThemeGeoLon = r.lon;
    m_config.autoThemeGeoCity = r.city;
    m_autoTheme.setGeoLocation(switchu::services::GeoLocation{r.lat, r.lon});

    // Persist the resolved location so future launches skip the network request.
    if (m_configSaveFuture.valid())
        m_configSaveFuture.wait();
    m_configSaveFuture = m_threadPool.submit([cfg = m_config]() { cfg.save(); });

    evaluateAutoTheme(true);
    pushGeoDisplayToScreen();
}

void WiiUMenuApp::pushGeoDisplayToScreen() {
    if (!m_autoThemeScreen)
        return;

    const bool resolved = m_config.autoThemeGeoResolved;
    std::string city, sunrise, sunset;

    if (resolved) {
        city = m_config.autoThemeGeoCity.empty()
            ? fmt::format("{:.2f}, {:.2f}", m_config.autoThemeGeoLat, m_config.autoThemeGeoLon)
            : m_config.autoThemeGeoCity;

        auto& i18n = nxui::I18n::instance();
        const auto snap = m_clockService.refresh();
        const auto sun = m_autoTheme.geoSunTimes(snap);
        if (sun.valid) {
            if (sun.polarDay) {
                sunrise = sunset = i18n.tr("autotheme.geo_midnight_sun", "Midnight sun");
            } else if (sun.polarNight) {
                sunrise = sunset = i18n.tr("autotheme.geo_polar_night", "Polar night");
            } else {
                auto fmtHour = [this](double h) {
                    int hh = static_cast<int>(std::floor(h));
                    int mm = static_cast<int>(std::llround((h - hh) * 60.0));
                    if (mm >= 60) { mm -= 60; ++hh; }
                    hh = ((hh % 24) + 24) % 24;
                    if (m_config.clockUse12Hour) {
                        int h12 = hh % 12;
                        if (h12 == 0) h12 = 12;
                        return fmt::format("{}:{:02d} {}", h12, mm,
                                           hh >= 12
                                               ? nxui::I18n::instance().tr("clock.pm", "PM")
                                               : nxui::I18n::instance().tr("clock.am", "AM"));
                    }
                    return fmt::format("{:02d}:{:02d}", hh, mm);
                };
                sunrise = fmtHour(sun.sunriseLocalHours);
                sunset = fmtHour(sun.sunsetLocalHours);
            }
        }
    }

    m_autoThemeScreen->updateGeoDisplay(resolved, city, sunrise, sunset);
}

void WiiUMenuApp::applyUiLanguage() {
    auto& i18n = nxui::I18n::instance();
    if (m_config.uiLanguageOverride == "auto" || m_config.uiLanguageOverride.empty())
        i18n.setLanguageAuto();
    else
        i18n.setLanguage(m_config.uiLanguageOverride);
    m_accessibility.setVoiceForLanguageTag(i18n.activeLanguageTag());
}

std::string WiiUMenuApp::resolveThemeAssetPath(const ThemePreset& preset, const std::string& rawPath) const {
    if (rawPath.empty())
        return {};
    if (isAbsoluteThemePath(rawPath))
        return rawPath;
    if ((preset.source == ThemePresetSource::InstalledPackage || preset.source == ThemePresetSource::BuiltIn)
        && !preset.installPath.empty())
        return joinPath(preset.installPath, rawPath);
    return joinPath(SD_ASSETS, rawPath);
}

void WiiUMenuApp::invalidateCustomizeWallpaperThumbs() {
    for (int i = 0; i < 4; ++i) {
        m_customizeThumbs[i].reset();
        m_customizeThumbPaths[i].clear();
        m_customizeThumbKeys[i].clear();
    }
}

void WiiUMenuApp::refreshCustomizeThemeShopState() {
    if (!m_themeShop)
        return;

    ThemeColorSet palette = themeshop::customize::hasSavedPalette()
        ? themeshop::customize::loadPalette()
        : m_activeColors;
    m_themeShop->setCustomizePaletteState(palette);

    const nxui::ThemeMode mode = m_config.customizePaletteOverride
            && themeshop::customize::hasSavedMode()
        ? themeshop::customize::loadMode(m_activeMode)
        : m_activeMode;
    m_themeShop->setCustomizeModeState(
        mode == nxui::ThemeMode::Light ? 1 : 0);

    // Font choices: Theme default + lock/UI font registry.
    std::vector<std::string> ids;
    std::vector<std::string> labels;
    ids.push_back("");
    labels.push_back(nxui::I18n::instance().tr(
        "themeshop.customize.font_theme", "Theme default"));
    const auto entries = switchu::lockfonts::buildEntries(m_allPresets);
    for (const auto& e : entries) {
        if (e.id == "theme")
            continue;
        ids.push_back(e.id);
        labels.push_back(e.label);
    }
    const std::string saved = themeshop::customize::loadUiFontId();
    int selected = 0;
    for (int i = 0; i < (int)ids.size(); ++i) {
        if (ids[(size_t)i] == saved) {
            selected = i;
            break;
        }
    }
    m_themeShop->setCustomizeFontChoices(std::move(ids), std::move(labels), selected);

    nxui::Texture* thumbs[4] = {};
    bool hasImage[4] = {};
    ThemePreset themePreview;
    if (ThemePreset* preset = findPresetPtr(m_activePresetName))
        themePreview = *preset;

    auto fileKey = [](const std::string& path) -> std::string {
        if (path.empty())
            return {};
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(path, ec);
        if (ec)
            return path;
        const auto size = std::filesystem::file_size(path, ec);
        const auto ticks = stamp.time_since_epoch().count();
        return path + "|" + std::to_string(static_cast<long long>(ticks))
            + "|" + std::to_string(static_cast<unsigned long long>(ec ? 0 : size));
    };

    std::string paths[4];
    std::string keys[4];
    for (int i = 0; i < 4; ++i) {
        const auto slot = static_cast<themeshop::customize::WallpaperSlot>(i);
        hasImage[i] = themeshop::customize::hasCustomImage(slot);
        const bool portrait =
            slot == themeshop::customize::WallpaperSlot::HomePortrait
            || slot == themeshop::customize::WallpaperSlot::LockPortrait;
        const bool lock =
            slot == themeshop::customize::WallpaperSlot::LockLandscape
            || slot == themeshop::customize::WallpaperSlot::LockPortrait;
        const auto resolved = lock
            ? themeshop::customize::resolveLock(portrait, themePreview)
            : themeshop::customize::resolveHome(portrait, themePreview);
        if (!resolved.path.empty() && pathExists(resolved.path)) {
            paths[i] = resolved.path;
            keys[i] = fileKey(paths[i]);
        }
    }

    auto aliasOwned = [&](int i) -> nxui::Texture* {
        if (m_customizeThumbs[i] && m_customizeThumbKeys[i] == keys[i])
            return m_customizeThumbs[i].get();
        for (int j = 0; j < 4; ++j) {
            if (j == i) continue;
            if (m_customizeThumbs[j] && m_customizeThumbKeys[j] == keys[i])
                return m_customizeThumbs[j].get();
        }
        // Path-only fallback: Switch last_write_time can drift/fail between
        // calls — don't treat that as "missing" and wipe the GPU owner.
        if (m_customizeThumbs[i] && m_customizeThumbPaths[i] == paths[i]
            && m_customizeThumbs[i]->valid())
            return m_customizeThumbs[i].get();
        for (int j = 0; j < 4; ++j) {
            if (j == i) continue;
            if (m_customizeThumbs[j] && m_customizeThumbPaths[j] == paths[i]
                && m_customizeThumbs[j]->valid())
                return m_customizeThumbs[j].get();
        }
        return nullptr;
    };

    // Skip GPU decode when Theme Shop is closed (theme-apply / boot). Thumbs
    // load on the next Theme Shop open instead of hitching HOME return.
    // Never destroy owners here — stamp-string drift was blanking Customize
    // on the next open. Active refresh reloads when the fingerprint changes.
    if (!m_themeShop->isActive()) {
        for (int i = 0; i < 4; ++i) {
            if (paths[i].empty()) {
                m_customizeThumbs[i].reset();
                m_customizeThumbPaths[i].clear();
                m_customizeThumbKeys[i].clear();
                continue;
            }
            if (nxui::Texture* owned = aliasOwned(i)) {
                thumbs[i] = owned;
                m_customizeThumbPaths[i] = paths[i];
                m_customizeThumbKeys[i] = keys[i];
            }
        }
        m_themeShop->setCustomizeWallpaperThumbs(thumbs, hasImage);
        return;
    }

    PerfProbe probeThumbs("themeshop.customizeThumbs", 8);
    auto& gpu = app().gpu();
    auto& ren = app().renderer();
    // Cascade often points all slots at one file — decode once and share.
    std::unordered_map<std::string, nxui::Texture*> byKey;
    for (int i = 0; i < 4; ++i) {
        if (paths[i].empty()) {
            m_customizeThumbs[i].reset();
            m_customizeThumbPaths[i].clear();
            m_customizeThumbKeys[i].clear();
            continue;
        }
        if (auto it = byKey.find(keys[i]); it != byKey.end()) {
            thumbs[i] = it->second;
            m_customizeThumbPaths[i] = paths[i];
            m_customizeThumbKeys[i] = keys[i];
            // Drop duplicate owners; pointer aliases the first slot's texture.
            if (m_customizeThumbs[i] && m_customizeThumbs[i].get() != it->second)
                m_customizeThumbs[i].reset();
            continue;
        }
        if (m_customizeThumbs[i] && m_customizeThumbKeys[i] == keys[i]) {
            thumbs[i] = m_customizeThumbs[i].get();
            byKey[keys[i]] = thumbs[i];
            m_customizeThumbPaths[i] = paths[i];
            continue;
        }
        // Prefer an already-owned texture for this fingerprint from another slot.
        bool reused = false;
        for (int j = 0; j < 4; ++j) {
            if (j == i) continue;
            if (m_customizeThumbs[j] && m_customizeThumbKeys[j] == keys[i]) {
                thumbs[i] = m_customizeThumbs[j].get();
                m_customizeThumbs[i].reset();
                m_customizeThumbPaths[i] = paths[i];
                m_customizeThumbKeys[i] = keys[i];
                byKey[keys[i]] = thumbs[i];
                reused = true;
                break;
            }
        }
        if (reused)
            continue;
        auto tex = std::make_unique<nxui::Texture>();
        if (tex->loadFromFile(gpu, ren, paths[i], 160)) {
            thumbs[i] = tex.get();
            byKey[keys[i]] = thumbs[i];
            m_customizeThumbs[i] = std::move(tex);
            m_customizeThumbPaths[i] = paths[i];
            m_customizeThumbKeys[i] = keys[i];
        } else {
            m_customizeThumbs[i].reset();
            m_customizeThumbPaths[i].clear();
            m_customizeThumbKeys[i].clear();
        }
    }
    m_themeShop->setCustomizeWallpaperThumbs(thumbs, hasImage);
}

void WiiUMenuApp::openCustomizeWallpaperPicker(int slotIndex) {
    if (!m_steamGridDbPicker)
        return;
    slotIndex = std::clamp(slotIndex, 0, 3);
    m_customizePendingSlot = slotIndex;
    // Reserved browse id so SteamGridDB search/query prefs work without a game.
    constexpr std::uint64_t kCustomizeWallpaperBrowseId = 0xC0570F12DB000001ull;
    const bool hasKey = !m_config.steamGridDbApiKey.empty();
    if (m_overlayLayer) {
        m_overlayLayer->removeChild(m_steamGridDbPicker.get());
        m_overlayLayer->addChild(m_steamGridDbPicker);
    }
    m_steamGridDbPicker->setSteamGridDbAvailable(hasKey);
    m_steamGridDbPicker->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    // Wallpapers always use Hero art (user can crop in Adjust). Start on Files;
    // SteamGridDB tab is available when an API key is configured (search via X).
    m_steamGridDbPicker->showLoading(
        kCustomizeWallpaperBrowseId,
        nxui::I18n::instance().tr("themeshop.customize.wallpaper", "Wallpaper"), "",
        SteamGridDbManager::ArtworkKind::Hero, false,
        SteamGridDbPickerScreen::Source::Files);
    focusManager().setFocus(m_steamGridDbPicker.get());
}

void WiiUMenuApp::openCustomizeWallpaperAdjust(int slotIndex) {
    if (!m_heroCustomize)
        return;
    slotIndex = std::clamp(slotIndex, 0, 3);
    using Slot = themeshop::customize::WallpaperSlot;
    // Edit is allowed for inherited previews too (copy-on-write on Save).

    auto& i18n = nxui::I18n::instance();
    ThemePreset themePreview;
    if (ThemePreset* preset = findPresetPtr(m_activePresetName))
        themePreview = *preset;

    std::array<HeroCustomizeScreen::WallpaperSlotInfo, 4> slots{};
    const char* shortKeys[4] = {
        "themeshop.customize.tab_home_land",
        "themeshop.customize.tab_home_port",
        "themeshop.customize.tab_lock_land",
        "themeshop.customize.tab_lock_port",
    };
    const char* shortFb[4] = {
        "Home (Landscape)", "Home (Portrait)",
        "Lock (Landscape)", "Lock (Portrait)",
    };
    const char* detailKeys[4] = {
        "themeshop.customize.home_landscape",
        "themeshop.customize.home_portrait",
        "themeshop.customize.lock_landscape",
        "themeshop.customize.lock_portrait",
    };
    const char* detailFb[4] = {
        "Homescreen (Landscape)",
        "Homescreen (Portrait)",
        "Lockscreen (Landscape)",
        "Lockscreen (Portrait)",
    };
    for (int i = 0; i < 4; ++i) {
        const auto slot = static_cast<Slot>(i);
        const bool portrait = slot == Slot::HomePortrait || slot == Slot::LockPortrait;
        const bool lock = slot == Slot::LockLandscape || slot == Slot::LockPortrait;
        slots[(size_t)i].label = i18n.tr(shortKeys[i], shortFb[i]);
        slots[(size_t)i].detail = i18n.tr(detailKeys[i], detailFb[i]);
        slots[(size_t)i].portraitAspect = portrait;
        slots[(size_t)i].owned = themeshop::customize::hasCustomImage(slot);

        if (slots[(size_t)i].owned) {
            std::error_code ec;
            std::string path = themeshop::customize::originalPath(slot);
            if (!std::filesystem::exists(path, ec))
                path = themeshop::customize::displayPath(slot);
            if (std::filesystem::exists(path, ec))
                slots[(size_t)i].path = std::move(path);
            slots[(size_t)i].presentation = themeshop::customize::presentation(slot);
        } else {
            // Inherited / theme art — still croppable (copy-on-write on Save).
            const auto resolved = lock
                ? themeshop::customize::resolveLock(portrait, themePreview)
                : themeshop::customize::resolveHome(portrait, themePreview);
            slots[(size_t)i].path = resolved.path;
            slots[(size_t)i].presentation = resolved.presentation;
        }
    }

    // Prefer opening on a slot that has resolvable art.
    if (slots[(size_t)slotIndex].path.empty()) {
        for (int i = 0; i < 4; ++i) {
            if (!slots[(size_t)i].path.empty()) {
                slotIndex = i;
                break;
            }
        }
    }
    if (slots[(size_t)slotIndex].path.empty())
        return;

    m_customizePendingSlot = slotIndex;
    raiseHeroCustomizeOverlay();
    m_heroCustomize->onWallpaperSlotsSaved(
        [this, slots](const std::array<SteamGridDbManager::HeroPresentation, 4>& drafts,
                      const std::array<bool, 4>& dirty) {
            bool any = false;
            for (int i = 0; i < 4; ++i) {
                if (!dirty[(size_t)i] || slots[(size_t)i].path.empty())
                    continue;
                const auto slot = static_cast<Slot>(i);
                // Copy-on-write: first crop of inherited art becomes this slot's custom file.
                if (!themeshop::customize::hasCustomImage(slot)) {
                    if (!themeshop::customize::importImage(slot, slots[(size_t)i].path))
                        continue;
                }
                themeshop::customize::savePresentation(slot, drafts[(size_t)i]);
                themeshop::customize::bakeDisplay(slot);
                any = true;
            }
            if (!any) {
                m_customizePendingSlot = -1;
                return;
            }
            if (!m_config.customizeBackgroundOverride) {
                m_config.customizeBackgroundOverride = true;
                m_config.save();
            }
            invalidateCustomizeWallpaperThumbs();
            m_forceThemeResourceReload = true;
            rebuildThemeFromColors();
            syncLockCustomizeWallpaper();
            refreshCustomizeThemeShopState();
            if (m_themeShop)
                m_themeShop->rebuildCurrentTab();
            m_customizePendingSlot = -1;
        });
    if (!m_heroCustomize->showForWallpapers(slots, slotIndex)) {
        m_customizePendingSlot = -1;
        return;
    }
    focusManager().setFocus(m_heroCustomize.get());
}

void WiiUMenuApp::clearCustomizeWallpaperSlot(int slotIndex) {
    slotIndex = std::clamp(slotIndex, 0, 3);
    themeshop::customize::clearImage(
        static_cast<themeshop::customize::WallpaperSlot>(slotIndex));
    invalidateCustomizeWallpaperThumbs();
    m_forceThemeResourceReload = true;
    rebuildThemeFromColors();
    syncLockCustomizeWallpaper();
    refreshCustomizeThemeShopState();
    if (m_themeShop)
        m_themeShop->rebuildCurrentTab();
}

void WiiUMenuApp::openCustomizePaletteAdjust(int colorIndex) {
    if (!m_paletteCustomize)
        return;
    colorIndex = std::clamp(colorIndex, 0, PaletteCustomizeScreen::kColorCount - 1);
    ThemeColorSet colors = themeshop::customize::hasSavedPalette()
        ? themeshop::customize::loadPalette()
        : m_activeColors;
    if (m_overlayLayer) {
        m_overlayLayer->removeChild(m_paletteCustomize.get());
        m_overlayLayer->addChild(m_paletteCustomize);
        raiseLockInputStack();
    }
    m_paletteCustomize->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_paletteCustomize->onChanged([this](const ThemeColorSet& draft) {
        // Keep Customize tab row thumbs in sync only — do NOT rebuildThemeFromColors
        // here. Full theme apply (resources + sidebar icons) made every HSL nudge
        // hitch; the editor's schematic preview is the live scrub feedback.
        if (m_themeShop)
            m_themeShop->setCustomizePaletteState(draft);
    });
    m_paletteCustomize->onSaved([this](const ThemeColorSet& colors) {
        themeshop::customize::savePalette(colors);
        if (!m_config.customizePaletteOverride) {
            m_config.customizePaletteOverride = true;
            m_config.save();
            if (m_themeShop)
                m_themeShop->setCustomizePaletteOverrideState(true);
        }
        m_activeColors = colors;
        rematchIconPackTintsToTheme(/*syncSidebar=*/false);
        applyActivePackHslToSidebar();
        rebuildThemeFromColors();
        syncColourIconContrast();
        refreshCustomizeThemeShopState();
        if (m_themeShop)
            m_themeShop->rebuildCurrentTab();
    });
    m_paletteCustomize->onCancelled([this]() {
        // Restore draft was already emitted via onChanged(original) inside cancel.
        refreshCustomizeThemeShopState();
        if (m_themeShop)
            m_themeShop->rebuildCurrentTab();
        // HOME may still show a prior Save — no live apply while scrubbing, so
        // Cancel only needs a rebuild if override is on and colors differ from
        // what's currently applied (always safe to refresh).
        if (m_config.customizePaletteOverride)
            rebuildThemeFromColors();
    });
    m_paletteCustomize->show(colors, colorIndex);
    focusManager().setFocus(m_paletteCustomize.get());
}

void WiiUMenuApp::syncLockCustomizeWallpaper() {
    if (!m_lockScreen)
        return;
    m_lockCustomizeWallpaper.reset();
    if (!themeshop::customize::backgroundOverrideActive(
            m_config.customizeBackgroundOverride)) {
        m_lockHideHomeWallpaper = false;
        m_lockScreen->setCustomWallpaper(nullptr);
        return;
    }
    ThemePreset theme;
    if (ThemePreset* preset = findPresetPtr(m_activePresetName))
        theme = *preset;
    const bool portrait = m_homeLayout.isPortrait();
    const auto home = themeshop::customize::resolveHome(portrait, theme);
    const auto lock = themeshop::customize::resolveLock(portrait, theme);
    // No lock-specific wallpaper: keep the HOME custom wallpaper out of Lock.
    m_lockHideHomeWallpaper = !lock.fromCustom && home.fromCustom;
    // Only paint a Lock-specific texture when it differs from the HOME backdrop.
    if (lock.path.empty() || lock.path == home.path || !lock.fromCustom) {
        m_lockScreen->setCustomWallpaper(nullptr);
        return;
    }
    m_lockHideHomeWallpaper = false;
    auto tex = std::make_unique<nxui::Texture>();
    const auto decoded = steamgriddb::artwork::decodeFit(lock.path, 1280, 1280);
    if (decoded.rgba.empty()
        || !steamgriddb::artwork::uploadRgbaBc7(
               *tex, app().gpu(), app().renderer(),
               decoded.rgba.data(), decoded.width, decoded.height,
               "lock-wallpaper")) {
        m_lockHideHomeWallpaper = home.fromCustom;
        m_lockScreen->setCustomWallpaper(nullptr);
        return;
    }
    m_lockCustomizeWallpaper = std::move(tex);
    m_lockScreen->setCustomWallpaper(
        m_lockCustomizeWallpaper.get(),
        lock.presentation.fill,
        lock.presentation.focusX,
        lock.presentation.focusY);
}

ThemePreset WiiUMenuApp::buildEffectiveThemePreset() {
    ThemePreset effective;
    if (ThemePreset* preset = findPresetPtr(m_activePresetName))
        effective = *preset;

    effective.mode = m_activeMode;
    effective.colors = m_activeColors;
    if (m_config.customizePaletteOverride) {
        if (themeshop::customize::hasSavedPalette())
            effective.colors = themeshop::customize::loadPalette();
        m_activeColors = effective.colors;
        if (themeshop::customize::hasSavedMode()) {
            effective.mode = themeshop::customize::loadMode(effective.mode);
            m_activeMode = effective.mode;
        }
    }
    return effective;
}

void WiiUMenuApp::applyThemeResources(const ThemePreset& preset) {
    auto& gpu = app().gpu();
    auto& ren = app().renderer();
    const bool forceResourceReload = m_forceThemeResourceReload;

    const std::string fallbackFontPath = std::string(SD_ASSETS) + "/fonts/DejaVuSans.ttf";
    const std::string regularFontPath = resolveThemeAssetPath(preset, preset.fonts.regularPath);
    const std::string smallFontPath = resolveThemeAssetPath(
        preset,
        !preset.fonts.smallPath.empty() ? preset.fonts.smallPath : preset.fonts.regularPath);
    const std::string themeIconsBase = resolveThemeAssetPath(preset, preset.icons.basePath);
    std::string landscapeBackgroundPath =
        resolveThemeAssetPath(preset, preset.background.imagePath);
    std::string portraitBackgroundPath =
        resolveThemeAssetPath(preset, preset.background.imagePortraitPath);
    float customFocusX = preset.background.imageFocusX;
    float customFocusY = preset.background.imageFocusY;
    bool customCover = preset.background.imageCover;
    bool customHomeWallpaperActive = false;
    if (themeshop::customize::backgroundOverrideActive(
            m_config.customizeBackgroundOverride)) {
        const auto resolved = themeshop::customize::resolveHome(
            m_homeLayout.isPortrait(), preset);
        if (!resolved.path.empty()) {
            if (m_homeLayout.isPortrait())
                portraitBackgroundPath = resolved.path;
            else
                landscapeBackgroundPath = resolved.path;
            customFocusX = resolved.presentation.focusX;
            customFocusY = resolved.presentation.focusY;
            customCover = resolved.presentation.fill;
            customHomeWallpaperActive = resolved.fromCustom;
        }
    }
    const bool preferPortraitWallpaper = m_homeLayout.isPortrait()
        && !portraitBackgroundPath.empty()
        && pathExists(portraitBackgroundPath);
    const std::string backgroundImagePath = preferPortraitWallpaper
        ? portraitBackgroundPath
        : landscapeBackgroundPath;

    m_themeResourcesPortrait = m_homeLayout.isPortrait() ? 1 : 0;
    // This application supersedes any retry left by the previous theme.
    m_pendingBackgroundImagePath.clear();
    m_backgroundImageRetryFrames = 0;
    m_backgroundImageRetryAttempts = 0;

    const std::string presetRef = preset.id.empty() ? preset.name : preset.id;
    DebugLog::log("[theme-apply] resources start: preset=%s regularFont=%s smallFont=%s iconsBase=%s bgImage=%s portraitBg=%d",
                  presetRef.c_str(),
                  safeLogPath(regularFontPath),
                  safeLogPath(smallFontPath),
                  safeLogPath(themeIconsBase),
                  safeLogPath(backgroundImagePath),
                  preferPortraitWallpaper ? 1 : 0);

    bool settingsLayoutNeedsRebuild = false;

    std::string effectiveRegularFontPath = regularFontPath;
    std::string effectiveSmallFontPath = smallFontPath;
    if (themeshop::customize::backgroundOverrideActive(
            m_config.customizeBackgroundOverride)) {
        const std::string fontId = themeshop::customize::loadUiFontId();
        if (!fontId.empty()) {
            const auto entries = switchu::lockfonts::buildEntries(m_allPresets);
            const std::string resolvedFont = switchu::lockfonts::resolvePath(
                fontId, entries, SD_ASSETS, regularFontPath);
            if (!resolvedFont.empty() && pathExists(resolvedFont)) {
                effectiveRegularFontPath = resolvedFont;
                effectiveSmallFontPath = resolvedFont;
            }
        }
    }
    const bool regularFontExists =
        !effectiveRegularFontPath.empty() && pathExists(effectiveRegularFontPath);
    const bool smallFontExists =
        !effectiveSmallFontPath.empty() && pathExists(effectiveSmallFontPath);
    // When a theme omits fonts, prefer Nintendo shared faces (JP/CN/KO) over DejaVu.
    const bool sharedFontsReady = nxui::shared_fonts::ensureLoaded();
    const std::string desiredRegularFontPath = regularFontExists
        ? effectiveRegularFontPath
        : (sharedFontsReady ? std::string("pl:shared") : fallbackFontPath);
    const std::string desiredSmallFontPath = smallFontExists
        ? effectiveSmallFontPath
        : (sharedFontsReady ? std::string("pl:shared") : fallbackFontPath);
    const bool regularFontNeedsReload = forceResourceReload || m_loadedRegularFontPath != desiredRegularFontPath;
    const bool smallFontNeedsReload = forceResourceReload || m_loadedSmallFontPath != desiredSmallFontPath;

    const std::string defaultGameCardPath = std::string(SD_ASSETS) + "/icons/default/gamecard.png";
    const std::string gameCardPath = !themeIconsBase.empty() ? joinPath(themeIconsBase, "gamecard.png") : std::string();
    const bool gameCardExists = !gameCardPath.empty() && pathExists(gameCardPath);
    const std::string desiredGameCardPath = gameCardExists ? gameCardPath : defaultGameCardPath;
    const bool gameCardNeedsReload = forceResourceReload || m_loadedGameCardPath != desiredGameCardPath;

    const bool imageExists = !backgroundImagePath.empty() && pathExists(backgroundImagePath);
    const bool wantsBackgroundImage = imageExists;
    const bool backgroundImageNeedsReload = forceResourceReload
        || m_loadedBackgroundImagePath != backgroundImagePath
        || m_backgroundImageLoaded != wantsBackgroundImage;

    const bool needsGpuResourceReload = regularFontNeedsReload
        || smallFontNeedsReload
        || gameCardNeedsReload
        || backgroundImageNeedsReload;
    if (needsGpuResourceReload) {
        DebugLog::log("[theme-apply] waiting for GPU idle before reloading theme resources");
        gpu.waitIdle();
    }

    if (regularFontNeedsReload) {
        bool regularFontLoaded = false;
        if (regularFontExists) {
            regularFontLoaded = m_fontNormal.load(gpu, ren, effectiveRegularFontPath, 24);
            if (regularFontLoaded)
                nxui::shared_fonts::attachFallbacks(m_fontNormal);
        }
        DebugLog::log("[theme-apply] regular font: path=%s exists=%d reloaded=%d loaded=%d",
                      safeLogPath(effectiveRegularFontPath),
                      regularFontExists ? 1 : 0,
                      1,
                      regularFontLoaded ? 1 : 0);
        if (!regularFontLoaded) {
            // Prefer shared CJK fonts over Latin-only DejaVu when the theme
            // does not ship a regular face.
            regularFontLoaded = nxui::shared_fonts::loadUiFont(m_fontNormal, gpu, ren, 24);
            if (regularFontLoaded) {
                m_loadedRegularFontPath = "pl:shared";
                DebugLog::log("[theme-apply] regular font shared-font fallback faces=%zu",
                              nxui::shared_fonts::faceCount());
            } else {
                regularFontLoaded = m_fontNormal.load(gpu, ren, fallbackFontPath, 24);
                DebugLog::log("[theme-apply] regular font DejaVu fallback: path=%s loaded=%d",
                              fallbackFontPath.c_str(),
                              regularFontLoaded ? 1 : 0);
                if (regularFontLoaded)
                    m_loadedRegularFontPath = desiredRegularFontPath;
            }
        } else {
            m_loadedRegularFontPath = desiredRegularFontPath;
        }
        if (regularFontLoaded) {
            settingsLayoutNeedsRebuild = true;
            applyLockScreenClockFont();
            if (m_themeShop) {
                m_themeShop->setLockClockFontContext(
                    SD_ASSETS,
                    m_loadedRegularFontPath.empty() || m_loadedRegularFontPath == "pl:shared"
                        ? std::string(SD_ASSETS) + "/fonts/DejaVuSans.ttf"
                        : m_loadedRegularFontPath);
            }
        }
    } else {
        DebugLog::log("[theme-apply] regular font: path=%s exists=%d reloaded=%d loaded=%d",
                      safeLogPath(effectiveRegularFontPath),
                      regularFontExists ? 1 : 0,
                      0,
                      1);
    }

    if (smallFontNeedsReload) {
        bool smallFontLoaded = false;
        if (smallFontExists) {
            smallFontLoaded = m_fontSmall.load(gpu, ren, effectiveSmallFontPath, 18);
            if (smallFontLoaded)
                nxui::shared_fonts::attachFallbacks(m_fontSmall);
        }
        DebugLog::log("[theme-apply] small font: path=%s exists=%d reloaded=%d loaded=%d",
                      safeLogPath(effectiveSmallFontPath),
                      smallFontExists ? 1 : 0,
                      1,
                      smallFontLoaded ? 1 : 0);
        if (!smallFontLoaded) {
            smallFontLoaded = nxui::shared_fonts::loadUiFont(m_fontSmall, gpu, ren, 18);
            if (smallFontLoaded) {
                m_loadedSmallFontPath = "pl:shared";
                DebugLog::log("[theme-apply] small font shared-font fallback faces=%zu",
                              nxui::shared_fonts::faceCount());
            } else {
                smallFontLoaded = m_fontSmall.load(gpu, ren, fallbackFontPath, 18);
                DebugLog::log("[theme-apply] small font DejaVu fallback: path=%s loaded=%d",
                              fallbackFontPath.c_str(),
                              smallFontLoaded ? 1 : 0);
                if (smallFontLoaded)
                    m_loadedSmallFontPath = desiredSmallFontPath;
            }
        } else {
            m_loadedSmallFontPath = desiredSmallFontPath;
        }
        if (smallFontLoaded)
            settingsLayoutNeedsRebuild = true;
    } else {
        DebugLog::log("[theme-apply] small font: path=%s exists=%d reloaded=%d loaded=%d",
                      safeLogPath(effectiveSmallFontPath),
                      smallFontExists ? 1 : 0,
                      0,
                      1);
    }

    if (gameCardNeedsReload) {
        bool gameCardLoaded = gameCardExists
            && switchu::icons::loadPlainTexture(m_gameCardTex, gpu, ren, gameCardPath);
        DebugLog::log("[theme-apply] gamecard icon: path=%s exists=%d reloaded=%d loaded=%d",
                      safeLogPath(gameCardPath),
                      gameCardExists ? 1 : 0,
                      1,
                      gameCardLoaded ? 1 : 0);
        if (!gameCardLoaded) {
            gameCardLoaded = switchu::icons::loadPlainTexture(m_gameCardTex, gpu, ren,
                                                              defaultGameCardPath);
            DebugLog::log("[theme-apply] gamecard fallback: path=%s loaded=%d",
                          defaultGameCardPath.c_str(),
                          gameCardLoaded ? 1 : 0);
        }
        if (gameCardLoaded)
            m_loadedGameCardPath = desiredGameCardPath;
    } else {
        DebugLog::log("[theme-apply] gamecard icon: path=%s exists=%d reloaded=%d loaded=%d",
                      safeLogPath(gameCardPath),
                      gameCardExists ? 1 : 0,
                      0,
                      1);
    }

    if (m_background) {
        DebugLog::log("[theme-apply] background config start: preset=%s", presetRef.c_str());
        WaraWaraBackground::Config backgroundConfig;
        backgroundConfig.layout = toBackgroundLayout(preset.background.layout);
        backgroundConfig.shapeSet = toBackgroundShapeSet(preset.background.shapeSet);
        backgroundConfig.symmetry = toBackgroundSymmetry(preset.background.symmetry);
        backgroundConfig.shapeCount = std::max(1, preset.background.shapeCount);
        backgroundConfig.gridColumns = preset.background.gridColumns;
        backgroundConfig.gridRows = preset.background.gridRows;
        backgroundConfig.spacingX = preset.background.spacingX;
        backgroundConfig.spacingY = preset.background.spacingY;
        backgroundConfig.sizeMin = preset.background.sizeMin;
        backgroundConfig.sizeMax = preset.background.sizeMax;
        backgroundConfig.speedMin = preset.background.speedMin;
        backgroundConfig.speedMax = preset.background.speedMax;
        backgroundConfig.wobble = preset.background.wobble;
        backgroundConfig.opacity = preset.background.opacity;
        backgroundConfig.rotationSpeed = preset.background.rotationSpeed;
        backgroundConfig.fixedOrientation = preset.background.fixedOrientation;
        backgroundConfig.orientationDegrees = preset.background.orientationDegrees;
        backgroundConfig.cornerRoundness = preset.background.cornerRoundness;
        // Custom wallpapers must be fully opaque; built-in themes often carry
        // imageOpacity=0 (gradient-only), which made a chosen wallpaper load
        // but render invisibly wherever no hero covered the HOME background.
        backgroundConfig.imageOpacity = customHomeWallpaperActive
            ? 1.f : preset.background.imageOpacity;
        // Portrait fills the tall canvas; landscape keeps the preset fit mode.
        // Customize override supplies its own cover/focus from the crop bake.
        const bool useCustomFocus = themeshop::customize::backgroundOverrideActive(
                m_config.customizeBackgroundOverride)
            && (themeshop::customize::hasCustomImage(
                    themeshop::customize::WallpaperSlot::HomeLandscape)
                || themeshop::customize::hasCustomImage(
                    themeshop::customize::WallpaperSlot::HomePortrait));
        if (useCustomFocus) {
            backgroundConfig.imageCover = m_homeLayout.isPortrait() ? true : customCover;
            backgroundConfig.imageFocusX = customFocusX;
            backgroundConfig.imageFocusY = customFocusY;
        } else {
            backgroundConfig.imageCover = m_homeLayout.isPortrait()
                ? true
                : preset.background.imageCover;
            backgroundConfig.imageFocusX = preset.background.imageFocusX;
            // Landscape wallpaper on Flip-Grip: slight upper bias. Dedicated portrait
            // art keeps the author focus (default center).
            if (m_homeLayout.isPortrait() && !preferPortraitWallpaper)
                backgroundConfig.imageFocusY = 0.42f;
            else
                backgroundConfig.imageFocusY = preset.background.imageFocusY;
        }
        backgroundConfig.shapesEnabled = m_config.backgroundShapesEnabled;
        m_background->setConfig(backgroundConfig);
        m_background->setRect(m_homeLayout.isPortrait()
            ? m_homeLayout.contentCanvas()
            : nxui::Rect{0.f, 0.f, 1280.f, 720.f});
        // Theme config regenerates shapes — re-assert lite suppress if Battery
        // Saver or a Frame Tap reclaim currently holds art down.
        if (frameTapArtSuppressed())
            applyFrameTapLiteBackground(true);

        if (backgroundImageNeedsReload) {
            const bool imageLoaded = imageExists && m_background->loadImage(gpu, ren, backgroundImagePath);
            DebugLog::log("[theme-apply] background image: path=%s exists=%d reloaded=%d loaded=%d",
                          safeLogPath(backgroundImagePath),
                          imageExists ? 1 : 0,
                          1,
                          imageLoaded ? 1 : 0);
            if (!imageLoaded) {
                if (m_backgroundImageLoaded)
                    m_background->clearImage();
                m_backgroundImageLoaded = false;
                m_loadedBackgroundImagePath.clear();
                DebugLog::log("[theme-apply] background image cleared");
                if (!backgroundImagePath.empty()) {
                    m_pendingBackgroundImagePath = backgroundImagePath;
                    m_backgroundImageRetryFrames = 2;
                    DebugLog::log("[theme-apply] background image retry scheduled: path=%s",
                                  safeLogPath(backgroundImagePath));
                }
            } else {
                m_backgroundImageLoaded = true;
                m_loadedBackgroundImagePath = backgroundImagePath;
            }
        } else {
            DebugLog::log("[theme-apply] background image: path=%s exists=%d reloaded=%d loaded=%d",
                          safeLogPath(backgroundImagePath),
                          imageExists ? 1 : 0,
                          0,
                          m_backgroundImageLoaded ? 1 : 0);
        }
    } else {
        DebugLog::log("[theme-apply] background widget missing");
    }

    if (settingsLayoutNeedsRebuild && m_settings && m_settings->isActive()) {
        m_settings->rebuildCurrentTab();
        DebugLog::log("[theme-apply] settings current tab rebuilt for font change");
    }

    if (needsGpuResourceReload)
        ren.reclaimReleasedTextureSlotsAfterIdle();

    syncLockCustomizeWallpaper();
    DebugLog::log("[theme-apply] resources done: preset=%s", presetRef.c_str());
}

void WiiUMenuApp::retryPendingBackgroundImage() {
    if (m_pendingBackgroundImagePath.empty() || !m_background)
        return;
    if (m_backgroundImageRetryFrames > 0) {
        --m_backgroundImageRetryFrames;
        return;
    }

    const std::string expectedPath = resolveThemeAssetPath(
        m_effectivePreset, m_effectivePreset.background.imagePath);
    if (expectedPath != m_pendingBackgroundImagePath) {
        DebugLog::log("[theme-apply] background retry cancelled after theme changed");
        m_pendingBackgroundImagePath.clear();
        return;
    }

    ++m_backgroundImageRetryAttempts;
    const bool exists = pathExists(m_pendingBackgroundImagePath);
    bool loaded = false;
    if (exists) {
        app().gpu().waitIdle();
        loaded = m_background->loadImage(app().gpu(), app().renderer(),
                                         m_pendingBackgroundImagePath);
    }
    DebugLog::log("[theme-apply] background retry %d/3: path=%s exists=%d loaded=%d",
                  m_backgroundImageRetryAttempts,
                  safeLogPath(m_pendingBackgroundImagePath),
                  exists ? 1 : 0, loaded ? 1 : 0);

    if (loaded) {
        m_backgroundImageLoaded = true;
        m_loadedBackgroundImagePath = m_pendingBackgroundImagePath;
        m_pendingBackgroundImagePath.clear();
        m_backgroundImageRetryAttempts = 0;
        return;
    }

    if (m_backgroundImageRetryAttempts >= 3) {
        DebugLog::log("[theme-apply] background retry exhausted: path=%s",
                      safeLogPath(m_pendingBackgroundImagePath));
        m_pendingBackgroundImagePath.clear();
        return;
    }
    m_backgroundImageRetryFrames = 2 << (m_backgroundImageRetryAttempts - 1);
}

void WiiUMenuApp::applyHomeChrome() {
    const nxui::Theme& chrome = m_homeChrome;

    // Soft HUD edges — withAlpha replaces the token alpha (dark default ~0.18).
    const nxui::Color chipBorder = chrome.panelBorder.withAlpha(0.12f);
    const nxui::Color chipHighlight = chrome.panelHighlight.withAlpha(
        chrome.mode == nxui::ThemeMode::Dark ? 0.06f : 0.18f);

    if (m_clock) {
        m_clock->setBaseColor(chrome.panelBase);
        m_clock->setBorderColor(chipBorder);
        m_clock->setHighlightColor(chipHighlight);
        m_clock->setTextColor(chrome.textPrimary);
        m_clock->setSecondaryTextColor(chrome.textSecondary);
    }

    if (m_battery) {
        m_battery->setBaseColor(chrome.panelBase);
        m_battery->setBorderColor(chipBorder);
        m_battery->setHighlightColor(chipHighlight);
        m_battery->setTextColor(chrome.textPrimary);
    }

    if (m_titlePill) {
        m_titlePill->setBackingColor(chrome.panelBase.withAlpha(1.f));
        m_titlePill->setBaseColor(chrome.panelBase.withAlpha(0.98f));
        m_titlePill->setBorderColor(chrome.panelBorder.withAlpha(0.70f));
        m_titlePill->setHighlightColor(chrome.panelHighlight.withAlpha(0.24f));
        m_titlePill->setTextColor(chrome.textPrimary);
    }

    if (m_pageIndicator) {
        m_pageIndicator->setBaseColor(chrome.panelBase);
        m_pageIndicator->setBorderColor(chipBorder);
        m_pageIndicator->setHighlightColor(chipHighlight);
        m_pageIndicator->setTheme(&m_homeChrome);
    }
    if (m_folderHeader) {
        m_folderHeader->setBackingColor(chrome.panelBase.withAlpha(1.f));
        m_folderHeader->setBaseColor(chrome.panelBase.withAlpha(0.98f));
        m_folderHeader->setBorderColor(chrome.panelBorder.withAlpha(0.70f));
        m_folderHeader->setHighlightColor(chrome.panelHighlight.withAlpha(0.24f));
    }
    if (m_folderHeaderLabel)
        m_folderHeaderLabel->setTextColor(chrome.textPrimary);
    if (m_profileLock)
        m_profileLock->setTheme(&m_homeChrome);
    if (m_layoutFlip)
        m_layoutFlip->setTheme(&m_homeChrome);
    if (m_orientationBtn)
        m_orientationBtn->setTheme(&m_homeChrome);

    m_sidebar.applyTheme(m_homeChrome);
    syncColourIconContrast();
}

void WiiUMenuApp::updateHeroAwareChrome(bool force) {
    HeroChromeAdapt desired = HeroChromeAdapt::Off;
    // Full-opacity heroes are single-row only; dimmed grid heroes leave chrome alone.
    const bool fullHeroContext =
        presentationLayoutMode() == AppLayoutMode::DynamicLine;

    if (fullHeroContext && m_steamGridDbBackdrop
        && m_steamGridDbBackdrop->hasDisplayedHero()) {
        const float luma = m_steamGridDbBackdrop->displayedHeroLuminance();
        if (luma >= 0.f) {
            // Hysteresis avoids flicker when focus skims near-threshold heroes.
            const float darkEnter = 0.42f;
            const float darkExit = 0.50f;
            const float lightEnter = 0.58f;
            const float lightExit = 0.50f;
            if (m_theme.mode == nxui::ThemeMode::Light) {
                const float limit = (m_heroChromeAdapt == HeroChromeAdapt::ForceDark)
                    ? darkExit : darkEnter;
                if (luma < limit)
                    desired = HeroChromeAdapt::ForceDark;
            } else if (m_theme.mode == nxui::ThemeMode::Dark) {
                const float limit = (m_heroChromeAdapt == HeroChromeAdapt::ForceLight)
                    ? lightExit : lightEnter;
                if (luma > limit)
                    desired = HeroChromeAdapt::ForceLight;
            }
        }
    }

    // Colour-icon contrast must track every hero change even when chrome mode
    // stays put (otherwise adapt never releases after the first hero).
    if (!force && desired == m_heroChromeAdapt) {
        syncColourIconContrast();
        return;
    }

    m_heroChromeAdapt = desired;
    if (desired == HeroChromeAdapt::ForceDark) {
        m_homeChrome = nxui::Theme::dark();
    } else if (desired == HeroChromeAdapt::ForceLight) {
        m_homeChrome = nxui::Theme::light();
    } else {
        m_homeChrome = m_theme;
    }
    // Keep the user's cursor brand while chrome contrast flips.
    m_homeChrome.cursorNormal = m_theme.cursorNormal;
    m_homeChrome.cursorGlow = m_theme.cursorGlow;
    m_homeChrome.cursorCornerRadius = m_theme.cursorCornerRadius;
    m_homeChrome.cursorBorderWidth = m_theme.cursorBorderWidth;
    applyHomeChrome();
}

void WiiUMenuApp::syncHeroBackdropPresentation() {
    if (!m_steamGridDbBackdrop)
        return;
    m_steamGridDbBackdrop->setLayoutMode(presentationLayoutMode());
    updateHeroAwareChrome(true);
}

// Use the selected theme, never the adaptive foreground for a bright hero.
// A dark theme with a very light secondary colour should still fade to dark.
void WiiUMenuApp::applyTheme() {
    DebugLog::log("[theme-apply] widget recolor start");
    m_homeChrome = m_theme;
    m_heroChromeAdapt = HeroChromeAdapt::Off;
    m_background->setAccentColor(m_theme.backgroundAccent);
    m_background->setSecondaryColor(m_theme.background);
    m_background->setDarkReveal(m_theme.mode == nxui::ThemeMode::Dark);
    m_background->setShapeColor(m_theme.shapeColor);
    if (m_steamGridDbBackdrop)
        m_steamGridDbBackdrop->setGridHeroMaskColors(m_theme.background, m_theme.backgroundAccent,
                                                   m_theme.mode == nxui::ThemeMode::Dark);
    DebugLog::log("[theme-apply] widget recolor background done");

    for (auto& icon : m_grid->allIcons()) {
        icon->setBaseColor(m_theme.iconDefault);
        icon->setBorderColor(m_theme.panelBorder);
        icon->setHighlightColor(m_theme.panelHighlight);
        icon->setCornerRadius(m_theme.iconCornerRadius);
        icon->setLoadingColor(m_theme.cursorNormal);
        icon->setThemeMode(m_theme.mode);
    }
    DebugLog::log("[theme-apply] widget recolor grid icons done");

    m_cursor->setColor(m_theme.cursorNormal);
    m_cursor->setCornerRadius(m_theme.cursorCornerRadius);
    m_cursor->setBorderWidth(m_theme.cursorBorderWidth);
    DebugLog::log("[theme-apply] widget recolor cursors done");

    applyHomeChrome();
    if (m_profileCarousel)
        m_profileCarousel->setTheme(&m_theme);
    DebugLog::log("[theme-apply] widget recolor HUD done");

    m_userSelect->setTheme(&m_theme);
    m_userSelect->cursor().setColor(m_theme.cursorNormal);

    if (m_dialog) {
        m_dialog->setTheme(&m_theme);
        m_dialog->setBaseColor(m_theme.panelBase);
        m_dialog->setBorderColor(m_theme.panelBorder);
        m_dialog->setHighlightColor(m_theme.panelHighlight);
        m_dialog->cursor().setColor(m_theme.cursorNormal);
    }
    if (m_contextMenu)
        m_contextMenu->setTheme(&m_theme);
    DebugLog::log("[theme-apply] widget recolor overlays done");

    if (m_settings)
        m_settings->setTheme(&m_theme);
    if (m_themeShop)
        m_themeShop->setTheme(&m_theme);
    if (m_gameOptions)
        m_gameOptions->setTheme(&m_theme);
    if (m_steamGridDbPicker)
        m_steamGridDbPicker->setTheme(&m_theme);
    if (m_heroCustomize)
        m_heroCustomize->setTheme(&m_theme);
    if (m_paletteCustomize)
        m_paletteCustomize->setTheme(&m_theme);
    if (m_folderOptions)
        m_folderOptions->setTheme(&m_theme);
    if (m_controllerTest)
        m_controllerTest->setTheme(&m_theme);
    if (m_quickSettings)
        m_quickSettings->setTheme(&m_theme);
    if (m_textEntry)
        m_textEntry->setTheme(&m_theme);

    // Re-evaluate hero contrast after a theme change (may re-apply chrome).
    updateHeroAwareChrome(true);
    DebugLog::log("[theme-apply] widget recolor complete");
}

void WiiUMenuApp::rebuildThemeFromColors() {
    DebugLog::log("[theme-apply] rebuild start: activePreset=%s", m_activePresetName.c_str());
    m_effectivePreset = buildEffectiveThemePreset();
    DebugLog::log("[theme-apply] effective preset resolved: id=%s name=%s source=%s installPath=%s",
                  safeLogPath(m_effectivePreset.id),
                  m_effectivePreset.name.c_str(),
                  themeSourceName(m_effectivePreset.source),
                  safeLogPath(m_effectivePreset.installPath));
    m_theme = m_effectivePreset.toTheme();
    DebugLog::log("[theme-apply] theme object rebuilt");

    DebugLog::log("[theme-apply] applyThemeResources start: preset=%s",
                  safeLogPath(m_effectivePreset.id.empty() ? m_effectivePreset.name : m_effectivePreset.id));
    applyThemeResources(m_effectivePreset);
    DebugLog::log("[theme-apply] applyThemeResources done: preset=%s",
                  safeLogPath(m_effectivePreset.id.empty() ? m_effectivePreset.name : m_effectivePreset.id));

    DebugLog::log("[theme-apply] sidebar.reloadAssets start: pack=%s",
                  m_config.iconPack.empty() ? switchu::icons::kDefaultPackId
                                            : m_config.iconPack.c_str());
    reloadSidebarIcons();
    DebugLog::log("[theme-apply] sidebar.reloadAssets done");

    DebugLog::log("[theme-apply] applyTheme start");
    applyTheme();
    m_forceThemeResourceReload = false;
    DebugLog::log("[theme-apply] rebuild complete: activePreset=%s", m_activePresetName.c_str());
}

ThemePreset* WiiUMenuApp::findPresetPtr(const std::string& name) {
    for (auto& p : m_allPresets)
        if (p.id == name || p.name == name) return &p;
    return nullptr;
}

void WiiUMenuApp::deletePreset(const std::string& presetId) {
    ensureAllThemePresets();
    ThemePreset* preset = findPresetPtr(presetId);
    if (!preset) return;

    ThemePreset* activePreset = findPresetPtr(m_activePresetName);
    std::string activeId = activePreset ? (activePreset->id.empty() ? activePreset->name : activePreset->id)
                                        : m_activePresetName;
    std::string idToDelete = preset->id.empty() ? preset->name : preset->id;
    std::string nameToDelete = preset->name;
    std::string installPath = preset->installPath;
    std::string soundPreset = preset->soundPreset;
    ThemePresetSource source = preset->source;
    bool deletingActive = (activeId == idToDelete);

    m_allPresets.erase(
        std::remove_if(m_allPresets.begin(), m_allPresets.end(),
            [&](const ThemePreset& p) { return p.id == idToDelete || p.name == nameToDelete; }),
        m_allPresets.end());

    auto userPresets = ThemePreset::loadUserPresets();
    userPresets.erase(
        std::remove_if(userPresets.begin(), userPresets.end(),
            [&](const ThemePreset& p) { return p.id == idToDelete || p.name == nameToDelete; }),
        userPresets.end());
    ThemePreset::saveUserPresets(userPresets);

    if (!soundPreset.empty() && m_config.soundPreset == soundPreset) {
        m_config.soundPreset = "wiiu";
        changeSoundPreset(m_config.soundPreset);
    }

    {
        std::string folder = idToDelete;
        if (!installPath.empty()) {
            const auto pos = installPath.find_last_of("/\\");
            folder = (pos == std::string::npos) ? installPath : installPath.substr(pos + 1);
        }
        // package:slug ids store the folder under installPath; strip prefix for pack ids.
        if (folder.rfind("package:", 0) == 0)
            folder = folder.substr(8);
        const std::string themePackId = switchu::icons::makeThemePackId(folder);
        const std::string legacyPackId = switchu::icons::makeThemePackId(idToDelete);
        std::string companionPackId;
        if (const ThemePreset* dying = findPresetPtr(idToDelete))
            companionPackId = dying->icons.packId;
        // Snapshot before preset list changes: folder-named extract is orphaned
        // when the theme goes away (unless it is a builtin like atmos).
        if (!folder.empty() && !isBuiltinIconPack(folder)) {
            const std::string orphan =
                switchu::icons::IconPackInstaller::destinationRootFor(folder);
            if (pathExists(orphan)) {
                switchu::icons::IconPackInstaller::remove(folder);
                DebugLog::log("[icon-pack] removed theme orphan pack=%s", folder.c_str());
            }
        }
        if ((!themePackId.empty() && m_config.iconPack == themePackId)
            || (!legacyPackId.empty() && m_config.iconPack == legacyPackId)
            || (!folder.empty() && m_config.iconPack == folder)
            || (switchu::icons::isThemePackId(m_config.iconPack)
                && switchu::icons::themeFolderFromPackId(m_config.iconPack) == folder)) {
            m_config.iconPack = switchu::icons::kDefaultPackId;
            m_config.save();
            DebugLog::log("[icon-pack] theme removed; pack reset to default");
        }
        (void)companionPackId; // builtins referenced via packId are kept
    }

    // Leave the package BEFORE deleting files — otherwise open fonts/textures can
    // lock the folder, remove_all fails, and Community still thinks it's installed.
    if (deletingActive) {
        m_activePresetName = defaultThemeRef();
        m_config.themePreset = defaultThemeRef();

        ThemePreset* fallback = findPresetPtr(defaultThemeRef());
        if (!fallback)
            fallback = findPresetPtr("Default Light");
        if (fallback) {
            m_activePresetName = fallback->id.empty() ? fallback->name : fallback->id;
            m_config.themePreset = m_activePresetName;
            m_activeColors = fallback->colors;
            m_activeMode = fallback->mode;
            m_forceThemeResourceReload = true;
        }
        rebuildThemeFromColors();
    }

    if (source == ThemePresetSource::InstalledPackage && !installPath.empty()) {
        if (m_themeDeleteFuture.valid()) {
            m_themeDeleteFuture.wait();
            m_themeDeleteFuture = {};
        }
        // Sync remove so Installed → Community reinstall does not race an orphan folder.
        const bool removed = removeDirectoryRecursive(installPath);
        DebugLog::log("[theme-delete] removal %s: %s",
                      removed ? "complete" : "failed", safeLogPath(installPath));
        if (!removed || pathExists(installPath)) {
            // One more pass after resources have switched away.
            const bool retry = removeDirectoryRecursive(installPath);
            DebugLog::log("[theme-delete] retry %s: %s",
                          retry ? "complete" : "failed", safeLogPath(installPath));
        }
    }

    invalidateThemeShopScanCache();
    refreshThemeShopState();
    // Removing from the product sheet used to leave detail open on the next
    // theme (selection falls through after the list rebuild). Return to shelf.
    if (m_themeShop && m_themeShop->detailOpen())
        m_themeShop->closeDetailView();
    m_audio.playSfx(Sfx::ConfirmPositive);
}

void WiiUMenuApp::forgetUninstalledTitle(std::uint64_t titleId) {
    if (titleId == 0)
        return;

    m_pendingUninstalledIds.insert(titleId);
    m_clearedDataTitleIds.erase(titleId);
    m_giftStore.forget(titleId);
    if (m_titleNameStore.forget(titleId) && !m_titleNameStore.save())
        DebugLog::log("[title-names] forget save failed");
    m_catalogTitles.erase(titleId);

    m_allApps.erase(std::remove_if(m_allApps.begin(), m_allApps.end(),
        [titleId](const AppEntry& entry) { return entry.titleId == titleId; }),
        m_allApps.end());

    auto clearSlots = [titleId](std::vector<std::uint64_t>& slots) {
        for (auto& slot : slots) {
            if (slot == titleId)
                slot = 0;
        }
    };
    clearSlots(m_layoutSlots);
    clearSlots(m_portraitLayoutSlots);
    clearSlots(m_derivedPortraitSlots);
    clearSlots(m_lastProjectedSlots);

    m_folderStore.removeTitleFromAllFolders(titleId);
    m_folderStore.clearHomeOverrides(titleId);
    m_folderStore.save();

    // Rail pins are exclusive of HOME/folders, so uninstall has to drop them
    // here or the title ghosts on the siderail until the next move.
    if (switchu::siderail::clearTitle(m_sideRail, titleId)) {
        m_sideRailTitleIcons.erase(titleId);
        m_sideRailTitleContrastMasks.erase(titleId);
        m_sideRailTitleIconKeys.erase(titleId);
        m_sideRailNeedsRemount = true;
    }

    m_gameSizes.erase(titleId);
    m_gameArtwork.erase(titleId);
    m_layoutDirty = true;

    // Capture focus intent before the model rebuild.
    // Grid keeps the same slot (now empty). Single-row hides empties, so land
    // on a neighbouring real title instead of snapping to the first tile.
    const int oldIdx = findTitleIndex(titleId);
    const bool singleRow = m_appLayoutMode == AppLayoutMode::DynamicLine;
    std::uint64_t focusId = 0;
    if (m_grid && oldIdx >= 0) {
        for (int delta : {1, -1, 2, -2, 3, -3}) {
            const int n = oldIdx + delta;
            if (n >= 0 && n < m_model.count()) {
                const auto& entry = m_model.at(n);
                if (entry.titleId != 0 && entry.titleId != titleId
                    && entry.kind != GridEntryKind::Empty
                    && entry.kind != GridEntryKind::WidgetContinuation) {
                    focusId = entry.titleId;
                    break;
                }
            }
        }
    }

    if (m_openFolderId != 0)
        applyDisplayModel(buildOpenFolderModel(m_openFolderId), focusId, false, {}, true);
    else
        applyDisplayModel(buildRootFolderModel(), focusId, false, {}, true);

    if (m_grid) {
        bool focused = false;
        if (!singleRow && oldIdx >= 0
            && oldIdx < m_model.count()
            && m_grid->focusGlobalIndex(oldIdx, true)) {
            focused = true;
        } else if (focusId != 0 && focusTitle(focusId, true)) {
            focused = true;
        } else if (oldIdx >= 0) {
            // Compacted single-row: clamp to the nearest surviving index.
            const int clamped = std::clamp(oldIdx, 0, std::max(0, m_model.count() - 1));
            if (m_model.count() > 0 && m_grid->focusGlobalIndex(clamped, true))
                focused = true;
        }
        if (focused) {
            if (auto* cur = m_grid->focusManager().current()) {
                focusManager().setFocus(cur);
                // So Game Options onClosed does not seek the deleted title and
                // fall through to the top-left tile.
                if (cur->tag() == "glossy_icon") {
                    const auto* icon = static_cast<const GlossyIcon*>(cur);
                    if (icon->titleId() != 0)
                        m_gameOptionsTitleId = icon->titleId();
                }
            }
            updateCursor();
        }
    }

    refreshSideRailAfterCatalog();

    if (m_layoutDirty)
        saveMenuLayout();

    DebugLog::log("[software-delete] forgot title=%016llX locally (pending daemon catalog)",
                  static_cast<unsigned long long>(titleId));
}

std::vector<std::uint64_t> WiiUMenuApp::retainedArtworkIds(std::uint64_t removedTitleId) const {
    std::vector<std::uint64_t> keep;
    keep.reserve(m_allApps.size() + m_folderStore.all().size()
                 + m_widgetStore.all().size() + m_clearedDataTitleIds.size());
    for (const auto& app : m_allApps) {
        if (app.isApplication() && app.titleId != 0
            && app.titleId != removedTitleId
            && m_pendingUninstalledIds.count(app.titleId) == 0) {
            keep.push_back(app.titleId);
        }
    }
    // Folder/widget artwork uses synthetic title ids and must stay.
    for (const auto& folder : m_folderStore.all())
        keep.push_back(folderTitleId(folder.id));
    for (const auto& widget : m_widgetStore.all())
        keep.push_back(switchu::widgets::widgetTitleId(widget.id));
    // Icon-only titles after "delete data, keep icon" keep their artwork.
    for (std::uint64_t id : m_clearedDataTitleIds) {
        if (id != removedTitleId) keep.push_back(id);
    }
    return keep;
}

void WiiUMenuApp::startSoftwareDeletion(uint64_t titleId, const std::string& title,
                                        bool closeGameOptionsOnSuccess, bool keepIcon) {
    // A ready result still belongs to the previous request until sync consumes it.
    if (m_softwareDeleteFuture.valid()) {
        return;
    }

    auto& i18n = nxui::I18n::instance();
    m_softwareDeleteTitleId = titleId;
    m_softwareDeleteTitle = title;
    m_softwareDeleteClosesGameOptions = closeGameOptionsOnSuccess;
    m_softwareDeleteKeepIcon = keepIcon;
    m_dialogReturnFocus = closeGameOptionsOnSuccess
        ? static_cast<nxui::Widget*>(m_gameOptions.get())
        : static_cast<nxui::Widget*>(m_settings.get());
    if (m_progressDialog) {
        // Clear any leftover cancellable state from SteamGridDB / theme jobs.
        m_progressDialog->setCancellable(false);
        raiseProgressDialogAboveOverlays();
        m_progressDialog->show(
            keepIcon
                ? i18n.tr("game.delete_data_progress_title", "Deleting game data")
                : i18n.tr("game.uninstall_progress_title", "Deleting software"),
            i18n.tr("game.uninstall_progress", "Please wait. Do not turn off the console.")
                + std::string("\n") + title,
            -1.f);
        focusManager().setFocus(m_progressDialog.get());
    }

    DebugLog::log("[software-delete] queued title=%016llX",
                  static_cast<unsigned long long>(titleId));
    m_softwareDeleteResult = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    auto retained = keepIcon ? std::vector<std::uint64_t>{} : retainedArtworkIds(titleId);
    m_softwareDeleteFuture = m_threadPool.submit([this, titleId, keepIcon,
                                                  keep = std::move(retained)]() mutable {
        // keepIcon = official "Clear Data" path: delete only the application
        // content entity, keeping the NS application record / HOME icon and
        // save data. Full uninstall removes the record/icon as well.
        m_softwareDeleteResult = keepIcon
            ? nsDeleteApplicationEntity(titleId)
            : nsDeleteApplicationCompletely(titleId);
        if (!keepIcon && titleId != 0 && R_SUCCEEDED(m_softwareDeleteResult)) {
            // Complete SD work inside the existing progress dialog. No worker
            // reads the mutable menu model and cleanup cannot undo NS success.
            try {
                const int n = clearOrphanArtwork(std::move(keep), titleId);
                DebugLog::log("[software-delete] removed %d artwork directories", n);
            } catch (...) {
                DebugLog::log("[software-delete] artwork cleanup failed");
            }
        }
    });
}

void WiiUMenuApp::syncSoftwareDeletion() {
    if (!m_softwareDeleteFuture.valid()
        || m_softwareDeleteFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }

    Result rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    try {
        m_softwareDeleteFuture.get();
        rc = m_softwareDeleteResult;
    } catch (const std::exception& ex) {
        DebugLog::log("[software-delete] worker exception: %s", ex.what());
    } catch (...) {
        DebugLog::log("[software-delete] worker exception: unknown");
    }

    if (m_progressDialog)
        m_progressDialog->hide();

    auto& i18n = nxui::I18n::instance();
    if (R_SUCCEEDED(rc)) {
        DebugLog::log("[software-delete] complete: %s keepIcon=%d",
                      m_softwareDeleteTitle.c_str(), m_softwareDeleteKeepIcon ? 1 : 0);
        const std::uint64_t deletedId = m_softwareDeleteTitleId;
        const std::string deletedTitle = m_softwareDeleteTitle;
        if (m_softwareDeleteKeepIcon && deletedId != 0) {
            // Official Clear Data: content entity deleted, NS application
            // record/icon kept. Keep HOME tile, artwork, layout/folders and
            // control_cache; mark the local entry non-launchable until the
            // next catalog refresh reports the new view flags.
            m_giftStore.unwrap(deletedId);
            m_clearedDataTitleIds.insert(deletedId);
            bool updated = false;
            for (auto& app : m_allApps) {
                if (app.titleId == deletedId) {
                    app.viewFlags = switchu::ns::AppViewFlag_IsValid;
                    if (!deletedTitle.empty())
                        app.title = deletedTitle;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                AppEntry entry;
                char hex[17];
                std::snprintf(hex, sizeof(hex), "%016llX",
                              static_cast<unsigned long long>(deletedId));
                entry.id = hex;
                entry.title = deletedTitle.empty() ? std::string(hex) : deletedTitle;
                entry.titleId = deletedId;
                entry.viewFlags = switchu::ns::AppViewFlag_IsValid;
                entry.kind = GridEntryKind::Application;
                entry.userRequired = true;
                entry.startupUserKnown = true;
                m_allApps.push_back(std::move(entry));
            }
            m_audio.playSfx(Sfx::ConfirmPositive);
            if (m_softwareDeleteClosesGameOptions && m_gameOptions)
                m_gameOptions->hide();
            if (m_openFolderId != 0)
                applyDisplayModel(buildOpenFolderModel(m_openFolderId), deletedId,
                                  false, {}, true);
            else
                applyDisplayModel(buildRootFolderModel(), deletedId, false, {}, true);
            focusTitle(deletedId, true);
            updateCursor();
            // Apply the icon-only look to live tiles immediately; reused icons
            // and later view switches must not fall back to the colored art.
            refreshIconLaunchability(deletedId);
            m_refreshQueued = true;
            m_deferredRefreshFrames = std::max(m_deferredRefreshFrames, 45);
        } else {
            // Drop NACP/icon cache so a reinstall with a new icon is not stuck
            // on the previous control_cache entry.
            if (deletedId != 0)
                switchu::control_cache::remove(deletedId);
            m_audio.playSfx(Sfx::ConfirmPositive);
            if (m_softwareDeleteClosesGameOptions && m_gameOptions) {
                m_gameOptions->hide();
            } else if (m_settings) {
                m_settings->requestToast(
                    i18n.tr("settings.storage.uninstall_success", "Uninstalled successfully."), 2.8f);
                m_settings->rebuildCurrentTab();
                focusManager().setFocus(m_settings.get());
            }
            // Optimistic local drop — daemon catalog rebuild is async and an early
            // refresh can still see the old applist. forgetUninstalledTitle keeps
            // the id filtered until the daemon catches up.
            if (deletedId != 0) {
                forgetUninstalledTitle(deletedId);
            }
            m_refreshQueued = true;
            // Give the daemon a beat to finish the record-event rebuild; the local
            // grid is already updated. AppRecordsChanged will refresh again too.
            m_deferredRefreshFrames = std::max(m_deferredRefreshFrames, 45);
        }
    } else {
        DebugLog::log("[software-delete] failed rc=0x%08X module=%u description=%u",
                      rc, R_MODULE(rc), R_DESCRIPTION(rc));
        const std::string details = fmt::format(
            "{}\nResult: 0x{:08X} (module {}, description {})",
            i18n.tr("settings.storage.uninstall_failed", "Failed to uninstall the selected title."),
            rc, R_MODULE(rc), R_DESCRIPTION(rc));
        if (m_dialog) {
            m_dialog->show(
                i18n.tr("settings.storage.uninstall_failed_title", "Uninstall Failed"),
                details,
                {{i18n.tr("button.ok", "OK"), []() {}, true}});
            focusManager().setFocus(m_dialog.get());
        }
    }

    m_softwareDeleteTitleId = 0;
    m_softwareDeleteTitle.clear();
    m_softwareDeleteClosesGameOptions = false;
    m_softwareDeleteKeepIcon = false;
}

void WiiUMenuApp::rematchIconPackTintsToTheme(bool syncSidebar) {
    float accentH = m_activeColors.accentH;
    float accentS = m_activeColors.accentS;
    float accentL = m_activeColors.accentL;
    if (accentS < 0.05f && accentL < 0.08f
        && (m_activeColors.cursorS >= 0.05f || m_activeColors.cursorL >= 0.08f)) {
        accentH = m_activeColors.cursorH;
        accentS = std::max(0.f, m_activeColors.cursorS);
        accentL = std::max(0.f, m_activeColors.cursorL);
    }
    if (m_themeShop)
        m_themeShop->setThemeMatchAccent(accentH, accentS, accentL);

    // Rematch every pack that already has Match on. Do NOT move/clear Match
    // when a theme switches the active icon pack (e.g. iiSU) - Atmos keeps Auto.
    bool any = false;
    for (auto& [packId, tint] : m_config.iconPackTints) {
        if (!tint.matchTheme)
            continue;
        float meanH = 0.f, meanS = 0.45f, meanL = 0.55f;
        const std::string sample =
            switchu::icons::resolveGlyphPath(SD_ASSETS, packId, "album.png");
        if (!sample.empty())
            switchu::icons::probeIconMeanHsl(sample, meanH, meanS, meanL);
        const auto pivots = switchu::icons::computeMatchThemePivots(
            meanH, meanS, meanL, accentH, accentS, accentL);
        tint.enabled = true;
        tint.matchTheme = true;
        if (tint.grayscale) {
            // Absolute accent H/S for grayscale colorize; keep Light pivot.
            tint.hue = accentH - std::floor(accentH);
            tint.sat = accentS < 0.08f ? 0.45f : accentS;
            tint.light = pivots.light;
        } else {
            tint.hue = pivots.hue;
            tint.sat = pivots.sat;
            tint.light = pivots.light;
        }
        any = true;
    }
    if (!any)
        return;

    m_config.save();
    invalidateSideRailPackTintedFaces();
    if (syncSidebar)
        syncColourIconContrast();
    // Push rematched tints into Theme Shop before invalidating so hslKeys match.
    if (m_themeShop) {
        std::unordered_map<std::string, ThemeShopScreen::IconPackTintState> tints;
        for (const auto& [packId, tint] : m_config.iconPackTints) {
            ThemeShopScreen::IconPackTintState state;
            state.enabled = tint.enabled;
            state.flatten = tint.flatten;
            state.grayscale = tint.grayscale;
            state.matchTheme = tint.matchTheme;
            state.hue = tint.hue;
            state.sat = tint.sat;
            state.light = tint.light;
            tints[packId] = state;
        }
        m_themeShop->setIconPackTintState(tints);
        m_themeShop->setThemeMatchAccent(accentH, accentS, accentL);
        m_themeShop->invalidateIconPackPreviews();
    }
}

void WiiUMenuApp::syncColourIconContrast() {
    // Single-row + hero: colour icons follow HOME chrome (same light/dark flip
    // as mono glyphs). No hero / grid: authored colour, optionally HSL-shifted
    // when custom tint is on. Theme > Options arms the feature.
    const bool fullHero =
        presentationLayoutMode() == AppLayoutMode::DynamicLine
        && m_steamGridDbBackdrop
        && m_steamGridDbBackdrop->hasDisplayedHero();
    const bool adaptColour = m_config.iconContrastAdapt && fullHero;

    const std::string activePackId = resolvedIconPackId();
    const AppConfig::IconPackTint packTint = m_config.iconPackTintFor(activePackId);
    switchu::icons::HslAdjust hsl;
    hsl.enabled = packTint.enabled;
    hsl.flatten = packTint.flatten;
    hsl.grayscale = packTint.grayscale;
    hsl.hue = std::clamp(packTint.hue, 0.f, 1.f);
    hsl.sat = std::clamp(packTint.sat, 0.f, 1.f);
    hsl.light = std::clamp(packTint.light, 0.f, 1.f);
    // Side-rail pack-tint is optional: chrome glyphs can stay authored colour
    // while Change View / orientation still follow the pack HSL.
    switchu::icons::HslAdjust railHsl = hsl;
    if (!m_sideRail.usePackTint) {
        railHsl.enabled = false;
        railHsl.flatten = false;
        railHsl.grayscale = false;
    }

    const auto& prev = m_sidebar.iconHslAdjust();
    const bool hslChanged =
        prev.enabled != railHsl.enabled
        || prev.flatten != railHsl.flatten
        || prev.grayscale != railHsl.grayscale
        || std::fabs(prev.hue - railHsl.hue) > 0.0005f
        || std::fabs(prev.sat - railHsl.sat) > 0.0005f
        || std::fabs(prev.light - railHsl.light) > 0.0005f;

    m_sidebar.setIconHslAdjust(railHsl);
    if (m_layoutFlip)
        m_layoutFlip->setIconHslAdjust(hsl);
    if (m_orientationBtn)
        m_orientationBtn->setIconHslAdjust(hsl);
    m_sidebar.setColourIconContrast(adaptColour);
    if (m_layoutFlip)
        m_layoutFlip->setColourIconContrast(adaptColour);
    if (m_orientationBtn)
        m_orientationBtn->setColourIconContrast(adaptColour);

    if (hslChanged) {
        // Rebake colour glyphs (and Change View) with the new HSL adjust.
        // Do not log the unchanged path — syncColourIconContrast runs every
        // frame from updateHeroAwareChrome; SD log spam soft-locks the console.
        // Fast return: the deferred initial-asset pass (two frames after the
        // first present) already runs reloadSidebarIcons() with this HSL, so do
        // not also pay for the full pack reload before the first frame.
        // Drop cached faces that bake pack HSL so they rebake with new values.
        for (std::uint64_t tid : m_sideRail.titlePackTint) {
            m_sideRailTitleIcons.erase(tid);
            m_sideRailTitleContrastMasks.erase(tid);
            m_sideRailTitleIconKeys.erase(tid);
        }
        for (int i = 0; i < static_cast<int>(switchu::siderail::SystemId::Count); ++i) {
            const std::uint64_t tid = switchu::siderail::systemTitleId(
                static_cast<switchu::siderail::SystemId>(i));
            m_sideRailTitleIcons.erase(tid);
            m_sideRailTitleContrastMasks.erase(tid);
            m_sideRailTitleIconKeys.erase(tid);
        }
        if (m_deferredInitialAssetFrames == 0)
            reloadSidebarIcons();
        m_sidebar.setColourIconContrast(adaptColour);
        if (m_layoutFlip)
            m_layoutFlip->setColourIconContrast(adaptColour);
        if (m_orientationBtn)
            m_orientationBtn->setColourIconContrast(adaptColour);
    }
}

#ifdef SWITCHU_MENU
// Settings -> Edit game icons & artwork: pick an installed game from a
// scrollable list, then open its Game Options on the Artwork tab so every
// kind (Hero / Logo / Icon / Poster / wide / square / Side rail) can be edited.
void WiiUMenuApp::openArtworkGameChooser() {
    if (!m_steamGridDbPicker)
        return;
    if (m_overlayLayer && m_steamGridDbPicker) {
        m_overlayLayer->removeChild(m_steamGridDbPicker.get());
        m_overlayLayer->addChild(m_steamGridDbPicker);
    }
    std::vector<std::pair<std::uint64_t, std::string>> apps;
    apps.reserve(m_allApps.size());
    for (const auto& app : m_allApps) {
        if (app.isApplication() && app.titleId != 0 && !app.title.empty())
            apps.emplace_back(app.titleId, app.title);
    }
    std::sort(apps.begin(), apps.end(), [](const auto& a, const auto& b) {
        return a.second < b.second;
    });
    m_steamGridDbPicker->setSteamGridDbAvailable(true);
    m_steamGridDbPicker->setCanvasSize(m_homeLayout.logicalW(), m_homeLayout.logicalH());
    m_steamGridDbPicker->showAppChooser(
        std::move(apps),
        nxui::I18n::instance().tr("settings.steamgriddb.edit_artwork_choose",
                                  "Choose a game to edit its artwork"),
        [this](std::uint64_t tid) {
            if (!m_grid)
                return;
            for (auto& icon : m_grid->allIcons()) {
                if (icon && icon->titleId() == tid) {
                    showGameContextMenu(icon.get(), /*preferArtworkTab=*/true);
                    return;
                }
            }
        });
    focusManager().setFocus(m_steamGridDbPicker.get());
}
#endif

#ifdef SWITCHU_MENU
// Settings -> background FTP / MTP switches for the PC manager. Both keep
// running while you browse the HOME desktop (live reload).
void WiiUMenuApp::openConnectPcDialog() {
    if (!m_dialog) return;
    auto& i18n = nxui::I18n::instance();
    if (focusManager().current() != m_dialog.get()) m_dialogReturnFocus = focusManager().current();
    m_audio.playSfx(Sfx::ModalShow);
    static bool s_ftpStartFailed = false;
    const bool ftpOn = switchu::remote::ftpRunning();
    const bool mtpOn = switchu::usb::mtpConnected();
    std::string body = i18n.tr("settings.steamgriddb.connect_status", "Background services for the PC manager:");
    body += "\nFTP (port 5000): ";
    body += ftpOn ? i18n.tr("settings.steamgriddb.state_on", "ON") : i18n.tr("settings.steamgriddb.state_off", "OFF");
    if (s_ftpStartFailed && !ftpOn)
        body += " - " + i18n.tr("settings.steamgriddb.ftp_start_failed", "failed to start, port 5000 may be busy");
    if (ftpOn) {
        const std::string ip = switchu::remote::localIp();
        body += "\n";
        body += i18n.tr("settings.steamgriddb.ftp_address_label", "FTP 地址：");
        body += ip.empty() ? i18n.tr("settings.steamgriddb.ftp_address_unknown", "未知（请先连接 Wi-Fi/网络）")
                           : (ip + ":5000");
    }
    body += "\nMTP: ";
    body += mtpOn ? i18n.tr("settings.steamgriddb.state_on", "ON") : i18n.tr("settings.steamgriddb.state_off", "OFF");
    body += "\n";
    body += i18n.tr("settings.steamgriddb.mtp_builtin_note",
        "MTP is built into SwitchU — no extra plugin or sysmodule is needed.");
    body += "\n";
    body += i18n.tr("settings.steamgriddb.connect_tips",
        "FTP: connect with the PC tool or any FTP client to this Switch IP, port 5000, anonymous. MTP works with any MTP responder (DBI, Album MTP, SwitchU-MTP).");
    m_dialog->show(
        i18n.tr("settings.steamgriddb.connect_pc_title", "Connect to PC"),
        body,
        {
            {ftpOn ? i18n.tr("settings.steamgriddb.ftp_off", "Turn FTP OFF")
                   : i18n.tr("settings.steamgriddb.ftp_on", "Turn FTP ON"), [this, ftpOn]() {
                if (ftpOn) { switchu::remote::stopFtp(); s_ftpStartFailed = false; }
                else { s_ftpStartFailed = !switchu::remote::startFtp(); }
                openConnectPcDialog();
            }, true},
            {mtpOn ? i18n.tr("settings.steamgriddb.mtp_off", "Turn MTP OFF")
                   : i18n.tr("settings.steamgriddb.mtp_on", "Turn MTP ON"), [this, mtpOn]() {
                if (mtpOn) switchu::usb::mtpStop(); else switchu::usb::mtpStart();
                openConnectPcDialog();
            }, true},
            {i18n.tr("button.close", "Close"), []() {}, true},
        }, 0, {});
    focusManager().setFocus(m_dialog.get());
}
#endif
