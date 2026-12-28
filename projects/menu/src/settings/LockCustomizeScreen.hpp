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
        int color = 0;    // 0 theme, 1..9 presets
    };
    struct State {
        ElementState clock;
        ElementState date;
        ElementState battery;
        ElementState hint;
    };

    LockCustomizeScreen();

    void configure(const State& state);
    const State& state() const { return m_state; }
    void onChanged(std::function<void(const State&)> cb) {
        m_changedCb = std::move(cb);
    }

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
};
