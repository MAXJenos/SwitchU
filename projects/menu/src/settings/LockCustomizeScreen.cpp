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
        e.color = std::clamp(e.color, 0, 9);
    };
    clampElem(m_state.clock);
    clampElem(m_state.date);
    clampElem(m_state.battery);
    clampElem(m_state.hint);
    m_tabs.clear();
    m_cachedTabContentWidgets.clear();
}

void LockCustomizeScreen::buildTabs() {
    auto& i18n = nxui::I18n::instance();
    m_tabs.clear();

    const std::vector<std::string> colors = {
        i18n.tr("lock.customize.color_theme", "跟随主题"),
        i18n.tr("lock.customize.color_white", "白色"),
        i18n.tr("lock.customize.color_black", "黑色"),
        i18n.tr("lock.customize.color_warm", "暖白"),
        i18n.tr("lock.customize.color_yellow", "明黄"),
        i18n.tr("lock.customize.color_blue", "天蓝"),
        i18n.tr("lock.customize.color_pink", "粉红"),
        i18n.tr("lock.customize.color_green", "草绿"),
        i18n.tr("lock.customize.color_red", "红色"),
        i18n.tr("lock.customize.color_purple", "淡紫"),
    };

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
            const int shown = el.x >= 0 ? el.x : defaultX[t];
            it.floatVal = std::clamp(shown, 0, 100) / 100.f;
            it.anim01 = it.floatVal;
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.x = std::clamp(
                    static_cast<int>(std::lround(self.floatVal * 100.f)), 0, 100);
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
            const int shown = el.y >= 0 ? el.y : defaultY[t];
            it.floatVal = std::clamp(shown, 0, 100) / 100.f;
            it.anim01 = it.floatVal;
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.y = std::clamp(
                    static_cast<int>(std::lround(self.floatVal * 100.f)), 0, 100);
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
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.scale = std::clamp(static_cast<int>(std::lround(
                    50.f + self.floatVal * 150.f)), 50, 200);
                notifyChanged();
            };
            tab.items.push_back(std::move(it));
        }
        {
            SettingItem it;
            it.label = i18n.tr("lock.customize.color", "颜色");
            it.type = ItemType::Selector;
            it.options = colors;
            it.intVal = std::clamp(el.color, 0, 9);
            it.onChange = [this, t](SettingItem& self) {
                ElementState& e = (t == 0) ? m_state.clock
                    : (t == 1) ? m_state.date
                    : (t == 2) ? m_state.battery : m_state.hint;
                e.color = std::clamp(self.intVal, 0, 9);
                notifyChanged();
            };
            tab.items.push_back(std::move(it));
        }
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
