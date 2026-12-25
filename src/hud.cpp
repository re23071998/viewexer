#include "hud.h"

#include <BUI_kit.h>
#include <GPU_raster.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace viewexer {

HudOverlay::~HudOverlay() {
    shutdown();
}

void HudOverlay::host_request(void* data) {
    auto* self = static_cast<HudOverlay*>(data);
    self->dirty_ = true;
    if (self->cb_.on_request_redraw) self->cb_.on_request_redraw();
}

void HudOverlay::host_emit(void* data, BKNode* node, int kind, void* /*ref*/, double a, double /*b*/) {
    auto* self = static_cast<HudOverlay*>(data);
    if (self->updating_widgets_) return;

    if (kind == BK_EV_CLICK || kind == BK_EV_CHANGE) {
        if (node == self->btn_rgb_ && self->cb_.on_channel_change) {
            self->cb_.on_channel_change(ChannelMode::RGB);
        } else if (node == self->btn_r_ && self->cb_.on_channel_change) {
            self->cb_.on_channel_change(ChannelMode::R);
        } else if (node == self->btn_g_ && self->cb_.on_channel_change) {
            self->cb_.on_channel_change(ChannelMode::G);
        } else if (node == self->btn_b_ && self->cb_.on_channel_change) {
            self->cb_.on_channel_change(ChannelMode::B);
        } else if (node == self->btn_a_ && self->cb_.on_channel_change) {
            self->cb_.on_channel_change(ChannelMode::A);
        } else if (node == self->num_ev_ && self->cb_.on_exposure_change) {
            self->cb_.on_exposure_change(static_cast<float>(a));
        } else if (node == self->btn_fit_ && self->cb_.on_fit) {
            self->cb_.on_fit();
        } else if (node == self->btn_100_ && self->cb_.on_actual_size) {
            self->cb_.on_actual_size();
        }
    }
}

bool HudOverlay::init(HudCallbacks cb) {
    cb_ = std::move(cb);

    BK_set_theme("dark");

    osc_root_ = BK_node_new("row");
    BK_set_num(osc_root_, "spacing", 6.0);
    BK_set_num(osc_root_, "padding", 8.0);
    const float bar_bg[4] = {0.09f, 0.09f, 0.10f, 1.0f};
    BK_set_color(osc_root_, "bg", bar_bg);

    lbl_info_ = BK_node_new("label");
    BK_set_str(lbl_info_, "text", "viewexer");
    BK_node_add(osc_root_, lbl_info_, -1);

    auto make_toggle = [&](const char* label) {
        BKNode* n = BK_node_new("toggle");
        BK_set_str(n, "text", label);
        BK_node_add(osc_root_, n, -1);
        return n;
    };

    btn_rgb_ = make_toggle("RGB");
    btn_r_ = make_toggle("R");
    btn_g_ = make_toggle("G");
    btn_b_ = make_toggle("B");
    btn_a_ = make_toggle("A");

    num_ev_ = BK_node_new("number");
    BK_set_str(num_ev_, "text", "EV");
    BK_set_num(num_ev_, "min", -10.0);
    BK_set_num(num_ev_, "max", 10.0);
    BK_set_num(num_ev_, "step", 0.1);
    BK_set_num(num_ev_, "value", 0.0);
    BK_node_add(osc_root_, num_ev_, -1);

    btn_fit_ = BK_node_new("button");
    BK_set_str(btn_fit_, "text", "Fit");
    BK_node_add(osc_root_, btn_fit_, -1);

    btn_100_ = BK_node_new("button");
    BK_set_str(btn_100_, "text", "1:1");
    BK_node_add(osc_root_, btn_100_, -1);

    bk_ctx_ = BK_context_new(osc_root_);
    BKHost host{};
    host.data = this;
    host.request = &HudOverlay::host_request;
    host.emit = &HudOverlay::host_emit;
    BK_context_set_host(bk_ctx_, &host);

    dirty_ = true;
    return true;
}

void HudOverlay::shutdown() {
    if (bk_ctx_) {
        BK_context_free(bk_ctx_);
        bk_ctx_ = nullptr;
        osc_root_ = nullptr;
    }
    if (osc_raster_) {
        BUI_raster_free(osc_raster_);
        osc_raster_ = nullptr;
    }
    if (raster_) {
        BUI_raster_free(raster_);
        raster_ = nullptr;
    }
}

HudOverlay::TopBtn HudOverlay::hit_test_top_buttons(int x, int y, int win_w) const {
    if (y < 0 || y > kBtnH) return TopBtn::None;
    if (x >= win_w - kBtnW && x <= win_w) return TopBtn::Close;
    if (x >= win_w - kBtnW * 2 && x < win_w - kBtnW) return TopBtn::Max;
    if (x >= win_w - kBtnW * 3 && x < win_w - kBtnW * 2) return TopBtn::Min;
    return TopBtn::None;
}

void HudOverlay::on_mouse_move(int x, int y, int win_w, int win_h, int mods) {
    const bool new_top_vis = (y >= 0 && y <= kTopTriggerH);
    const TopBtn new_hover = new_top_vis ? hit_test_top_buttons(x, y, win_w) : TopBtn::None;
    const bool new_osc_vis = osc_dragging_ || (y >= win_h - kOscTriggerH && y <= win_h);

    if (new_top_vis != top_visible_ || new_hover != hovered_top_btn_ || new_osc_vis != osc_visible_) {
        top_visible_ = new_top_vis;
        hovered_top_btn_ = new_hover;
        osc_visible_ = new_osc_vis;
        dirty_ = true;
    }

    if (osc_visible_ && bk_ctx_) {
        const int local_y = y - (win_h - kOscH);
        if (osc_dragging_ || (local_y >= 0 && local_y <= kOscH)) {
            if (BK_motion(bk_ctx_, x, local_y, mods)) {
                dirty_ = true;
            }
        }
    }
}

void HudOverlay::on_mouse_leave() {
    if (osc_dragging_) return;
    if (top_visible_ || osc_visible_ || hovered_top_btn_ != TopBtn::None) {
        top_visible_ = false;
        osc_visible_ = false;
        hovered_top_btn_ = TopBtn::None;
        dirty_ = true;
    }
}

bool HudOverlay::on_mouse_down(int x, int y, int win_w, int win_h, int mods) {
    if (top_visible_) {
        const TopBtn btn = hit_test_top_buttons(x, y, win_w);
        if (btn == TopBtn::Min) {
            if (cb_.on_minimize) cb_.on_minimize();
            return true;
        }
        if (btn == TopBtn::Max) {
            if (cb_.on_toggle_maximize) cb_.on_toggle_maximize();
            return true;
        }
        if (btn == TopBtn::Close) {
            if (cb_.on_close) cb_.on_close();
            return true;
        }
    }

    if (osc_visible_ && bk_ctx_ && y >= win_h - kOscH && y <= win_h) {
        osc_dragging_ = true;
        BK_press(bk_ctx_, x, y - (win_h - kOscH), mods);
        dirty_ = true;
        return true;
    }
    return false;
}

bool HudOverlay::on_mouse_up(int x, int y, int win_w, int win_h, int mods) {
    (void)win_w;
    if (osc_dragging_ && bk_ctx_) {
        osc_dragging_ = false;
        BK_release(bk_ctx_, x, y - (win_h - kOscH), mods);
        osc_visible_ = (y >= win_h - kOscTriggerH && y <= win_h);
        dirty_ = true;
        return true;
    }
    return false;
}

bool HudOverlay::on_mouse_wheel(int x, int y, int win_w, int win_h, int delta, int mods) {
    (void)win_w;
    if (osc_visible_ && bk_ctx_ && y >= win_h - kOscH && y <= win_h) {
        BK_wheel(bk_ctx_, x, y - (win_h - kOscH), delta > 0 ? 1 : -1, mods);
        dirty_ = true;
        return true;
    }
    return false;
}

bool HudOverlay::is_pointer_over_hud(int x, int y, int win_w, int win_h) const {
    if (top_visible_ && hit_test_top_buttons(x, y, win_w) != TopBtn::None) return true;
    if (osc_visible_ && y >= win_h - kOscH) return true;
    return false;
}

bool HudOverlay::has_visible_content(const HudViewState& state) const {
    return !state.has_image || top_visible_ || osc_visible_ || state.toast_alpha > 0.01f ||
           (state.show_stats && !state.stats_lines.empty());
}

void HudOverlay::draw_top_buttons(int win_w) {
    if (!top_visible_) return;

    struct BtnDef {
        TopBtn id;
        int x1;
        float hover_rgb[3];
    };
    const BtnDef btns[3] = {
        {TopBtn::Min,   win_w - kBtnW * 3, {0.267f, 0.267f, 0.267f}},
        {TopBtn::Max,   win_w - kBtnW * 2, {0.267f, 0.267f, 0.267f}},
        {TopBtn::Close, win_w - kBtnW * 1, {0.910f, 0.067f, 0.137f}},
    };

    const float icon_col[4] = {1.0f, 1.0f, 1.0f, 0.94f};

    for (const auto& b : btns) {
        const bool hov = (hovered_top_btn_ == b.id);
        const float bg[4] = {
            hov ? b.hover_rgb[0] : 0.0f,
            hov ? b.hover_rgb[1] : 0.0f,
            hov ? b.hover_rgb[2] : 0.0f,
            hov ? 0.85f : 0.54f,
        };
        BUI_raster_fill_rect(raster_, static_cast<float>(b.x1), 0.0f,
                             static_cast<float>(kBtnW), static_cast<float>(kBtnH), bg);

        const float ix = static_cast<float>(b.x1 + (kBtnW - 10) / 2);
        const float iy = static_cast<float>((kBtnH - 10) / 2);

        if (b.id == TopBtn::Min) {
            BUI_raster_fill_rect(raster_, ix, iy + 5.0f, 10.0f, 1.0f, icon_col);
        } else if (b.id == TopBtn::Max) {
            BUI_raster_frame_rect(raster_, ix, iy, 10.0f, 10.0f, 1.0f, icon_col);
        } else if (b.id == TopBtn::Close) {
            BUI_raster_line(raster_, ix + 0.5f, iy + 0.5f, ix + 9.5f, iy + 9.5f, 1.25f, icon_col);
            BUI_raster_line(raster_, ix + 9.5f, iy + 0.5f, ix + 0.5f, iy + 9.5f, 1.25f, icon_col);
        }
    }
}

void HudOverlay::draw_stats(const HudViewState& state) {
    if (!state.show_stats || state.stats_lines.empty()) return;

    const float font_sz = 13.0f;
    const float line_h = 18.0f;
    float max_w = 0.0f;
    for (const auto& line : state.stats_lines) {
        float w = 0.0f;
        BUI_text_measure(nullptr, 0, font_sz, line.c_str(), static_cast<int>(line.size()), &w);
        max_w = std::max(max_w, w);
    }

    const float pad_x = 12.0f;
    const float pad_y = 10.0f;
    const float x = 14.0f;
    const float y = (state.toast_alpha > 0.01f) ? 50.0f : 14.0f;
    const float box_w = max_w + pad_x * 2.0f;
    const float box_h = pad_y * 2.0f + static_cast<float>(state.stats_lines.size()) * line_h;

    const float bg[4] = {0.05f, 0.05f, 0.06f, 0.78f};
    const float fg[4] = {0.93f, 0.93f, 0.95f, 0.96f};
    BUI_raster_round_rect(raster_, x, y, box_w, box_h, 6.0f, bg);

    float cy = y + pad_y + 13.0f;
    for (const auto& line : state.stats_lines) {
        BUI_raster_text(raster_, x + pad_x, cy, line.c_str(), static_cast<int>(line.size()), font_sz, fg);
        cy += line_h;
    }
}

void HudOverlay::draw_toast(const HudViewState& state) {
    if (state.toast_alpha <= 0.01f || state.toast_text.empty()) return;

    const float a = std::clamp(state.toast_alpha, 0.0f, 1.0f);
    float text_w = 0.0f;
    BUI_text_measure(nullptr, 0, 14.0f, state.toast_text.c_str(),
                     static_cast<int>(state.toast_text.size()), &text_w);

    const float pad_x = 12.0f;
    const float box_w = text_w + pad_x * 2.0f;
    const float box_h = 28.0f;
    const float bg[4] = {0.06f, 0.06f, 0.07f, 0.78f * a};
    const float fg[4] = {0.95f, 0.95f, 0.96f, 0.95f * a};

    BUI_raster_round_rect(raster_, 14.0f, 14.0f, box_w, box_h, 5.0f, bg);
    BUI_raster_text(raster_, 14.0f + pad_x, 14.0f + 19.0f,
                    state.toast_text.c_str(), static_cast<int>(state.toast_text.size()), 14.0f, fg);
}

void HudOverlay::draw_empty_prompt(int win_w, int win_h) {
    const char* title = "viewexer";
    const char* sub = "Drop an image here or press Ctrl+O to open";
    float tw = 0.0f, sw = 0.0f;
    BUI_text_measure(nullptr, BUI_FONT_BOLD, 22.0f, title, static_cast<int>(std::strlen(title)), &tw);
    BUI_text_measure(nullptr, 0, 14.0f, sub, static_cast<int>(std::strlen(sub)), &sw);

    const float cx = win_w * 0.5f;
    const float cy = win_h * 0.5f;
    const float fg1[4] = {0.88f, 0.88f, 0.90f, 0.92f};
    const float fg2[4] = {0.58f, 0.58f, 0.62f, 0.90f};

    BUI_raster_set_font(raster_, nullptr, BUI_FONT_BOLD);
    BUI_raster_text(raster_, cx - tw * 0.5f, cy - 8.0f, title, static_cast<int>(std::strlen(title)), 22.0f, fg1);
    BUI_raster_set_font(raster_, nullptr, 0);
    BUI_raster_text(raster_, cx - sw * 0.5f, cy + 18.0f, sub, static_cast<int>(std::strlen(sub)), 14.0f, fg2);
}

void HudOverlay::composite_osc(int win_w, int win_h) {
    if (!osc_visible_ || !bk_ctx_ || win_h < kOscH) return;

    if (!osc_raster_) {
        osc_raster_ = BUI_raster_create(win_w, kOscH);
    }
    BK_render(bk_ctx_, osc_raster_, win_w, kOscH, 1);

    const uint32_t* src = BUI_raster_pixels(osc_raster_);
    auto* dst = const_cast<uint32_t*>(BUI_raster_pixels(raster_));
    if (!src || !dst) return;

    const int y0 = win_h - kOscH;
    const uint32_t alpha = 232;
    for (int y = 0; y < kOscH; ++y) {
        const uint32_t* srow = src + static_cast<size_t>(y) * win_w;
        uint32_t* drow = dst + static_cast<size_t>(y0 + y) * win_w;
        for (int x = 0; x < win_w; ++x) {
            const uint32_t p = srow[x];
            const uint32_t r = (((p >> 16) & 0xFF) * alpha) / 255;
            const uint32_t g = (((p >> 8) & 0xFF) * alpha) / 255;
            const uint32_t b = ((p & 0xFF) * alpha) / 255;
            drow[x] = (alpha << 24) | (r << 16) | (g << 8) | b;
        }
    }
}

bool HudOverlay::render(int win_w, int win_h, const HudViewState& state) {
    if (win_w <= 0 || win_h <= 0) return false;
    if (!has_visible_content(state)) return false;

    if (win_w != width_ || win_h != height_) {
        width_ = win_w;
        height_ = win_h;
        dirty_ = true;
    }

    if (!raster_) {
        raster_ = BUI_raster_create(win_w, win_h);
        BUI_raster_set_alpha(raster_, 1);
    }

    if (osc_visible_ && bk_ctx_) {
        updating_widgets_ = true;
        char info[256];
        if (state.has_image) {
            std::snprintf(info, sizeof(info), "%s  [%zu/%zu]  %dx%d %s  %.0f%%",
                          state.filename.c_str(),
                          state.folder_count ? (state.folder_index + 1) : 0,
                          state.folder_count,
                          state.img_w, state.img_h,
                          state.format_name.c_str(),
                          state.zoom * 100.0f);
        } else {
            std::snprintf(info, sizeof(info), "No image loaded");
        }
        BK_set_str(lbl_info_, "text", info);
        BK_set_num(btn_rgb_, "value", state.channel == ChannelMode::RGB ? 1.0 : 0.0);
        BK_set_num(btn_r_, "value", state.channel == ChannelMode::R ? 1.0 : 0.0);
        BK_set_num(btn_g_, "value", state.channel == ChannelMode::G ? 1.0 : 0.0);
        BK_set_num(btn_b_, "value", state.channel == ChannelMode::B ? 1.0 : 0.0);
        BK_set_num(btn_a_, "value", state.channel == ChannelMode::A ? 1.0 : 0.0);
        if (!osc_dragging_) {
            BK_set_num(num_ev_, "value", static_cast<double>(state.exposure));
        }
        updating_widgets_ = false;
    }

    BUI_raster_begin_frame(raster_, win_w, win_h);
    BUI_raster_clear(raster_, 0, 0, win_w, win_h);

    if (!state.has_image) {
        draw_empty_prompt(win_w, win_h);
    }
    composite_osc(win_w, win_h);
    draw_top_buttons(win_w);
    draw_stats(state);
    draw_toast(state);

    BUI_raster_end_frame(raster_);
    dirty_ = false;
    return true;
}

const uint32_t* HudOverlay::pixels() const {
    return raster_ ? BUI_raster_pixels(raster_) : nullptr;
}

} // namespace viewexer
