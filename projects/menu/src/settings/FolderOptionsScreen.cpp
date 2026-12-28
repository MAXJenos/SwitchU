#include "FolderOptionsScreen.hpp"
#include "widgets/FolderPalette.hpp"
#include "widgets/FolderStyleDraw.hpp"
#include "core/FolderStore.hpp"
#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>
#include <algorithm>
#include <cmath>

namespace {

std::string ellipsize(nxui::Font* font, std::string text, float maxWidth) {
    if (!font || font->measure(text).x <= maxWidth)
        return text;
    while (!text.empty()) {
        text.pop_back();
        if (font->measure(text + "...").x <= maxWidth)
            return text + "...";
    }
    return "...";
}

} // namespace

FolderOptionsScreen::FolderOptionsScreen()
    : TabbedOverlayScreen(ScreenMode::FolderOptions) {
    constexpr float width = 920.f;
    setRect({(1280.f - width) * 0.5f, 32.f, width, 656.f});
}

void FolderOptionsScreen::setFolder(const FolderInfo& info) {
    m_folder = info;
    m_folder.colorIndex = std::clamp(m_folder.colorIndex, 0,
                                    switchu::folders::kFolderColorMaxIndex);
    m_folder.colorHue = std::clamp(m_folder.colorHue, -1, 360);
    m_folder.colorSat = std::clamp(m_folder.colorSat, 0, 100);
    m_folder.colorLight = std::clamp(m_folder.colorLight, 0, 100);
    if (m_folder.colorHue < 0)
        switchu::folders::presetColorHsl(m_folder.colorIndex, m_folder.colorHue,
                                         m_folder.colorSat, m_folder.colorLight);
    m_folder.sizeIndex = std::clamp(m_folder.sizeIndex, 0, 2);
    m_folder.tileSizeIndex = std::clamp(m_folder.tileSizeIndex, 0,
                                        steamgriddb::slots::kGameTileSizeCount - 1);
    m_folder.styleIndex = switchu::folders::normalizeFolderStyle(m_folder.styleIndex);
    m_folder.defaultViewIndex = std::clamp(m_folder.defaultViewIndex, 0, 2);
    m_tabs.clear();
    m_cachedTabContentWidgets.clear();
    warmup();
}

void FolderOptionsScreen::rebuildTabsPreservingFocus() {
    const int tab = m_tabIndex;
    const int content = m_contentIdx;
    const FocusArea area = m_focusArea;
    buildTabs();
    if (tab >= 0 && tab < (int)m_tabs.size())
        m_tabIndex = tab;
    ensureTabLoaded(m_tabIndex);
    rebuildContentItems();
    const int focusables = focusableCount();
    m_contentIdx = focusables > 0 ? std::clamp(content, 0, focusables - 1) : 0;
    m_focusArea = area;
}

void FolderOptionsScreen::buildTabs() {
    auto& i18n = nxui::I18n::instance();
    m_tabs.clear();

    Tab management;
    management.name = i18n.tr("folder.management", "Management");
    management.glyph = TabGlyph::System;

    SettingItem open;
    open.label = i18n.tr("folder.open_title", "Open folder");
    open.buttonLabel = i18n.tr("button.open", "Open");
    open.type = ItemType::Action;
    open.onChange = [this](SettingItem&) { if (m_openCb) m_openCb(); };
    management.items.push_back(std::move(open));

    SettingItem rename;
    rename.label = i18n.tr("folder.rename_title", "Folder name");
    rename.buttonLabel = i18n.tr("button.rename", "Rename");
    rename.type = ItemType::Action;
    rename.onChange = [this](SettingItem&) { if (m_renameCb) m_renameCb(); };
    management.items.push_back(std::move(rename));

    SettingItem danger;
    danger.type = ItemType::Section;
    danger.label = i18n.tr("folder.danger_zone", "Remove");
    management.items.push_back(std::move(danger));

    SettingItem erase;
    erase.label = i18n.tr("folder.delete", "Delete folder");
    erase.buttonLabel = i18n.tr("button.delete", "Delete");
    erase.description = i18n.tr("folder.delete_desc", "Games inside will return to HOME.");
    erase.type = ItemType::Action;
    erase.destructive = true;
    erase.onChange = [this](SettingItem&) { if (m_deleteCb) m_deleteCb(); };
    management.items.push_back(std::move(erase));
    m_tabs.push_back(std::move(management));

    Tab appearance;
    appearance.name = i18n.tr("folder.appearance", "Appearance");
    appearance.glyph = TabGlyph::Themes;

    SettingItem defaultView;
    defaultView.label = i18n.tr("folder.default_view", "Default folder view");
    defaultView.description = i18n.tr(
        "folder.default_view_desc",
        "Layout used when this folder is opened.");
    defaultView.type = ItemType::Selector;
    defaultView.compactRow = true;
    defaultView.options = {
        i18n.tr("folder.default_view_auto", "Auto"),
        i18n.tr("folder.default_view_grid", "Grid"),
        i18n.tr("folder.default_view_line", "Single-row"),
    };
    defaultView.intVal = m_folder.defaultViewIndex;
    defaultView.onChange = [this](SettingItem& self) {
        m_folder.defaultViewIndex = std::clamp(self.intVal, 0, 2);
        if (m_defaultViewCb) m_defaultViewCb(m_folder.defaultViewIndex);
    };
    appearance.items.push_back(std::move(defaultView));

    SettingItem size;
    size.label = i18n.tr("folder.size", "Folder size");
    size.description = i18n.tr(
        "folder.size_desc", "Changes the size and number of icons.");
    size.type = ItemType::Selector;
    size.compactRow = true;
    size.options = {
        i18n.tr("folder.size_small", "Small"),
        i18n.tr("folder.size_medium", "Medium"),
        i18n.tr("folder.size_large", "Large"),
    };
    size.intVal = m_folder.sizeIndex;
    size.onChange = [this](SettingItem& self) {
        m_folder.sizeIndex = std::clamp(self.intVal, 0, 2);
        if (m_sizeCb) m_sizeCb(m_folder.sizeIndex);
    };
    appearance.items.push_back(std::move(size));

    SettingItem style;
    style.label = i18n.tr("folder.style", "Folder style");
    style.description = i18n.tr(
        "folder.style_desc",
        "Change this folder's card look and feel.");
    style.type = ItemType::Selector;
    style.compactRow = true;
    style.options = {
        i18n.tr("folder.style_none", "None"),
        i18n.tr("folder.style_classic", "Classic"),
        i18n.tr("folder.style_simple", "Simple"),
        i18n.tr("folder.style_minimal", "Minimal"),
        i18n.tr("folder.style_ring", "Ring"),
        i18n.tr("folder.style_manila", "Manila"),
        i18n.tr("folder.style_label", "Label"),
        i18n.tr("folder.style_stack", "Stack"),
        i18n.tr("folder.style_spine", "Spine"),
    };
    style.intVal = switchu::folders::folderStyleToUiIndex(m_folder.styleIndex);
    style.cycleOnLeftRight = true;
    style.previewDropdownHover = true;
    auto applyStyleIndex = [this](SettingItem& self) {
        m_folder.styleIndex = switchu::folders::normalizeFolderStyle(
            switchu::folders::folderStyleFromUiIndex(self.intVal));
    };
    style.onPreview = [this, applyStyleIndex](SettingItem& self) {
        applyStyleIndex(self);
        if (m_stylePreviewCb) m_stylePreviewCb(m_folder.styleIndex);
        else if (m_styleCb) m_styleCb(m_folder.styleIndex);
    };
    style.onChange = [this, applyStyleIndex](SettingItem& self) {
        applyStyleIndex(self);
        if (m_styleCb) m_styleCb(m_folder.styleIndex);
    };
    appearance.items.push_back(std::move(style));

    SettingItem cover;
    cover.label = i18n.tr("folder.show_cover", "Show cover");
    cover.description = i18n.tr(
        "folder.show_cover_desc",
        "Show first apps icon on folders.");
    cover.type = ItemType::Toggle;
    cover.compactRow = true;
    cover.boolVal = m_folder.showCover;
    cover.anim01 = cover.boolVal ? 1.f : 0.f;
    cover.onChange = [this](SettingItem& self) {
        m_folder.showCover = self.boolVal;
        if (m_coverCb) m_coverCb(m_folder.showCover);
    };
    appearance.items.push_back(std::move(cover));

    SettingItem colorSection;
    colorSection.type = ItemType::Section;
    colorSection.label = i18n.tr("folder.color", "Folder color");
    appearance.items.push_back(std::move(colorSection));

    auto syncSpecialChoices = [this]() {
        if (m_tabIndex < 0 || m_tabIndex >= (int)m_tabs.size())
            return;
        for (auto& row : m_tabs[(size_t)m_tabIndex].items) {
            if (row.type == ItemType::Choice && row.choiceGroup == "folder_color_special") {
                const bool selected = row.intVal == m_folder.colorIndex;
                row.boolVal = selected;
                row.anim01 = selected ? 1.f : 0.f;
            }
        }
    };
    auto applyHslColor = [this, syncSpecialChoices](int hue, int sat, int light) {
        if (m_folder.colorIndex == switchu::folders::kFolderColorTransparent
            || m_folder.colorIndex == switchu::folders::kFolderColorFrosted) {
            m_folder.colorIndex = 0;
            syncSpecialChoices();
        }
        m_folder.colorHue = std::clamp(hue, 0, 360);
        m_folder.colorSat = std::clamp(sat, 0, 100);
        m_folder.colorLight = std::clamp(light, 0, 100);
        if (m_colorCb)
            m_colorCb(m_folder.colorIndex, m_folder.colorHue,
                      m_folder.colorSat, m_folder.colorLight);
    };

    struct SpecialChoice {
        const char* key;
        const char* fallback;
        int index;
    };
    static constexpr SpecialChoice kSpecials[] = {
        {"folder.color_transparent", "Transparent", switchu::folders::kFolderColorTransparent},
        {"folder.color_frosted", "Frosted glass", switchu::folders::kFolderColorFrosted},
    };
    for (const auto& sc : kSpecials) {
        SettingItem choice;
        choice.type = ItemType::Choice;
        choice.choiceGroup = "folder_color_special";
        choice.gridColumns = 2;
        choice.compactRow = true;
        choice.showPreviewColor = true;
        choice.previewColor = switchu::folders::colorForIndex(sc.index);
        choice.label = i18n.tr(sc.key, sc.fallback);
        choice.intVal = sc.index;
        choice.boolVal = (m_folder.colorIndex == sc.index);
        choice.anim01 = choice.boolVal ? 1.f : 0.f;
        choice.onChange = [this](SettingItem& self) {
            m_folder.colorIndex = std::clamp(
                self.intVal, 0, switchu::folders::kFolderColorMaxIndex);
            if (m_colorCb)
                m_colorCb(m_folder.colorIndex, m_folder.colorHue,
                          m_folder.colorSat, m_folder.colorLight);
        };
        appearance.items.push_back(std::move(choice));
    }

    {
        SettingItem hueItem;
        hueItem.label = i18n.tr("folder.color_hue", "Hue");
        hueItem.description = i18n.tr("folder.color_hue_desc", "Hue angle 0°–360°.");
        hueItem.type = ItemType::Slider;
        hueItem.sliderSteps = 360;
        const int hue = std::clamp(m_folder.colorHue, 0, 360);
        hueItem.floatVal = static_cast<float>(hue) / 360.f;
        hueItem.anim01 = hueItem.floatVal;
        hueItem.infoText = std::to_string(hue) + "°";
        hueItem.onChange = [this, applyHslColor](SettingItem& self) {
            const int h = std::clamp(
                static_cast<int>(std::lround(self.floatVal * 360.f)), 0, 360);
            self.infoText = std::to_string(h) + "°";
            applyHslColor(h, m_folder.colorSat, m_folder.colorLight);
        };
        appearance.items.push_back(std::move(hueItem));
    }
    {
        SettingItem satItem;
        satItem.label = i18n.tr("folder.color_sat", "Saturation");
        satItem.description = i18n.tr("folder.color_sat_desc",
                                      "Color vividness 0%–100%.");
        satItem.type = ItemType::Slider;
        satItem.sliderSteps = 100;
        const int sat = std::clamp(m_folder.colorSat, 0, 100);
        satItem.floatVal = static_cast<float>(sat) / 100.f;
        satItem.anim01 = satItem.floatVal;
        satItem.infoText = std::to_string(sat) + "%";
        satItem.onChange = [this, applyHslColor](SettingItem& self) {
            const int s = std::clamp(
                static_cast<int>(std::lround(self.floatVal * 100.f)), 0, 100);
            self.infoText = std::to_string(s) + "%";
            applyHslColor(m_folder.colorHue, s, m_folder.colorLight);
        };
        appearance.items.push_back(std::move(satItem));
    }
    {
        SettingItem lightItem;
        lightItem.label = i18n.tr("folder.color_light", "Lightness");
        lightItem.description = i18n.tr("folder.color_light_desc",
                                        "Color brightness 0%–100%.");
        lightItem.type = ItemType::Slider;
        lightItem.sliderSteps = 100;
        const int light = std::clamp(m_folder.colorLight, 0, 100);
        lightItem.floatVal = static_cast<float>(light) / 100.f;
        lightItem.anim01 = lightItem.floatVal;
        lightItem.infoText = std::to_string(light) + "%";
        lightItem.onChange = [this, applyHslColor](SettingItem& self) {
            const int l = std::clamp(
                static_cast<int>(std::lround(self.floatVal * 100.f)), 0, 100);
            self.infoText = std::to_string(l) + "%";
            applyHslColor(m_folder.colorHue, m_folder.colorSat, l);
        };
        appearance.items.push_back(std::move(lightItem));
    }
    m_tabs.push_back(std::move(appearance));

    Tab tile;
    tile.name = i18n.tr("folder.tile_size", "Tile Size");
    tile.glyph = TabGlyph::TileSize;
    settings::artwork::appendTileSizeItems(
        tile.items, m_folder.tileSizeIndex,
        [this](int index) {
            m_folder.tileSizeIndex = index;
            if (m_tileSizeCb) m_tileSizeCb(m_folder.tileSizeIndex);
        },
        m_tileSizePreview,
        [this](bool enabled) {
            m_tileSizePreview = enabled;
            if (m_tileSizePreviewCb)
                m_tileSizePreviewCb(enabled);
            rebuildTabsPreservingFocus();
        },
        m_gridColumns, m_gridRows);
    m_tabs.push_back(std::move(tile));

    Tab artwork;
    artwork.name = i18n.tr("game.artwork_tab", "Artwork");
    artwork.glyph = TabGlyph::SteamGridDb;
    {
        // Invoke member callbacks at click time — setFolder/buildTabs often runs
        // before showFolderContextMenu rebinds the callbacks, and capturing them
        // by value left rows dead or wired to the previous folder (search leak).
        settings::artwork::State state = m_folder.art;
        state.currentSizeIndex = std::clamp(m_folder.tileSizeIndex, 0,
                                            steamgriddb::slots::kGameTileSizeCount - 1);
        if (!state.systemIconThumb && m_folder.cover)
            state.systemIconThumb = m_folder.cover;
        settings::artwork::Callbacks callbacks;
        callbacks.select = [this](const ArtTarget& target) {
            if (m_selectArtworkCb) m_selectArtworkCb(target);
        };
        callbacks.adjust = [this](const ArtTarget& target) {
            if (m_adjustArtworkCb) m_adjustArtworkCb(target);
        };
        callbacks.clear = [this](const ArtTarget& target) {
            if (m_clearArtworkCb) m_clearArtworkCb(target);
        };
        callbacks.changed = [this]() {
            if (m_artworkChangedCb) m_artworkChangedCb();
        };
        settings::artwork::appendArtworkItems(artwork.items, state, callbacks);
    }

    SettingItem overrideHeroes;
    overrideHeroes.label = i18n.tr("folder.override_title_heroes", "Override Title Heroes");
    overrideHeroes.description = i18n.tr(
        "folder.override_title_heroes_desc",
        "Use folders hero for all folder items.");
    overrideHeroes.type = ItemType::Toggle;
    overrideHeroes.boolVal = m_folder.overrideTitleHeroes;
    overrideHeroes.anim01 = overrideHeroes.boolVal ? 1.f : 0.f;
    overrideHeroes.enabled = m_folder.art.hasHero;
    overrideHeroes.onChange = [this](SettingItem& self) {
        m_folder.overrideTitleHeroes = self.boolVal;
        if (m_overrideTitleHeroesCb) m_overrideTitleHeroesCb(m_folder.overrideTitleHeroes);
    };
    // Backdrop settings belong right after the Hero / Logo rows.
    {
        auto it = std::find_if(artwork.items.begin(), artwork.items.end(),
                               [](const SettingItem& item) {
            return item.type == ItemType::Section
                && item.label == nxui::I18n::instance().tr("game.artwork.tile_art", "Tile art");
        });
        artwork.items.insert(it, std::move(overrideHeroes));
    }
    m_tabs.push_back(std::move(artwork));
    m_cachedTabContentWidgets.clear();
    m_cachedTabContentWidgets.resize(m_tabs.size());
    rebuildTabBar();
    rebuildContentItems();
}

void FolderOptionsScreen::drawOverlayHeader(nxui::Renderer& ren,
                                             const nxui::Rect& panel,
                                             float opacity) {
    if (!m_theme || !m_font || !m_smallFont)
        return;

    const nxui::Rect shell{panel.x + 30.f, panel.y + 24.f, 92.f, 92.f};
    switchu::folders::FolderStyleDrawArgs preview;
    preview.renderer = &ren;
    preview.bounds = shell;
    preview.radius = 18.f;
    preview.scale = 1.f;
    preview.opacity = opacity;
    preview.styleIndex = m_folder.styleIndex;
    preview.accent = switchu::folders::resolveColor(
        m_folder.colorIndex, m_folder.colorHue, m_folder.colorSat, m_folder.colorLight);
    preview.colorIndex = m_folder.colorIndex;
    preview.themeMode = m_theme->mode;
    preview.drawName = false;
    preview.showCover = m_folder.showCover;
    preview.cover = (m_folder.cover && m_folder.cover->valid()) ? m_folder.cover : nullptr;
    preview.schematicPlaceholder = preview.cover == nullptr;
    if (m_folder.colorIndex == switchu::folders::kFolderColorFrosted) {
        // Preview the frosted colour as transparent + blurred backdrop.
        if (ren.gpu().offscreenReady()) {
            ren.captureBlurredBackdrop(2.4f, 3);
            ren.drawOffscreenRounded(0, preview.bounds, preview.radius,
                                     nxui::Color::white().withAlpha(opacity));
            ren.drawRoundedRect(preview.bounds,
                                nxui::Color(0.84f, 0.92f, 1.f, 0.10f * opacity),
                                preview.radius);
        } else {
            ren.drawRoundedRect(preview.bounds,
                                nxui::Color(0.84f, 0.92f, 1.f, 0.24f * opacity),
                                preview.radius);
        }
    }
    switchu::folders::drawFolderStyle(preview);

    const float textX = shell.right() + 24.f;
    const float textW = std::max(0.f, panel.right() - 30.f - textX);
    ren.drawText(ellipsize(m_font, m_folder.name, textW),
                 {textX, panel.y + 38.f}, m_font,
                 m_theme->textPrimary.withAlpha(opacity), 1.f);
    const std::string count = std::to_string(m_folder.itemCount) + " " +
        nxui::I18n::instance().tr("folder.items", "items");
    ren.drawText(count, {textX, panel.y + 82.f}, m_smallFont,
                 m_theme->textSecondary.withAlpha(opacity), 0.82f);
}
