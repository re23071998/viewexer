#pragma once

#include "hud_canvas.h"
#include "image.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace viewexer {

struct HudCallbacks {
    std::function<void()> on_minimize;
    std::function<void()> on_toggle_maximize;
    std::function<void()> on_close;
    std::function<void()> on_open_file;
    std::function<void()> on_prev_image;
    std::function<void()> on_next_image;
    std::function<void()> on_toggle_follow_window;
    std::function<void()> on_fit_window;
    std::function<void()> on_toggle_fullscreen;
    std::function<void(ChannelMode)> on_channel_change;
    std::function<void()> on_ocio_toggle;
    std::function<void(const std::string&)> on_ocio_set_input;
    std::function<void(const std::string&)> on_ocio_set_display;
    std::function<void(const std::string&)> on_ocio_set_view;
};

struct HudMetaRow {
    std::string label;
    std::string value;
};

struct HudMetaSection {
    std::string title;
    std::vector<HudMetaRow> rows;
};

struct HudHistogram {
    bool valid = false;
    float r[256]{};
    float g[256]{};
    float b[256]{};
};

struct HudOcioState {
    bool available = false;
    bool enabled = false;
    std::string config_name;
    std::string input_space;
    std::string display;
    std::string view;
    std::vector<std::string> input_spaces;
    std::vector<std::string> displays;
    std::vector<std::string> views;
};

struct HudLayer {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    std::vector<uint32_t> pixels;
};

struct HudViewState {
    bool has_image = false;
    bool is_fullscreen = false;
    bool is_maximized = false;
    bool follow_image_size = false;
    std::string filename;
    std::string format_name;
    int bit_depth = 0;
    bool is_float = false;
    int img_width = 0;
    int img_height = 0;
    uint64_t file_size = 0;
    ChannelMode channel = ChannelMode::RGB;
    std::vector<HudMetaSection> info_sections;
    HudHistogram histogram;
    HudOcioState ocio;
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

    bool is_info_open() const { return info_open_; }
    void toggle_info() { info_open_ = !info_open_; }
    void set_info_open(bool open) { info_open_ = open; }

    bool is_histogram_open() const { return hist_open_; }
    void toggle_histogram() { hist_open_ = !hist_open_; }
    void set_histogram_open(bool open) { hist_open_ = open; }

    bool is_ocio_open() const { return ocio_open_; }
    void toggle_ocio() { ocio_open_ = !ocio_open_; ocio_dropdown_ = OcioDropdown::None; }
    void set_ocio_open(bool open) { ocio_open_ = open; if (!open) ocio_dropdown_ = OcioDropdown::None; }

    static constexpr int top_bar_height() { return kBtnH; }
    static constexpr int bottom_bar_height() { return kBarH; }
    bool is_bottom_bar_visible() const { return bottom_visible_; }

    void set_nav_availability(bool can_prev, bool can_next) {
        can_prev_ = can_prev;
        can_next_ = can_next;
        if (!can_prev_) {
            left_visible_ = false;
            if (hovered_side_btn_ == SideBtn::Prev) hovered_side_btn_ = SideBtn::None;
        }
        if (!can_next_) {
            right_visible_ = false;
            if (hovered_side_btn_ == SideBtn::Next) hovered_side_btn_ = SideBtn::None;
        }
    }

    int tooltip_wait_ms() const;
    bool update_tooltip_timer();

    bool render(int win_w, int win_h, const HudViewState& state);
    void release_unused_buffers();

    const std::vector<HudLayer>& layers() const { return layers_; }
    const uint32_t* pixels() const;
    int width() const { return width_; }
    int height() const { return height_; }

private:
    enum class TopBtn { None, Min, Max, Close };
    enum class SideBtn { None, Prev, Next };
    enum class BottomBtn {
        None,
        Filename,
        Ocio,
        Histogram,
        ChRGB,
        ChR,
        ChG,
        ChB,
        ChA,
        FollowWindow,
        FitWindow,
        Fullscreen,
    };
    enum class OcioDropdown { None, Input, Display, View };

    struct RectI {
        int x = 0, y = 0, w = 0, h = 0;
        bool contains(int px, int py) const {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    struct BottomLayout {
        RectI bar;
        RectI filename_area;
        RectI ocio_btn;
        RectI hist_btn;
        RectI ch_group;
        RectI ch_btns[5]; // RGB, R, G, B, A
        RectI follow_win_btn;
        RectI fit_win_btn;
        RectI fs_btn;
    };

    TopBtn hit_test_top_buttons(int x, int y, int win_w) const;
    RectI compute_side_button(SideBtn btn, int win_w, int win_h) const;
    SideBtn hit_test_side_buttons(int x, int y, int win_w, int win_h) const;
    BottomLayout compute_bottom_layout(int win_w, int win_h) const;
    BottomBtn hit_test_bottom_buttons(int x, int y, int win_w, int win_h) const;
    int current_tooltip_key() const;

    void draw_empty_prompt(int win_w, int win_h, const HudViewState& state);
    void draw_top_buttons(int win_w, const HudViewState& state);
    void draw_side_buttons(int win_w, int win_h);
    void draw_side_pill_rect(SideBtn id, bool is_next, const RectI& r);
    void draw_info_panel(int win_w, int win_h, const HudViewState& state);
    void draw_histogram_panel(int win_w, int win_h, const HudViewState& state);
    void draw_ocio_panel(int win_w, int win_h, const HudViewState& state);
    void draw_bottom_bar(int win_w, int win_h, const HudViewState& state);
    bool compute_tooltip_layout(int win_w, int win_h, const HudViewState& state,
                                const char*& out_text, int& out_tx, int& out_ty,
                                int& out_tw, int& out_th) const;
    void draw_tooltip(int win_w, int win_h, const HudViewState& state);

    HudCallbacks cb_;
    HudGraphicsContext gfx_;
    HudCanvas* raster_ = nullptr;
    std::unique_ptr<HudCanvas> strip_canvas_;
    std::unique_ptr<HudCanvas> full_canvas_;
    std::vector<HudLayer> layers_;

    int width_ = 0;
    int height_ = 0;

    bool top_visible_ = false;
    TopBtn hovered_top_btn_ = TopBtn::None;
    bool can_prev_ = false;
    bool can_next_ = false;
    bool left_visible_ = false;
    bool right_visible_ = false;
    SideBtn hovered_side_btn_ = SideBtn::None;
    bool bottom_visible_ = false;
    BottomBtn hovered_bottom_btn_ = BottomBtn::None;
    RectI filename_btn_rect_{};
    bool hovered_open_btn_ = false;
    RectI open_btn_rect_{};

    bool info_open_ = false;
    bool hovered_info_close_ = false;
    RectI info_panel_rect_{};
    RectI info_close_rect_{};
    int info_scroll_y_ = 0;
    int info_max_scroll_ = 0;

    bool hist_open_ = false;
    bool hovered_hist_close_ = false;
    RectI hist_panel_rect_{};
    RectI hist_close_rect_{};

    bool ocio_open_ = false;
    bool hovered_ocio_close_ = false;
    bool hovered_ocio_toggle_ = false;
    int hovered_ocio_row_ = -1;
    OcioDropdown ocio_dropdown_ = OcioDropdown::None;
    int ocio_list_scroll_ = 0;
    int ocio_list_max_scroll_ = 0;
    int hovered_ocio_item_ = -1;
    RectI ocio_panel_rect_{};
    RectI ocio_close_rect_{};
    RectI ocio_toggle_rect_{};
    RectI ocio_row_rects_[3]{};
    RectI ocio_list_rect_{};
    std::vector<std::string> ocio_list_items_;

    int tooltip_hover_key_ = 0;
    int tooltip_suppressed_key_ = 0;
    bool tooltip_visible_ = false;
    int tooltip_delay_ms_ = 600;
    std::chrono::steady_clock::time_point tooltip_hover_start_{};

    static constexpr int kBtnW = 40;
    static constexpr int kBtnH = 30;
    static constexpr int kTopTriggerH = 60;
    static constexpr int kSideBtnW = 36;
    static constexpr int kSideBtnH = 56;
    static constexpr int kSideMargin = 16;
    static constexpr int kSideTriggerW = 96;
    static constexpr int kBarH = 44;
    static constexpr int kBottomTriggerH = 64;
    static constexpr int kInfoPanelW = 312;
    static constexpr int kHistPanelW = 280;
    static constexpr int kInfoPanelMargin = 12;
    static constexpr int kOcioItemH = 24;
    static constexpr int kOcioListPadY = 4;
};

} // namespace viewexer
