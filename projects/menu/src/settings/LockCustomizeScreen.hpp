#pragma once

#include "TabbedOverlayScreen.hpp"

#include <functional>

// Lock screen element customization (clock / date / battery / key hint).
// Opened from Theme Shop -> Lock Screen as a focused overlay with 4 tabs.
class LockCustomizeScreen final : public TabbedOverlayScreen {
public:
    struct ElementState {
        bool visible = true;
        int x = -1;       // percent 0..100, -1 = automatic
        int y = -1;
        int scale = 100;  // percent 50..200
        bool useThemeColor = true;
        int hue = 0;      // 0..100 -> 0..360deg
        int sat = 0;      // 0..100%
        int light = 100;  // 0..100%
    };
    struct State {
        ElementState clock;
        ElementState date;
        ElementState battery;
        ElementState hint;
    };

    LockCustomizeScreen();

    void configure(const State& state);
    // Update state + rebuild controls while keeping the current tab.
    void refreshState(const State& state);
    int currentTabIndex() const { return m_tabIndex; }
    const State& state() const { return m_state; }
    void onChanged(std::function<void(const State&)> cb) {
        m_changedCb = std::move(cb);
    }
    void onPreview(std::function<void()> cb) { m_previewCb = std::move(cb); }

protected:
    void buildTabs() override;
    float overlayHeaderHeight() const override { return 118.f; }
    float overlayTabWidth() const override { return 240.f; }
    void drawOverlayHeader(nxui::Renderer& ren, const nxui::Rect& panel,
                           float opacity) override;

private:
    void notifyChanged() { if (m_changedCb) m_changedCb(m_state); }

    State m_state;
    std::function<void(const State&)> m_changedCb;
    std::function<void()> m_previewCb;
};
