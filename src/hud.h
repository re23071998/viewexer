#pragma once

#include "image.h"

#include <cstdint>
#include <functional>
#include <string>

struct BuiRaster;

namespace viewexer {

struct HudCallbacks {
    std::function<void()> on_minimize;
    std::function<void()> on_toggle_maximize;
    std::function<void()> on_close;
    std::function<void()> on_prev_image;
    std::function<void()> on_next_image;
    std::function<void()> on_toggle_fullscreen;
    std::function<void(ChannelMode)> on_channel_change;
};

struct HudViewState {
    bool has_image = false;
    bool is_fullscreen = false;
    std::string filename;
    ChannelMode channel = ChannelMode::RGB;
};

class HudOverlay {
public:
    ~HudOverlay();

    bool init(HudCallbacks cb);
    void shutdown();

    void on_mouse_move(int x, int y, int win_w, int win_h, int mods);
    void on_mouse_leave();
    bool on_mouse_down(int x, int y, int win_w, int win_h, int mods);
    bool on_mouse_up(int x, int y, int win_w, int win_h, int mods);
    bool on_mouse_wheel(int x, int y, int win_w, int win_h, int delta, int mods);

    bool is_pointer_over_hud(int x, int y, int win_w, int win_h) const;
    bool has_visible_content(const HudViewState& state) const;

    bool render(int win_w, int win_h, const HudViewState& state);

    const uint32_t* pixels() const;
    int width() const { return width_; }
    int height() const { return height_; }

private:
    enum class TopBtn { None, Min, Max, Close };
    enum class BottomBtn {
        None,
        Prev,
        Next,
        ChRGB,
        ChR,
        ChG,
        ChB,
        ChA,
        Fullscreen,
    };

    struct RectI {
        int x = 0, y = 0, w = 0, h = 0;
        bool contains(int px, int py) const {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    struct BottomLayout {
        RectI bar;
        RectI prev_btn;
        RectI next_btn;
        RectI filename_area;
        RectI ch_group;
        RectI ch_btns[5]; // RGB, R, G, B, A
        RectI fs_btn;
    };

    TopBtn hit_test_top_buttons(int x, int y, int win_w) const;
    BottomLayout compute_bottom_layout(int win_w, int win_h) const;
    BottomBtn hit_test_bottom_buttons(int x, int y, int win_w, int win_h) const;

    void draw_top_buttons(int win_w);
    void draw_bottom_bar(int win_w, int win_h, const HudViewState& state);

    HudCallbacks cb_;
    BuiRaster* raster_ = nullptr;

    int width_ = 0;
    int height_ = 0;

    bool top_visible_ = false;
    TopBtn hovered_top_btn_ = TopBtn::None;
    bool bottom_visible_ = false;
    BottomBtn hovered_bottom_btn_ = BottomBtn::None;

    static constexpr int kBtnW = 40;
    static constexpr int kBtnH = 30;
    static constexpr int kTopTriggerH = 60;
    static constexpr int kBarH = 44;
    static constexpr int kBottomTriggerH = 64;
};

} // namespace viewexer
