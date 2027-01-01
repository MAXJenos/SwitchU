#include "TabBuilders.hpp"

#include <nxui/core/I18n.hpp>

#include <algorithm>
#include <cmath>

SettingsScreen::Tab settings::tabs::SteamGridDbTab::build(SettingsScreen& screen) {
    using ItemType = SettingsScreen::ItemType;
    using SettingItem = SettingsScreen::SettingItem;
    auto& i18n = nxui::I18n::instance();

    SettingsScreen::Tab tab;
    tab.name = i18n.tr("settings.tabs.steamgriddb", "SteamGridDB");

    // Entry point to the per-game artwork editor (pick a game -> all kinds).
    SettingItem editArtwork;
    editArtwork.type = ItemType::Action;
    editArtwork.label = i18n.tr("settings.steamgriddb.edit_artwork",
                                "Edit game icons & artwork");
    editArtwork.buttonLabel = i18n.tr("settings.steamgriddb.edit_artwork_button",
                                      "Choose game");
    editArtwork.description = i18n.tr("settings.steamgriddb.edit_artwork_desc",
        "Pick an installed game to change its icon, hero, logo, posters and more.");
    editArtwork.onChange = [&screen](SettingItem&) {
        if (screen.m_editGameArtworkCb)
            screen.m_editGameArtworkCb();
    };
    tab.items.push_back(std::move(editArtwork));

    SettingItem section;
    section.type = ItemType::Section;
    section.label = i18n.tr("settings.steamgriddb.section", "Game artwork");
    tab.items.push_back(std::move(section));

    SettingItem enabled;
    enabled.type = ItemType::Toggle;
    enabled.label = i18n.tr("settings.steamgriddb.enabled", "Display SteamGridDB artwork");
    enabled.description = i18n.tr("settings.steamgriddb.enabled_desc",
        "Where artwork appears.");
    enabled.boolVal = screen.m_steamGridDbEnabled;
    enabled.anim01 = enabled.boolVal ? 1.f : 0.f;
    enabled.onChange = [&screen](SettingItem& item) {
        screen.m_steamGridDbEnabled = item.boolVal;
        if (screen.m_steamGridDbEnabledCb)
            screen.m_steamGridDbEnabledCb(item.boolVal);
    };
    tab.items.push_back(std::move(enabled));

    auto addViewToggle = [&](const char* labelKey, const char* label,
                             const char* descKey, const char* desc,
                             bool& flag) {
        SettingItem item;
        item.type = ItemType::Toggle;
        item.label = i18n.tr(labelKey, label);
        item.description = i18n.tr(descKey, desc);
        item.boolVal = flag;
        item.anim01 = item.boolVal ? 1.f : 0.f;
        item.indentLevel = 1;
        item.enabled = screen.m_steamGridDbEnabled;
        item.onChange = [&screen, &flag](SettingItem& self) {
            if (!screen.m_steamGridDbEnabled)
                return;
            flag = self.boolVal;
            if (screen.m_steamGridDbViewFlagsCb) {
                screen.m_steamGridDbViewFlagsCb(screen.m_steamGridDbShowInGrid,
                                                screen.m_steamGridDbShowInDynamicLine,
                                                screen.m_steamGridDbShowInFolders);
            }
        };
        tab.items.push_back(std::move(item));
    };

    addViewToggle("settings.steamgriddb.show_grid", "Show heroes in Grid view",
                  "settings.steamgriddb.show_grid_desc",
                  "Behind the grid.",
                  screen.m_steamGridDbShowInGrid);
    addViewToggle("settings.steamgriddb.show_line", "Show heroes in Single-row view",
                  "settings.steamgriddb.show_line_desc",
                  "Behind the carousel.",
                  screen.m_steamGridDbShowInDynamicLine);
    addViewToggle("settings.steamgriddb.show_folders", "Show heroes inside folders",
                  "settings.steamgriddb.show_folders_desc",
                  "Inside open folders.",
                  screen.m_steamGridDbShowInFolders);

    SettingItem poster;
    poster.type = ItemType::Toggle;
    poster.label = i18n.tr("settings.steamgriddb.show_poster_line",
                           "Show Poster artwork in single-row view");
    poster.description = i18n.tr("settings.steamgriddb.show_poster_line_desc",
        "Tall covers on the carousel.");
    poster.boolVal = screen.m_steamGridDbShowPosterInDynamicLine;
    poster.anim01 = poster.boolVal ? 1.f : 0.f;
    poster.indentLevel = 1;
    poster.enabled = screen.m_steamGridDbEnabled;
    poster.onChange = [&screen](SettingItem& self) {
        if (!screen.m_steamGridDbEnabled)
            return;
        screen.m_steamGridDbShowPosterInDynamicLine = self.boolVal;
        if (screen.m_steamGridDbPosterInLineCb)
            screen.m_steamGridDbPosterInLineCb(self.boolVal);
    };
    tab.items.push_back(std::move(poster));

    SettingItem logo;
    logo.type = ItemType::Toggle;
    logo.label = i18n.tr("settings.steamgriddb.show_logo_line",
                         "Show logo in single-row view");
    logo.description = i18n.tr("settings.steamgriddb.show_logo_line_desc",
        "Logo above the carousel.");
    logo.boolVal = screen.m_steamGridDbShowLogoInDynamicLine;
    logo.anim01 = logo.boolVal ? 1.f : 0.f;
    logo.indentLevel = 1;
    logo.enabled = screen.m_steamGridDbEnabled;
    logo.onChange = [&screen](SettingItem& self) {
        if (!screen.m_steamGridDbEnabled)
            return;
        screen.m_steamGridDbShowLogoInDynamicLine = self.boolVal;
        if (screen.m_steamGridDbLogoInLineCb)
            screen.m_steamGridDbLogoInLineCb(self.boolVal);
    };
    tab.items.push_back(std::move(logo));

    SettingItem quality;
    quality.type = ItemType::Selector;
    quality.label = i18n.tr("settings.steamgriddb.hero_quality", "Hero backdrop quality");
    quality.options = {
        i18n.tr("settings.steamgriddb.hero_quality_off", "Off (don't store files)"),
        i18n.tr("settings.steamgriddb.hero_quality_low", "Low (320, 4×)"),
        i18n.tr("settings.steamgriddb.hero_quality_medium", "Medium (640, 2×)"),
        i18n.tr("settings.steamgriddb.hero_quality_high", "High (full 1280)")
    };
    quality.intVal = std::clamp(screen.m_steamGridDbHeroQuality, 0, 3);
    quality.indentLevel = 1;
    quality.enabled = screen.m_steamGridDbEnabled;
    auto applyHeroQualityDesc = [](SettingItem& self) {
        auto& i18n = nxui::I18n::instance();
        if (self.intVal >= 3) {
            self.description = i18n.tr("settings.steamgriddb.hero_quality_high_warn",
                "High uses full-resolution heroes and can hurt HOME performance / hitching.");
            self.descriptionAlert = true;
        } else {
            self.description = i18n.tr("settings.steamgriddb.hero_quality_desc",
                "Adjust hero backdrop for quality/performance.");
            self.descriptionAlert = false;
        }
    };
    applyHeroQualityDesc(quality);
    quality.onChange = [&screen, applyHeroQualityDesc](SettingItem& self) {
        if (!screen.m_steamGridDbEnabled)
            return;
        screen.m_steamGridDbHeroQuality = std::clamp(self.intVal, 0, 3);
        applyHeroQualityDesc(self);
        if (screen.m_steamGridDbHeroQualityCb)
            screen.m_steamGridDbHeroQualityCb(screen.m_steamGridDbHeroQuality);
    };
    tab.items.push_back(std::move(quality));

    SettingItem blur;
    blur.type = ItemType::Slider;
    blur.label = i18n.tr("settings.steamgriddb.hero_blur", "Hero backdrop blur");
    blur.description = i18n.tr("settings.steamgriddb.hero_blur_desc",
        "Adjust Hero blur (hides low quality well).");
    blur.sliderSteps = 100;
    blur.floatVal = std::clamp(screen.m_steamGridDbHeroBlur, 0, 100) / 100.f;
    blur.anim01 = blur.floatVal;
    blur.indentLevel = 1;
    blur.peekBackground = screen.m_steamGridDbHeroBlurPreview;
    blur.enabled = screen.m_steamGridDbEnabled && screen.m_steamGridDbHeroQuality != 0;
    blur.onChange = [&screen](SettingItem& self) {
        if (!screen.m_steamGridDbEnabled)
            return;
        screen.m_steamGridDbHeroBlur = std::clamp(
            static_cast<int>(std::lround(self.floatVal * 100.f)), 0, 100);
        if (screen.m_steamGridDbHeroBlurCb)
            screen.m_steamGridDbHeroBlurCb(screen.m_steamGridDbHeroBlur);
    };
    tab.items.push_back(std::move(blur));

    SettingItem blurPreview;
    blurPreview.type = ItemType::Toggle;
    blurPreview.label = i18n.tr("settings.steamgriddb.hero_blur_preview",
                                "Preview Hero backdrop blur");
    blurPreview.description = i18n.tr(
        "settings.steamgriddb.hero_blur_preview_desc",
        "Peek HOME behind Settings while dragging the blur slider.");
    blurPreview.boolVal = screen.m_steamGridDbHeroBlurPreview;
    blurPreview.anim01 = blurPreview.boolVal ? 1.f : 0.f;
    blurPreview.indentLevel = 2;
    blurPreview.enabled = blur.enabled;
    blurPreview.onChange = [&screen](SettingItem& self) {
        screen.m_steamGridDbHeroBlurPreview = self.boolVal;
        if (screen.m_steamGridDbHeroBlurPreviewCb)
            screen.m_steamGridDbHeroBlurPreviewCb(self.boolVal);
        // Patch peek in place — rebuildCurrentTab() reloads every lazy Settings
        // tab and jumps focus/scroll back to the top.
        if (screen.m_tabIndex >= 0
            && screen.m_tabIndex < static_cast<int>(screen.m_tabs.size())) {
            for (auto& item : screen.m_tabs[static_cast<std::size_t>(screen.m_tabIndex)].items) {
                if (item.type == ItemType::Slider && item.indentLevel == 1)
                    item.peekBackground = self.boolVal;
            }
        }
    };
    tab.items.push_back(std::move(blurPreview));

    SettingItem gridMask;
    gridMask.type = ItemType::Slider;
    gridMask.label = i18n.tr("settings.steamgriddb.hero_grid_mask",
                             "网格视图头图主题遮罩");
    gridMask.description = i18n.tr("settings.steamgriddb.hero_grid_mask_desc",
        "网格视图下头图上主题颜色遮罩的不透明度（0% 无遮罩，100% 完全遮罩）。");
    gridMask.sliderSteps = 100;
    gridMask.floatVal = std::clamp(screen.m_steamGridDbHeroGridMask, 0, 100) / 100.f;
    gridMask.anim01 = gridMask.floatVal;
    gridMask.indentLevel = 1;
    gridMask.peekBackground = screen.m_steamGridDbHeroBlurPreview;
    gridMask.enabled = screen.m_steamGridDbEnabled && screen.m_steamGridDbHeroQuality != 0;
    gridMask.onChange = [&screen](SettingItem& self) {
        if (!screen.m_steamGridDbEnabled)
            return;
        screen.m_steamGridDbHeroGridMask = std::clamp(
            static_cast<int>(std::lround(self.floatVal * 100.f)), 0, 100);
        if (screen.m_steamGridDbHeroGridMaskCb)
            screen.m_steamGridDbHeroGridMaskCb(screen.m_steamGridDbHeroGridMask);
    };
    tab.items.push_back(std::move(gridMask));

    std::vector<std::string> effectOptions = {
        i18n.tr("settings.steamgriddb.hero_switch_fade", "淡入淡出"),
        i18n.tr("settings.steamgriddb.hero_switch_zoom", "缩放淡入"),
        i18n.tr("settings.steamgriddb.hero_switch_instant", "直接切换"),
        i18n.tr("settings.steamgriddb.hero_switch_slide_left", "向左滑动"),
        i18n.tr("settings.steamgriddb.hero_switch_slide_up", "向上滑动"),
        i18n.tr("settings.steamgriddb.hero_switch_slide_right", "向右滑动"),
        i18n.tr("settings.steamgriddb.hero_switch_slide_down", "向下滑动"),
        i18n.tr("settings.steamgriddb.hero_switch_follow", "跟随光标平移"),
        i18n.tr("settings.steamgriddb.hero_switch_zoom_small", "缩小淡入"),
        i18n.tr("settings.steamgriddb.hero_switch_elastic", "弹性缩放")
    };

    SettingItem switchEffect;
    switchEffect.type = ItemType::Selector;
    switchEffect.label = i18n.tr("settings.steamgriddb.hero_switch_effect",
                                 "光标移动切换动画");
    switchEffect.description = i18n.tr("settings.steamgriddb.hero_switch_effect_desc",
        "光标在不同游戏之间移动时，头图使用的切换动画。");
    switchEffect.options = effectOptions;
    switchEffect.intVal = std::clamp(screen.m_steamGridDbHeroSwitchEffect, 0, 9);
    switchEffect.indentLevel = 1;
    switchEffect.enabled = screen.m_steamGridDbEnabled && screen.m_steamGridDbHeroQuality != 0;
    switchEffect.onChange = [&screen](SettingItem& self) {
        if (!screen.m_steamGridDbEnabled)
            return;
        screen.m_steamGridDbHeroSwitchEffect = std::clamp(self.intVal, 0, 9);
        if (screen.m_steamGridDbHeroSwitchEffectCb)
            screen.m_steamGridDbHeroSwitchEffectCb(screen.m_steamGridDbHeroSwitchEffect);
    };
    tab.items.push_back(std::move(switchEffect));

    SettingItem viewSwitchEffect;
    viewSwitchEffect.type = ItemType::Selector;
    viewSwitchEffect.label = i18n.tr("settings.steamgriddb.hero_view_effect",
                                     "视图切换动画（头图 / 宽幅头图）");
    viewSwitchEffect.description = i18n.tr("settings.steamgriddb.hero_view_effect_desc",
        "同一个游戏在头图与宽幅头图之间互相切换时使用的动画。");
    viewSwitchEffect.options = std::move(effectOptions);
    viewSwitchEffect.intVal = std::clamp(screen.m_steamGridDbHeroViewSwitchEffect, 0, 9);
    viewSwitchEffect.indentLevel = 1;
    viewSwitchEffect.enabled = screen.m_steamGridDbEnabled && screen.m_steamGridDbHeroQuality != 0;
    viewSwitchEffect.onChange = [&screen](SettingItem& self) {
        if (!screen.m_steamGridDbEnabled)
            return;
        screen.m_steamGridDbHeroViewSwitchEffect = std::clamp(self.intVal, 0, 9);
        if (screen.m_steamGridDbHeroViewSwitchEffectCb)
            screen.m_steamGridDbHeroViewSwitchEffectCb(screen.m_steamGridDbHeroViewSwitchEffect);
    };
    tab.items.push_back(std::move(viewSwitchEffect));

    SettingItem apiKey;
    apiKey.type = ItemType::Action;
    apiKey.label = i18n.tr("settings.steamgriddb.api_key", "API key");
    apiKey.buttonLabel = i18n.tr("button.configure", "Configure");
    apiKey.description = screen.m_steamGridDbHasApiKey
        ? i18n.tr("settings.steamgriddb.api_key_set", "Configured (hidden)")
        : i18n.tr("settings.steamgriddb.api_key_missing", "Not configured");
    apiKey.onChange = [&screen](SettingItem&) {
        if (screen.m_steamGridDbApiKeyCb) screen.m_steamGridDbApiKeyCb();
    };
    tab.items.push_back(std::move(apiKey));

    SettingItem scanSection;
    scanSection.type = ItemType::Section;
    scanSection.label = i18n.tr("settings.steamgriddb.scan_section", "Missing art scan");
    tab.items.push_back(std::move(scanSection));

    SettingItem scan;
    scan.type = ItemType::Action;
    scan.label = i18n.tr("settings.steamgriddb.scan", "Search artwork for missing assets");
    scan.buttonLabel = i18n.tr("button.search", "Search");
    scan.description = i18n.tr("settings.steamgriddb.scan_desc",
        "Choose kinds below, then search.");
    scan.onChange = [&screen](SettingItem&) {
        if (screen.m_steamGridDbRunning) {
            screen.requestToast(nxui::I18n::instance().tr(
                "settings.steamgriddb.already_running", "A scan is already running."));
            return;
        }
        if (!screen.m_steamGridDbHasApiKey) {
            screen.requestToast(nxui::I18n::instance().tr(
                "settings.steamgriddb.need_key", "Configure an API key first."));
            return;
        }
        const bool any = screen.m_steamGridDbScanHeroes
            || screen.m_steamGridDbScanLogos
            || screen.m_steamGridDbScanPosters
            || screen.m_steamGridDbScanGridWide;
        if (!any) {
            screen.requestToast(nxui::I18n::instance().tr(
                "settings.steamgriddb.scan_none", "Enable at least one artwork kind."));
            return;
        }
        if (screen.m_steamGridDbScrapeCb) screen.m_steamGridDbScrapeCb();
    };
    tab.items.push_back(std::move(scan));

    auto notifyScanKinds = [&screen]() {
        if (screen.m_steamGridDbScanKindsCb) {
            screen.m_steamGridDbScanKindsCb(screen.m_steamGridDbScanHeroes,
                                           screen.m_steamGridDbScanLogos,
                                           screen.m_steamGridDbScanPosters,
                                           screen.m_steamGridDbScanGridWide);
        }
    };

    auto addScanToggle = [&](const char* labelKey, const char* label,
                             const char* descKey, const char* desc,
                             bool& flag) {
        SettingItem item;
        item.type = ItemType::Toggle;
        item.label = i18n.tr(labelKey, label);
        item.description = i18n.tr(descKey, desc);
        item.boolVal = flag;
        item.anim01 = item.boolVal ? 1.f : 0.f;
        item.indentLevel = 1;
        item.onChange = [&flag, notifyScanKinds](SettingItem& self) {
            flag = self.boolVal;
            notifyScanKinds();
        };
        tab.items.push_back(std::move(item));
    };

    addScanToggle("settings.steamgriddb.scan_heroes", "Heroes",
                  "settings.steamgriddb.scan_heroes_desc",
                  "Fullscreen backdrops (skipped when Hero quality is Off).",
                  screen.m_steamGridDbScanHeroes);
    addScanToggle("settings.steamgriddb.scan_logos", "Logos",
                  "settings.steamgriddb.scan_logos_desc",
                  "Transparent logos for single-row view.",
                  screen.m_steamGridDbScanLogos);
    addScanToggle("settings.steamgriddb.scan_posters", "Posters",
                  "settings.steamgriddb.scan_posters_desc",
                  "Tall covers for tiles.",
                  screen.m_steamGridDbScanPosters);
    addScanToggle("settings.steamgriddb.scan_gridwide", "Wide posters",
                  "settings.steamgriddb.scan_gridwide_desc",
                  "Landscape grids for wide tiles.",
                  screen.m_steamGridDbScanGridWide);

    SettingItem storageSection;
    storageSection.type = ItemType::Section;
    storageSection.label = i18n.tr("settings.steamgriddb.storage_section", "Artwork storage");
    tab.items.push_back(std::move(storageSection));

    SettingItem clearCaches;
    clearCaches.type = ItemType::Action;
    clearCaches.label = i18n.tr("settings.steamgriddb.clear_decode_caches",
                                "Rebuild image caches");
    clearCaches.buttonLabel = i18n.tr("button.clear", "Clear");
    clearCaches.description = i18n.tr("settings.steamgriddb.clear_decode_caches_desc",
        "Refresh cached previews; downloaded artwork is kept.");
    clearCaches.onChange = [&screen](SettingItem&) {
        if (screen.m_steamGridDbClearDecodeCachesCb)
            screen.m_steamGridDbClearDecodeCachesCb();
    };
    tab.items.push_back(std::move(clearCaches));

    SettingItem clearUnused;
    clearUnused.type = ItemType::Action;
    clearUnused.label = i18n.tr("settings.steamgriddb.clear_unused",
                                "Remove unused artwork");
    clearUnused.buttonLabel = i18n.tr("button.remove", "Remove");
    clearUnused.description = i18n.tr("settings.steamgriddb.clear_unused_desc",
        "Delete SteamGridDB folders for titles not in your library.");
    clearUnused.destructive = true;
    clearUnused.onChange = [&screen](SettingItem&) {
        if (screen.m_steamGridDbClearUnusedCb)
            screen.m_steamGridDbClearUnusedCb();
    };
    tab.items.push_back(std::move(clearUnused));

    SettingItem clearAll;
    clearAll.type = ItemType::Action;
    clearAll.label = i18n.tr("settings.steamgriddb.clear_all", "Clear all artwork");
    clearAll.buttonLabel = i18n.tr("button.clear", "Clear");
    clearAll.description = i18n.tr("settings.steamgriddb.clear_all_desc",
        "Delete every downloaded SteamGridDB title folder.");
    clearAll.destructive = true;
    clearAll.onChange = [&screen](SettingItem&) {
        if (screen.m_steamGridDbClearAllCb)
            screen.m_steamGridDbClearAllCb();
    };
    tab.items.push_back(std::move(clearAll));

    tab.onUpdate = [](SettingsScreen::Tab& current, TabbedOverlayScreen& base) {
        auto& owner = static_cast<SettingsScreen&>(base);
        // 0 section, 1 master, 2-8 view/quality/blur, 9 API key, then scan/storage.
        if (current.items.size() < 20) return;

        for (int i = 2; i <= 8; ++i) {
            current.items[static_cast<std::size_t>(i)].enabled = owner.m_steamGridDbEnabled;
            current.items[static_cast<std::size_t>(i)].indentLevel = 1;
        }
        current.items[8].enabled = owner.m_steamGridDbEnabled
            && owner.m_steamGridDbHeroQuality != 0;

        auto& key = current.items[9];
        key.description = owner.m_steamGridDbHasApiKey
            ? nxui::I18n::instance().tr("settings.steamgriddb.api_key_set", "Configured (hidden)")
            : nxui::I18n::instance().tr("settings.steamgriddb.api_key_missing", "Not configured");

        // Scan heroes (after Search action) follows Hero quality Off.
        // 10=scan section, 11=Search, 12=Heroes, …
        current.items[12].enabled = owner.m_steamGridDbHeroQuality != 0;
        (void)base;
    };

    return tab;
}
