#include "LockCustomizeScreen.hpp"

#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>

#include <algorithm>
#include <cmath>

LockCustomizeScreen::LockCustomizeScreen()
    : TabbedOverlayScreen(ScreenMode::FolderOptions) {
    constexpr float width = 900.f;
    setRect({(1280.f - width) * 0.5f, 40.f, width, 640.f});
}

void LockCustomizeScreen::configure(const State& state) {
    m_state = state;
    auto clampElem = [](ElementState& e) {
        e.x = std::clamp(e.x, -1, 100);
        e.y = std::clamp(e.y, -1, 100);
        e.scale = std::clamp(e.scale, 50, 200);
        e.hue = std::clamp(e.hue, 0, 360);
        e.sat = std::clamp(e.sat, 0, 100);
        e.light = std::clamp(e.light, 0, 100);
    };
    clampElem(m_state.clock);
    clampElem(m_state.date);
    clampElem(m_state.battery);
    clampElem(m_state.hint);
    m_tabs.clear();
    m_cachedTabContentWidgets.clear();
}

void LockCustomizeScreen::refreshState(const State& state) {
    const int keepTab = m_tabIndex;
    const int keepContent = m_contentIdx;
    m_state = state;
    auto clampElem = [](ElementState& e) {
        e.x = std::clamp(e.x, -1, 100);
        e.y = std::clamp(e.y, -1, 100);
        e.scale = std::clamp(e.scale, 50, 200);
        e.hue = std::clamp(e.hue, 0, 360);
        e.sat = std::clamp(e.sat, 0, 100);
        e.light = std::clamp(e.light, 0, 100);
    };
    clampElem(m_state.clock); clampElem(m_state.date);
    clampElem(m_state.battery); clampElem(m_state.hint);
    buildTabs();
    m_tabIndex = std::clamp(keepTab, 0, std::max(0, static_cast<int>(m_tabs.size()) - 1));
    m_contentIdx = std::max(0, keepContent);
    clampContentIdx();
    rebuildTabBar();
    rebuildContentItems();
}

void LockCustomizeScreen::buildTabs() {
    auto& i18n = nxui::I18n::instance();
    m_tabs.clear();

    const char* tabKeys[4] = {
        "lock.customize.tab_clock", "lock.customize.tab_date",
        "lock.customize.tab_battery", "lock.customize.tab_hint",
    };
    const char* tabFb[4] = { "时钟", "日期", "电池", "按键提示" };
    const int defaultX[4] = { 50, 50, 91, 50 };
    const int defaultY[4] = { 25, 13, 8, 50 };

    for (int t = 0; t < 4; ++t) {
        Tab tab;
        tab.name = i18n.tr(tabKeys[t], tabFb[t]);
        ElementState& el = (t == 0) ? m_state.clock
            : (t == 1) ? m_state.date
            : (t == 2) ? m_state.battery : m_state.hint;

        {
            SettingItem it;
            it.label = i18n.tr("lock.customize.preview", "预览锁屏");
            it.description = i18n.tr("lock.customize.preview_desc",
                                     "全屏预览当前锁屏元素效果，按 A / B 返回。");
            it.type = ItemType::Action;
            it.buttonLabel = i18n.tr("lock.customize.preview_btn", "预览");
            it.onChange = [this](SettingItem&) {
                if (m_previewCb) m_previewCb();
            };
            tab.items.push_back(std::move(it));
        }
        {
            SettingItem it;
            it.label = i18n.tr("lock.customize.visible", "显示");
            it.description = i18n.tr("lock.customize.visible_desc",
                                     "关闭后锁屏不显示此元素。");
            it.type = ItemType::Toggle;
            it.boolVal = el.visible;
            it.anim01 = el.visible ? 1.f : 0.f;
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.visible = self.boolVal;
                notifyChanged();
            };
            tab.items.push_back(std::move(it));
        }
        {
            SettingItem it;
            it.label = i18n.tr("lock.customize.pos_x", "水平位置");
            it.description = i18n.tr("lock.customize.pos_desc",
                                     "屏幕宽度百分比（50% 居中）。");
            it.type = ItemType::Slider;
            it.sliderSteps = 100;
            const int shown = std::clamp(el.x >= 0 ? el.x : defaultX[t], 0, 100);
            it.floatVal = shown / 100.f;
            it.anim01 = it.floatVal;
            it.infoText = std::to_string(shown) + "%";
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.x = std::clamp(
                    static_cast<int>(std::lround(self.floatVal * 100.f)), 0, 100);
                self.infoText = std::to_string(e.x) + "%";
                notifyChanged();
            };
            tab.items.push_back(std::move(it));
        }
        {
            SettingItem it;
            it.label = i18n.tr("lock.customize.pos_y", "垂直位置");
            it.description = i18n.tr("lock.customize.pos_desc",
                                     "屏幕高度百分比（50% 居中）。");
            it.type = ItemType::Slider;
            it.sliderSteps = 100;
            const int shown = std::clamp(el.y >= 0 ? el.y : defaultY[t], 0, 100);
            it.floatVal = shown / 100.f;
            it.anim01 = it.floatVal;
            it.infoText = std::to_string(shown) + "%";
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.y = std::clamp(
                    static_cast<int>(std::lround(self.floatVal * 100.f)), 0, 100);
                self.infoText = std::to_string(e.y) + "%";
                notifyChanged();
            };
            tab.items.push_back(std::move(it));
        }
        {
            SettingItem it;
            it.label = i18n.tr("lock.customize.size", "大小");
            it.description = i18n.tr("lock.customize.size_desc",
                                     "50%～200%。");
            it.type = ItemType::Slider;
            it.sliderSteps = 150;
            it.floatVal = std::clamp((el.scale - 50), 0, 150) / 150.f;
            it.anim01 = it.floatVal;
            it.infoText = std::to_string(std::clamp(el.scale, 50, 200)) + "%";
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.scale = std::clamp(static_cast<int>(std::lround(
                    50.f + self.floatVal * 150.f)), 50, 200);
                self.infoText = std::to_string(e.scale) + "%";
                notifyChanged();
            };
            tab.items.push_back(std::move(it));
        }
        {
            SettingItem it;
            it.label = i18n.tr("lock.customize.use_theme_color", "跟随主题颜色");
            it.description = i18n.tr("lock.customize.use_theme_color_desc",
                                     "关闭后使用下面的色相/饱和度/亮度自定义颜色。");
            it.type = ItemType::Toggle;
            it.boolVal = el.useThemeColor;
            it.anim01 = el.useThemeColor ? 1.f : 0.f;
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.useThemeColor = self.boolVal;
                notifyChanged();
            };
            tab.items.push_back(std::move(it));
        }
        auto colorSlider = [&](const char* labelKey, const char* labelFb,
                               const char* descKey, const char* descFb,
                               int ElementState::* member, int maxValue,
                               const char* suffix) {
            SettingItem it;
            it.label = i18n.tr(labelKey, labelFb);
            it.description = i18n.tr(descKey, descFb);
            it.type = ItemType::Slider;
            it.sliderSteps = maxValue;
            const int value = std::clamp(el.*member, 0, maxValue);
            it.floatVal = static_cast<float>(value) / static_cast<float>(maxValue);
            it.anim01 = it.floatVal;
            it.infoText = std::to_string(value) + suffix;
            it.onChange = [this, t, member, maxValue, suffix](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.*member = std::clamp(static_cast<int>(std::lround(
                    self.floatVal * static_cast<float>(maxValue))), 0, maxValue);
                self.infoText = std::to_string(e.*member) + suffix;
                notifyChanged();
            };
            tab.items.push_back(std::move(it));
        };
        colorSlider("lock.customize.hue", "色相",
                    "lock.customize.hue_desc", "0～360 度色相。", &ElementState::hue,
                    360, "°");
        colorSlider("lock.customize.sat", "饱和度",
                    "lock.customize.sat_desc", "颜色鲜艳程度。", &ElementState::sat,
                    100, "%");
        colorSlider("lock.customize.light", "亮度",
                    "lock.customize.light_desc", "颜色明暗程度。", &ElementState::light,
                    100, "%");
        m_tabs.push_back(std::move(tab));
    }
    m_cachedTabContentWidgets.clear();
    m_cachedTabContentWidgets.resize(m_tabs.size());
    rebuildTabBar();
    rebuildContentItems();
}

void LockCustomizeScreen::drawOverlayHeader(nxui::Renderer& ren,
                                            const nxui::Rect& panel,
                                            float opacity) {
    if (!m_theme || !m_font)
        return;
    auto& i18n = nxui::I18n::instance();
    const float textX = panel.x + 34.f;
    ren.drawText(i18n.tr("lock.customize.title", "锁屏元素自定义"),
                 {textX, panel.y + 34.f}, m_font,
                 m_theme->textPrimary.withAlpha(opacity), 1.f);
    if (m_smallFont) {
        ren.drawText(i18n.tr("lock.customize.subtitle",
                             "位置、大小、颜色与显示开关"),
                     {textX, panel.y + 78.f}, m_smallFont,
                     m_theme->textSecondary.withAlpha(opacity), 0.82f);
    }
}
