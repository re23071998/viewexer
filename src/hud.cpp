#include "hud.h"

#include <GPU_raster.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace viewexer {

HudOverlay::~HudOverlay() {
    shutdown();
}

bool HudOverlay::init(HudCallbacks cb) {
    cb_ = std::move(cb);
    return true;
}

void HudOverlay::shutdown() {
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

HudOverlay::BottomLayout HudOverlay::compute_bottom_layout(int win_w, int win_h) const {
    BottomLayout L{};
    const int bar_y = win_h - kBarH;
    L.bar = {0, bar_y, win_w, kBarH};

    const int pad_x = 12;
    const int btn_h = 28;
    const int btn_y = bar_y + (kBarH - btn_h) / 2;

    // Left: [Prev] [Next]  filename
    const int nav_w = 30;
    L.prev_btn = {pad_x, btn_y, nav_w, btn_h};
    L.next_btn = {L.prev_btn.x + nav_w + 4, btn_y, nav_w, btn_h};

    // Right: ... [RGB|R|G|B|A]  <space>  [Fullscreen]
    const int fs_w = 32;
    L.fs_btn = {win_w - pad_x - fs_w, btn_y, fs_w, btn_h};

    const int gap_before_fs = 16;
    const int seg_widths[5] = {38, 24, 24, 24, 24}; // RGB, R, G, B, A
    const int group_w = seg_widths[0] + seg_widths[1] + seg_widths[2] + seg_widths[3] + seg_widths[4];
    const int group_x = L.fs_btn.x - gap_before_fs - group_w;
    L.ch_group = {group_x, btn_y, group_w, btn_h};

    int cx = group_x;
    for (int i = 0; i < 5; ++i) {
        L.ch_btns[i] = {cx, btn_y, seg_widths[i], btn_h};
        cx += seg_widths[i];
    }

    const int fn_x = L.next_btn.x + L.next_btn.w + 12;
    const int fn_right = std::max(fn_x, L.ch_group.x - 16);
    L.filename_area = {fn_x, bar_y, fn_right - fn_x, kBarH};

    return L;
}

HudOverlay::BottomBtn HudOverlay::hit_test_bottom_buttons(int x, int y, int win_w, int win_h) const {
    if (!bottom_visible_ || y < win_h - kBarH) return BottomBtn::None;
    const auto L = compute_bottom_layout(win_w, win_h);
    if (L.prev_btn.contains(x, y)) return BottomBtn::Prev;
    if (L.next_btn.contains(x, y)) return BottomBtn::Next;
    if (L.fs_btn.contains(x, y)) return BottomBtn::Fullscreen;
    if (L.ch_btns[0].contains(x, y)) return BottomBtn::ChRGB;
    if (L.ch_btns[1].contains(x, y)) return BottomBtn::ChR;
    if (L.ch_btns[2].contains(x, y)) return BottomBtn::ChG;
    if (L.ch_btns[3].contains(x, y)) return BottomBtn::ChB;
    if (L.ch_btns[4].contains(x, y)) return BottomBtn::ChA;
    return BottomBtn::None;
}

void HudOverlay::on_mouse_move(int x, int y, int win_w, int win_h, int /*mods*/) {
    top_visible_ = (y >= 0 && y <= kTopTriggerH);
    hovered_top_btn_ = top_visible_ ? hit_test_top_buttons(x, y, win_w) : TopBtn::None;

    bottom_visible_ = (y >= win_h - kBottomTriggerH && y <= win_h);
    hovered_bottom_btn_ = bottom_visible_ ? hit_test_bottom_buttons(x, y, win_w, win_h) : BottomBtn::None;
}

void HudOverlay::on_mouse_leave() {
    top_visible_ = false;
    hovered_top_btn_ = TopBtn::None;
    bottom_visible_ = false;
    hovered_bottom_btn_ = BottomBtn::None;
}

bool HudOverlay::on_mouse_down(int x, int y, int win_w, int win_h, int /*mods*/) {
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

    if (bottom_visible_ && y >= win_h - kBarH) {
        const BottomBtn b = hit_test_bottom_buttons(x, y, win_w, win_h);
        switch (b) {
        case BottomBtn::Prev:
            if (cb_.on_prev_image) cb_.on_prev_image();
            break;
        case BottomBtn::Next:
            if (cb_.on_next_image) cb_.on_next_image();
            break;
        case BottomBtn::Fullscreen:
            if (cb_.on_toggle_fullscreen) cb_.on_toggle_fullscreen();
            break;
        case BottomBtn::ChRGB:
            if (cb_.on_channel_change) cb_.on_channel_change(ChannelMode::RGB);
            break;
        case BottomBtn::ChR:
            if (cb_.on_channel_change) cb_.on_channel_change(ChannelMode::R);
            break;
        case BottomBtn::ChG:
            if (cb_.on_channel_change) cb_.on_channel_change(ChannelMode::G);
            break;
        case BottomBtn::ChB:
            if (cb_.on_channel_change) cb_.on_channel_change(ChannelMode::B);
            break;
        case BottomBtn::ChA:
            if (cb_.on_channel_change) cb_.on_channel_change(ChannelMode::A);
            break;
        case BottomBtn::None:
            break;
        }
        return true;
    }

    return false;
}

bool HudOverlay::on_mouse_up(int /*x*/, int /*y*/, int /*win_w*/, int /*win_h*/, int /*mods*/) {
    return false;
}

bool HudOverlay::on_mouse_wheel(int /*x*/, int /*y*/, int /*win_w*/, int /*win_h*/, int /*delta*/, int /*mods*/) {
    return false;
}

bool HudOverlay::is_pointer_over_hud(int x, int y, int win_w, int win_h) const {
    if (top_visible_ && hit_test_top_buttons(x, y, win_w) != TopBtn::None) return true;
    if (bottom_visible_ && y >= win_h - kBarH) return true;
    return false;
}

bool HudOverlay::has_visible_content(const HudViewState& /*state*/) const {
    return top_visible_ || bottom_visible_;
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

void HudOverlay::draw_bottom_bar(int win_w, int win_h, const HudViewState& state) {
    if (!bottom_visible_ || win_h < kBarH) return;

    const auto L = compute_bottom_layout(win_w, win_h);

    // Dark mpv-style translucent bottom overlay
    const float bar_bg[4] = {0.0f, 0.0f, 0.0f, 0.64f};
    BUI_raster_fill_rect(raster_, static_cast<float>(L.bar.x), static_cast<float>(L.bar.y),
                         static_cast<float>(L.bar.w), static_cast<float>(L.bar.h), bar_bg);

    const float white[4] = {1.0f, 1.0f, 1.0f, 0.94f};
    const float white_dim[4] = {1.0f, 1.0f, 1.0f, 0.78f};
    const float hover_bg[4] = {1.0f, 1.0f, 1.0f, 0.14f};

    // --- Left: Prev & Next buttons ---
    auto draw_chevron = [&](const RectI& r, bool is_next, bool hovered) {
        if (hovered) {
            BUI_raster_round_rect(raster_, static_cast<float>(r.x), static_cast<float>(r.y),
                                  static_cast<float>(r.w), static_cast<float>(r.h), 4.0f, hover_bg);
        }
        const float cx = r.x + r.w * 0.5f;
        const float cy = r.y + r.h * 0.5f;
        const float* col = hovered ? white : white_dim;
        if (!is_next) {
            // Prev chevron '<'
            BUI_raster_line(raster_, cx + 2.5f, cy - 5.5f, cx - 3.0f, cy, 1.6f, col);
            BUI_raster_line(raster_, cx - 3.0f, cy, cx + 2.5f, cy + 5.5f, 1.6f, col);
        } else {
            // Next chevron '>'
            BUI_raster_line(raster_, cx - 2.5f, cy - 5.5f, cx + 3.0f, cy, 1.6f, col);
            BUI_raster_line(raster_, cx + 3.0f, cy, cx - 2.5f, cy + 5.5f, 1.6f, col);
        }
    };

    draw_chevron(L.prev_btn, false, hovered_bottom_btn_ == BottomBtn::Prev);
    draw_chevron(L.next_btn, true, hovered_bottom_btn_ == BottomBtn::Next);

    // --- Left: File name (clipped cleanly to filename_area) ---
    if (!state.filename.empty() && L.filename_area.w > 24) {
        BUI_raster_set_clip(raster_, L.filename_area.x, L.filename_area.y,
                            L.filename_area.w, L.filename_area.h);
        BUI_raster_set_font(raster_, nullptr, 0);
        const float text_y = static_cast<float>(L.bar.y) + kBarH * 0.5f + 5.0f;
        BUI_raster_text(raster_, static_cast<float>(L.filename_area.x), text_y,
                        state.filename.c_str(), static_cast<int>(state.filename.size()), 14.0f, white);
        BUI_raster_set_clip(raster_, 0, 0, 0, 0);
    }

    // --- Right: Blender viewport-shading style RGBA segmented switch ---
    {
        const float pill_bg[4] = {1.0f, 1.0f, 1.0f, 0.08f};
        const float pill_outline[4] = {1.0f, 1.0f, 1.0f, 0.20f};
        const float active_bg[4] = {1.0f, 1.0f, 1.0f, 0.90f};
        const float active_text[4] = {0.06f, 0.06f, 0.07f, 1.0f};
        const float divider[4] = {1.0f, 1.0f, 1.0f, 0.14f};

        BUI_raster_widget(raster_,
                          static_cast<float>(L.ch_group.x), static_cast<float>(L.ch_group.y),
                          static_cast<float>(L.ch_group.w), static_cast<float>(L.ch_group.h),
                          5.0f, BUI_CORNER_ALL, pill_bg, pill_bg, pill_outline, 1.0f, nullptr);

        static constexpr const char* kLabels[5] = {"RGB", "R", "G", "B", "A"};
        static constexpr ChannelMode kModes[5] = {
            ChannelMode::RGB, ChannelMode::R, ChannelMode::G, ChannelMode::B, ChannelMode::A
        };
        static constexpr BottomBtn kBtns[5] = {
            BottomBtn::ChRGB, BottomBtn::ChR, BottomBtn::ChG, BottomBtn::ChB, BottomBtn::ChA
        };

        for (int i = 0; i < 5; ++i) {
            const RectI& r = L.ch_btns[i];
            const bool active = (state.channel == kModes[i]);
            const bool hov = (hovered_bottom_btn_ == kBtns[i]);

            int corners = 0;
            if (i == 0) corners = BUI_CORNER_TOP_LEFT | BUI_CORNER_BOTTOM_LEFT;
            if (i == 4) corners = BUI_CORNER_TOP_RIGHT | BUI_CORNER_BOTTOM_RIGHT;

            if (active) {
                BUI_raster_widget(raster_,
                                  static_cast<float>(r.x), static_cast<float>(r.y),
                                  static_cast<float>(r.w), static_cast<float>(r.h),
                                  5.0f, corners, active_bg, active_bg, nullptr, 0.0f, nullptr);
            } else if (hov) {
                BUI_raster_widget(raster_,
                                  static_cast<float>(r.x), static_cast<float>(r.y),
                                  static_cast<float>(r.w), static_cast<float>(r.h),
                                  5.0f, corners, hover_bg, hover_bg, nullptr, 0.0f, nullptr);
            }

            if (i > 0 && !active && state.channel != kModes[i - 1]) {
                BUI_raster_fill_rect(raster_, static_cast<float>(r.x),
                                     static_cast<float>(r.y + 5), 1.0f,
                                     static_cast<float>(r.h - 10), divider);
            }

            const char* lbl = kLabels[i];
            const int len = static_cast<int>(std::strlen(lbl));
            const int font_flags = active ? BUI_FONT_BOLD : 0;
            float tw = 0.0f;
            BUI_text_measure(nullptr, font_flags, 12.0f, lbl, len, &tw);
            BUI_raster_set_font(raster_, nullptr, font_flags);
            const float tx = r.x + (r.w - tw) * 0.5f;
            const float ty = r.y + r.h * 0.5f + 4.5f;
            BUI_raster_text(raster_, tx, ty, lbl, len, 12.0f,
                            active ? active_text : (hov ? white : white_dim));
        }
        BUI_raster_set_font(raster_, nullptr, 0);
    }

    // --- Right: Fullscreen button (mpv 4-corner bracket icon) ---
    {
        const RectI& r = L.fs_btn;
        const bool hov = (hovered_bottom_btn_ == BottomBtn::Fullscreen);
        if (hov) {
            BUI_raster_round_rect(raster_, static_cast<float>(r.x), static_cast<float>(r.y),
                                  static_cast<float>(r.w), static_cast<float>(r.h), 4.0f, hover_bg);
        }

        const float* col = hov ? white : white_dim;
        const float cx = std::floor(r.x + r.w * 0.5f);
        const float cy = std::floor(r.y + r.h * 0.5f);
        const float d = 6.0f;  // outer half-size
        const float arm = 4.0f;
        const float t = 1.5f;

        if (!state.is_fullscreen) {
            // Expand corners (outward)
            // Top-left
            BUI_raster_fill_rect(raster_, cx - d, cy - d, arm, t, col);
            BUI_raster_fill_rect(raster_, cx - d, cy - d, t, arm, col);
            // Top-right
            BUI_raster_fill_rect(raster_, cx + d - arm, cy - d, arm, t, col);
            BUI_raster_fill_rect(raster_, cx + d - t, cy - d, t, arm, col);
            // Bottom-left
            BUI_raster_fill_rect(raster_, cx - d, cy + d - t, arm, t, col);
            BUI_raster_fill_rect(raster_, cx - d, cy + d - arm, t, arm, col);
            // Bottom-right
            BUI_raster_fill_rect(raster_, cx + d - arm, cy + d - t, arm, t, col);
            BUI_raster_fill_rect(raster_, cx + d - t, cy + d - arm, t, arm, col);
        } else {
            // Collapse corners (inward)
            const float in = 2.0f;
            // Top-left pointing in
            BUI_raster_fill_rect(raster_, cx - d, cy - in, arm, t, col);
            BUI_raster_fill_rect(raster_, cx - in - t + 1.0f, cy - d, t, arm, col);
            // Top-right pointing in
            BUI_raster_fill_rect(raster_, cx + in, cy - in, arm, t, col);
            BUI_raster_fill_rect(raster_, cx + in, cy - d, t, arm, col);
            // Bottom-left pointing in
            BUI_raster_fill_rect(raster_, cx - d, cy + in, arm, t, col);
            BUI_raster_fill_rect(raster_, cx - in - t + 1.0f, cy + in, t, arm, col);
            // Bottom-right pointing in
            BUI_raster_fill_rect(raster_, cx + in, cy + in, arm, t, col);
            BUI_raster_fill_rect(raster_, cx + in, cy + in, t, arm, col);
        }
    }
}

bool HudOverlay::render(int win_w, int win_h, const HudViewState& state) {
    if (win_w <= 0 || win_h <= 0) return false;
    if (!has_visible_content(state)) return false;

    if (win_w != width_ || win_h != height_) {
        width_ = win_w;
        height_ = win_h;
    }

    if (!raster_) {
        raster_ = BUI_raster_create(win_w, win_h);
        BUI_raster_set_alpha(raster_, 1);
    }

    BUI_raster_begin_frame(raster_, win_w, win_h);
    BUI_raster_clear(raster_, 0, 0, win_w, win_h);

    draw_bottom_bar(win_w, win_h, state);
    draw_top_buttons(win_w);

    BUI_raster_end_frame(raster_);
    return true;
}

const uint32_t* HudOverlay::pixels() const {
    return raster_ ? BUI_raster_pixels(raster_) : nullptr;
}

} // namespace viewexer
