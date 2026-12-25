#pragma once

#include "image.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct BuiRaster;
struct BKContext;
struct BKNode;

namespace viewexer {

struct HudCallbacks {
    std::function<void()> on_minimize;
    std::function<void()> on_toggle_maximize;
    std::function<void()> on_close;
    std::function<void(ChannelMode)> on_channel_change;
    std::function<void(float)> on_exposure_change;
    std::function<void()> on_fit;
    std::function<void()> on_actual_size;
    std::function<void()> on_request_redraw;
};

struct HudViewState {
    bool has_image = false;
    std::string filename;
    std::string format_name;
    int img_w = 0;
    int img_h = 0;
    size_t folder_index = 0;
    size_t folder_count = 0;
    float zoom = 1.0f;
    float exposure = 0.0f;
    ChannelMode channel = ChannelMode::RGB;
    std::string toast_text;
    float toast_alpha = 0.0f;

    bool show_stats = false;
    std::vector<std::string> stats_lines;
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

    static void host_request(void* data);
    static void host_emit(void* data, BKNode* node, int kind, void* ref, double a, double b);

    TopBtn hit_test_top_buttons(int x, int y, int win_w) const;
    void draw_top_buttons(int win_w);
    void draw_toast(const HudViewState& state);
    void draw_stats(const HudViewState& state);
    void draw_empty_prompt(int win_w, int win_h);
    void composite_osc(int win_w, int win_h);

    HudCallbacks cb_;

    BuiRaster* raster_ = nullptr;
    BuiRaster* osc_raster_ = nullptr;
    BKContext* bk_ctx_ = nullptr;

    BKNode* osc_root_ = nullptr;
    BKNode* lbl_info_ = nullptr;
    BKNode* btn_rgb_ = nullptr;
    BKNode* btn_r_ = nullptr;
    BKNode* btn_g_ = nullptr;
    BKNode* btn_b_ = nullptr;
    BKNode* btn_a_ = nullptr;
    BKNode* num_ev_ = nullptr;
    BKNode* btn_fit_ = nullptr;
    BKNode* btn_100_ = nullptr;

    int width_ = 0;
    int height_ = 0;

    bool top_visible_ = false;
    TopBtn hovered_top_btn_ = TopBtn::None;
    bool osc_visible_ = false;
    bool osc_dragging_ = false;
    bool dirty_ = true;
    bool updating_widgets_ = false;

    static constexpr int kBtnW = 40;
    static constexpr int kBtnH = 30;
    static constexpr int kTopTriggerH = 60;
    static constexpr int kOscH = 40;
    static constexpr int kOscTriggerH = 56;
};

} // namespace viewexer
