#include "hud.h"

#include <GPU_raster.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace viewexer {

namespace {

std::string format_file_size(uint64_t bytes) {
    char buf[32];
    if (bytes < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ULL * 1024ULL) {
        const double kb = static_cast<double>(bytes) / 1024.0;
        if (kb < 100.0) {
            std::snprintf(buf, sizeof(buf), "%.1f KB", kb);
        } else {
            std::snprintf(buf, sizeof(buf), "%.0f KB", kb);
        }
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        std::snprintf(buf, sizeof(buf), "%.1f MB", mb);
    } else {
        const double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
        std::snprintf(buf, sizeof(buf), "%.2f GB", gb);
    }
    return buf;
}

std::string strip_bit_depth_suffix(std::string fmt) {
    static constexpr const char* kSuffixes[] = {" 16/32F", " 32F", " 16F", " 16"};
    for (const char* suf : kSuffixes) {
        const size_t slen = std::strlen(suf);
        if (fmt.size() > slen && fmt.compare(fmt.size() - slen, slen, suf) == 0) {
            fmt.erase(fmt.size() - slen);
            break;
        }
    }
    return fmt;
}

std::string format_bit_depth(int bit_depth, bool is_float) {
    if (bit_depth <= 0) return {};
    char buf[24];
    if (is_float) {
        std::snprintf(buf, sizeof(buf), "%dF", bit_depth);
    } else {
        std::snprintf(buf, sizeof(buf), "%d-bit", bit_depth);
    }
    return buf;
}

std::string fit_text_ellipsis(const std::string& text, float font_sz, int font_flags, float max_w, bool from_left) {
    if (text.empty() || max_w <= 12.0f) return {};
    float w = 0.0f;
    BUI_text_measure(nullptr, font_flags, font_sz, text.c_str(), static_cast<int>(text.size()), &w);
    if (w <= max_w) return text;

    static constexpr const char* kEllipsis = "...";
    float ell_w = 0.0f;
    BUI_text_measure(nullptr, font_flags, font_sz, kEllipsis, 3, &ell_w);
    const float budget = max_w - ell_w;
    if (budget <= 0.0f) return kEllipsis;

    if (!from_left) {
        size_t end = text.size();
        while (end > 0) {
            --end;
            while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
            float cw = 0.0f;
            BUI_text_measure(nullptr, font_flags, font_sz, text.c_str(), static_cast<int>(end), &cw);
            if (cw <= budget) {
                return text.substr(0, end) + kEllipsis;
            }
        }
        return kEllipsis;
    } else {
        size_t start = 0;
        while (start < text.size()) {
            ++start;
            while (start < text.size() && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) ++start;
            const int rem = static_cast<int>(text.size() - start);
            float cw = 0.0f;
            BUI_text_measure(nullptr, font_flags, font_sz, text.c_str() + start, rem, &cw);
            if (cw <= budget) {
                return std::string(kEllipsis) + text.substr(start);
            }
        }
        return kEllipsis;
    }
}

void draw_centered_text(BuiRaster* raster, float rx, float ry, float rw, float rh,
                        const char* text, int len, int font_flags, float font_sz,
                        const float col[4], float x_offset = 0.0f) {
    float tw = 0.0f;
    const BuiTextRun* run = BUI_text_prepare(nullptr, font_flags, font_sz, text, len, &tw);
    if (!run) return;
    float cap_w = 0.0f;
    const BuiTextRun* cap_run = BUI_text_prepare(nullptr, font_flags, font_sz, "H", 1, &cap_w);
    const BuiTextRun* ref_run = cap_run ? cap_run : run;
    int mw = 0, mh = 0, ox = 0, ascent = 0;
    const uint8_t* mask = BUI_text_run_mask(ref_run, &mw, &mh, &ox, &ascent);
    float ty = ry + rh * 0.5f + 4.0f;
    if (mask && mw > 0 && mh > 0) {
        int ink_top = mh, ink_bot = -1;
        for (int y = 0; y < mh; ++y) {
            const uint8_t* row = mask + y * mw;
            for (int x = 0; x < mw; ++x) {
                if (row[x] > 16) {
                    if (y < ink_top) ink_top = y;
                    if (y > ink_bot) ink_bot = y;
                    break;
                }
            }
        }
        if (ink_bot >= ink_top) {
            const float ink_h = static_cast<float>(ink_bot - ink_top + 1);
            const float target_top = std::floor(ry + (rh - ink_h) * 0.5f + 0.5f);
            ty = target_top - static_cast<float>(ink_top) + static_cast<float>(ascent);
        }
    }
    float tx = rx + (rw - tw) * 0.5f + x_offset;
    int rmw = 0, rmh = 0, rox = 0, rascent = 0;
    const uint8_t* rmask = BUI_text_run_mask(run, &rmw, &rmh, &rox, &rascent);
    if (rmask && rmw > 0 && rmh > 0) {
        int ink_left = rmw, ink_right = -1;
        for (int y = 0; y < rmh; ++y) {
            const uint8_t* row = rmask + y * rmw;
            for (int x = 0; x < rmw; ++x) {
                if (row[x] > 16) {
                    if (x < ink_left) ink_left = x;
                    if (x > ink_right) ink_right = x;
                }
            }
        }
        if (ink_right >= ink_left) {
            const float ink_w = static_cast<float>(ink_right - ink_left + 1);
            const float target_left = std::floor(rx + (rw - ink_w) * 0.5f);
            tx = target_left - static_cast<float>(ink_left) + static_cast<float>(rox) + x_offset;
        }
    }
    BUI_raster_text_run(raster, tx, ty, run, col);
}

} // namespace

HudOverlay::~HudOverlay() {
    shutdown();
}

bool HudOverlay::init(HudCallbacks cb) {
    cb_ = std::move(cb);
    const UINT dbl_ms = GetDoubleClickTime();
    tooltip_delay_ms_ = std::max<int>(600, static_cast<int>(dbl_ms));
    return true;
}

void HudOverlay::shutdown() {
    raster_ = nullptr;
    if (strip_raster_) {
        BUI_raster_free(strip_raster_);
        strip_raster_ = nullptr;
    }
    if (full_raster_) {
        BUI_raster_free(full_raster_);
        full_raster_ = nullptr;
    }
    layers_.clear();
}

void HudOverlay::release_unused_buffers() {
    if (full_raster_) {
        BUI_raster_free(full_raster_);
        full_raster_ = nullptr;
    }
    raster_ = nullptr;
    layers_.clear();
}

HudOverlay::TopBtn HudOverlay::hit_test_top_buttons(int x, int y, int win_w) const {
    if (y < 0 || y > kBtnH) return TopBtn::None;
    if (x >= win_w - kBtnW && x <= win_w) return TopBtn::Close;
    if (x >= win_w - kBtnW * 2 && x < win_w - kBtnW) return TopBtn::Max;
    if (x >= win_w - kBtnW * 3 && x < win_w - kBtnW * 2) return TopBtn::Min;
    return TopBtn::None;
}

HudOverlay::RectI HudOverlay::compute_side_button(SideBtn btn, int win_w, int win_h) const {
    if (win_h < kBtnH + kBarH + kSideBtnH + 16 || win_w < kSideMargin * 2 + kSideBtnW * 2 + 32) {
        return {};
    }
    const int y = (win_h - kSideBtnH) / 2;
    if (btn == SideBtn::Prev) {
        return {kSideMargin, y, kSideBtnW, kSideBtnH};
    }
    if (btn == SideBtn::Next) {
        return {win_w - kSideMargin - kSideBtnW, y, kSideBtnW, kSideBtnH};
    }
    return {};
}

HudOverlay::SideBtn HudOverlay::hit_test_side_buttons(int x, int y, int win_w, int win_h) const {
    if (can_prev_ && left_visible_ && compute_side_button(SideBtn::Prev, win_w, win_h).contains(x, y)) {
        return SideBtn::Prev;
    }
    if (can_next_ && right_visible_ && compute_side_button(SideBtn::Next, win_w, win_h).contains(x, y)) {
        return SideBtn::Next;
    }
    return SideBtn::None;
}

HudOverlay::BottomLayout HudOverlay::compute_bottom_layout(int win_w, int win_h) const {
    BottomLayout L{};
    const int bar_y = win_h - kBarH;
    L.bar = {0, bar_y, win_w, kBarH};

    const int pad_x = 16;
    const int btn_h = 28;
    const int btn_y = bar_y + (kBarH - btn_h) / 2;

    // Right: ... [RGB|R|G|B|A]  <space>  [Fit Window] [Follow Window] [Fullscreen]
    // Offset right hitbox by 8px so the centered 17px icon sits 16px from the right edge (matching left pad_x).
    const int fs_w = 32;
    const int right_pad = 8;
    L.fs_btn = {win_w - right_pad - fs_w, btn_y, fs_w, btn_h};

    const int follow_win_w = 32;
    const int fit_win_w = 32;
    L.follow_win_btn = {L.fs_btn.x - 4 - follow_win_w, btn_y, follow_win_w, btn_h};
    L.fit_win_btn = {L.follow_win_btn.x - 4 - fit_win_w, btn_y, fit_win_w, btn_h};

    const int gap_after_ch = 12;
    const int ch_h = 22;
    const int ch_y = bar_y + (kBarH - ch_h) / 2;
    const int seg_widths[5] = {34, 22, 22, 22, 22}; // RGB, R, G, B, A
    const int group_w = seg_widths[0] + seg_widths[1] + seg_widths[2] + seg_widths[3] + seg_widths[4];
    const int group_x = L.fit_win_btn.x - gap_after_ch - group_w;
    L.ch_group = {group_x, ch_y, group_w, ch_h};

    int cx = group_x;
    for (int i = 0; i < 5; ++i) {
        L.ch_btns[i] = {cx, ch_y, seg_widths[i], ch_h};
        cx += seg_widths[i];
    }

    const int hist_w = 32;
    L.hist_btn = {L.ch_group.x - 8 - hist_w, btn_y, hist_w, btn_h};

    const int ocio_w = 46;
    L.ocio_btn = {L.hist_btn.x - 4 - ocio_w, btn_y, ocio_w, btn_h};

    // Left: filename
    const int fn_x = pad_x;
    const int fn_right = std::max(fn_x, L.ocio_btn.x - 12);
    L.filename_area = {fn_x, bar_y, fn_right - fn_x, kBarH};

    return L;
}

HudOverlay::BottomBtn HudOverlay::hit_test_bottom_buttons(int x, int y, int win_w, int win_h) const {
    if (!bottom_visible_ || y < win_h - kBarH) return BottomBtn::None;
    if (filename_btn_rect_.w > 0 && filename_btn_rect_.contains(x, y)) return BottomBtn::Filename;
    const auto L = compute_bottom_layout(win_w, win_h);
    if (L.fs_btn.contains(x, y)) return BottomBtn::Fullscreen;
    if (L.fit_win_btn.contains(x, y)) return BottomBtn::FitWindow;
    if (L.follow_win_btn.contains(x, y)) return BottomBtn::FollowWindow;
    if (L.hist_btn.contains(x, y)) return BottomBtn::Histogram;
    if (L.ocio_btn.contains(x, y)) return BottomBtn::Ocio;
    if (L.ch_btns[0].contains(x, y)) return BottomBtn::ChRGB;
    if (L.ch_btns[1].contains(x, y)) return BottomBtn::ChR;
    if (L.ch_btns[2].contains(x, y)) return BottomBtn::ChG;
    if (L.ch_btns[3].contains(x, y)) return BottomBtn::ChB;
    if (L.ch_btns[4].contains(x, y)) return BottomBtn::ChA;
    return BottomBtn::None;
}

int HudOverlay::current_tooltip_key() const {
    if (top_visible_ && hovered_top_btn_ != TopBtn::None) return 100 + static_cast<int>(hovered_top_btn_);
    if (hovered_open_btn_ && open_btn_rect_.w > 0) return 200;
    if (hovered_ocio_item_ >= 0) return 0;
    if (hovered_info_close_ && info_close_rect_.w > 0) return 301;
    if (hovered_hist_close_ && hist_close_rect_.w > 0) return 302;
    if (hovered_ocio_close_ && ocio_close_rect_.w > 0) return 303;
    if (hovered_ocio_toggle_ && ocio_toggle_rect_.w > 0) return 304;
    if (hovered_ocio_row_ >= 0 && hovered_ocio_row_ < 3 && ocio_row_rects_[hovered_ocio_row_].w > 0) return 310 + hovered_ocio_row_;
    if (bottom_visible_ && hovered_bottom_btn_ != BottomBtn::None) return 400 + static_cast<int>(hovered_bottom_btn_);
    if (hovered_side_btn_ != SideBtn::None) return 500 + static_cast<int>(hovered_side_btn_);
    return 0;
}

int HudOverlay::tooltip_wait_ms() const {
    if (tooltip_hover_key_ == 0 || tooltip_visible_) return -1;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - tooltip_hover_start_).count();
    const int rem = tooltip_delay_ms_ - static_cast<int>(elapsed);
    return rem > 0 ? rem : 0;
}

bool HudOverlay::update_tooltip_timer() {
    if (tooltip_hover_key_ == 0 || tooltip_visible_) return false;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - tooltip_hover_start_).count();
    if (elapsed >= tooltip_delay_ms_) {
        tooltip_visible_ = true;
        return true;
    }
    return false;
}

void HudOverlay::on_mouse_move(int x, int y, int win_w, int win_h, int /*mods*/) {
    top_visible_ = (y >= 0 && y <= kTopTriggerH);
    hovered_top_btn_ = top_visible_ ? hit_test_top_buttons(x, y, win_w) : TopBtn::None;

    const int side_trigger = std::min(kSideTriggerW, win_w / 3);
    const bool in_side_y = (y > kBtnH && y < win_h - kBarH);
    const bool over_ocio_popup = ocio_open_ && ocio_dropdown_ != OcioDropdown::None &&
                                 ocio_list_rect_.w > 0 && ocio_list_rect_.contains(x, y);
    const bool over_hist = hist_open_ && hist_panel_rect_.w > 0 && hist_panel_rect_.contains(x, y);
    const bool over_ocio = (ocio_open_ && ocio_panel_rect_.w > 0 && ocio_panel_rect_.contains(x, y)) || over_ocio_popup;
    left_visible_ = can_prev_ && !info_open_ && in_side_y && (x >= 0 && x <= side_trigger);
    right_visible_ = can_next_ && !over_hist && !over_ocio && in_side_y && (x >= win_w - side_trigger && x <= win_w);
    hovered_side_btn_ = hit_test_side_buttons(x, y, win_w, win_h);

    hovered_info_close_ = !over_ocio_popup && info_open_ && info_close_rect_.w > 0 && info_close_rect_.contains(x, y);
    hovered_hist_close_ = !over_ocio_popup && hist_open_ && hist_close_rect_.w > 0 && hist_close_rect_.contains(x, y);
    hovered_ocio_close_ = !over_ocio_popup && ocio_open_ && ocio_close_rect_.w > 0 && ocio_close_rect_.contains(x, y);
    hovered_ocio_toggle_ = !over_ocio_popup && ocio_open_ && ocio_toggle_rect_.w > 0 && ocio_toggle_rect_.contains(x, y);
    hovered_ocio_row_ = -1;
    hovered_ocio_item_ = -1;
    if (over_ocio_popup) {
        const int rel_y = y - (ocio_list_rect_.y + kOcioListPadY) + ocio_list_scroll_;
        if (rel_y >= 0) {
            const int idx = rel_y / kOcioItemH;
            if (idx >= 0 && idx < static_cast<int>(ocio_list_items_.size())) {
                hovered_ocio_item_ = idx;
            }
        }
    } else if (ocio_open_) {
        for (int i = 0; i < 3; ++i) {
            if (ocio_row_rects_[i].w > 0 && ocio_row_rects_[i].contains(x, y)) {
                hovered_ocio_row_ = i;
                break;
            }
        }
    }

    hovered_open_btn_ = open_btn_rect_.w > 0 && open_btn_rect_.contains(x, y);
    bottom_visible_ = (y >= win_h - kBottomTriggerH && y <= win_h);
    hovered_bottom_btn_ = bottom_visible_ ? hit_test_bottom_buttons(x, y, win_w, win_h) : BottomBtn::None;

    const int key = current_tooltip_key();
    if (key != tooltip_suppressed_key_) {
        tooltip_suppressed_key_ = 0;
    }
    const int effective_key = (key == tooltip_suppressed_key_) ? 0 : key;
    if (effective_key != tooltip_hover_key_) {
        tooltip_hover_key_ = effective_key;
        tooltip_visible_ = false;
        tooltip_hover_start_ = std::chrono::steady_clock::now();
    } else if (effective_key != 0 && !tooltip_visible_) {
        tooltip_hover_start_ = std::chrono::steady_clock::now();
    }
}

void HudOverlay::on_mouse_leave() {
    top_visible_ = false;
    hovered_top_btn_ = TopBtn::None;
    left_visible_ = false;
    right_visible_ = false;
    hovered_side_btn_ = SideBtn::None;
    hovered_info_close_ = false;
    hovered_hist_close_ = false;
    hovered_ocio_close_ = false;
    hovered_ocio_toggle_ = false;
    hovered_ocio_row_ = -1;
    hovered_ocio_item_ = -1;
    hovered_open_btn_ = false;
    bottom_visible_ = false;
    hovered_bottom_btn_ = BottomBtn::None;
    tooltip_hover_key_ = 0;
    tooltip_suppressed_key_ = 0;
    tooltip_visible_ = false;
}

bool HudOverlay::on_mouse_down(int x, int y, int win_w, int win_h, int /*mods*/) {
    tooltip_suppressed_key_ = current_tooltip_key();
    tooltip_hover_key_ = 0;
    tooltip_visible_ = false;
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

    if (ocio_open_ && ocio_dropdown_ != OcioDropdown::None && ocio_list_rect_.w > 0 && ocio_list_rect_.contains(x, y)) {
        const int rel_y = y - (ocio_list_rect_.y + kOcioListPadY) + ocio_list_scroll_;
        if (rel_y >= 0) {
            const int idx = rel_y / kOcioItemH;
            if (idx >= 0 && idx < static_cast<int>(ocio_list_items_.size())) {
                const std::string chosen = ocio_list_items_[static_cast<size_t>(idx)];
                const OcioDropdown which = ocio_dropdown_;
                ocio_dropdown_ = OcioDropdown::None;
                hovered_ocio_item_ = -1;
                if (which == OcioDropdown::Input && cb_.on_ocio_set_input) cb_.on_ocio_set_input(chosen);
                else if (which == OcioDropdown::Display && cb_.on_ocio_set_display) cb_.on_ocio_set_display(chosen);
                else if (which == OcioDropdown::View && cb_.on_ocio_set_view) cb_.on_ocio_set_view(chosen);
            }
        }
        return true;
    }

    if (ocio_open_ && ocio_panel_rect_.w > 0 && ocio_panel_rect_.contains(x, y)) {
        if (ocio_close_rect_.w > 0 && ocio_close_rect_.contains(x, y)) {
            ocio_open_ = false;
            ocio_dropdown_ = OcioDropdown::None;
            hovered_ocio_close_ = false;
            return true;
        }
        if (ocio_toggle_rect_.w > 0 && ocio_toggle_rect_.contains(x, y)) {
            if (cb_.on_ocio_toggle) cb_.on_ocio_toggle();
            return true;
        }
        for (int i = 0; i < 3; ++i) {
            if (ocio_row_rects_[i].w > 0 && ocio_row_rects_[i].contains(x, y)) {
                const OcioDropdown target = (i == 0) ? OcioDropdown::Input
                                          : (i == 1) ? OcioDropdown::Display
                                                     : OcioDropdown::View;
                ocio_dropdown_ = (ocio_dropdown_ == target) ? OcioDropdown::None : target;
                ocio_list_scroll_ = 0;
                hovered_ocio_item_ = -1;
                return true;
            }
        }
        ocio_dropdown_ = OcioDropdown::None;
        hovered_ocio_item_ = -1;
        return true;
    }

    if (ocio_open_ && ocio_dropdown_ != OcioDropdown::None) {
        ocio_dropdown_ = OcioDropdown::None;
        hovered_ocio_item_ = -1;
        return true;
    }

    if (info_open_ && info_panel_rect_.w > 0 && info_panel_rect_.contains(x, y)) {
        if (info_close_rect_.w > 0 && info_close_rect_.contains(x, y)) {
            info_open_ = false;
            hovered_info_close_ = false;
        }
        return true;
    }

    if (hist_open_ && hist_panel_rect_.w > 0 && hist_panel_rect_.contains(x, y)) {
        if (hist_close_rect_.w > 0 && hist_close_rect_.contains(x, y)) {
            hist_open_ = false;
            hovered_hist_close_ = false;
        }
        return true;
    }

    if (open_btn_rect_.w > 0 && open_btn_rect_.contains(x, y)) {
        if (cb_.on_open_file) cb_.on_open_file();
        return true;
    }

    const SideBtn side = hit_test_side_buttons(x, y, win_w, win_h);
    if (side == SideBtn::Prev) {
        if (cb_.on_prev_image) cb_.on_prev_image();
        return true;
    }
    if (side == SideBtn::Next) {
        if (cb_.on_next_image) cb_.on_next_image();
        return true;
    }

    if (bottom_visible_ && y >= win_h - kBarH) {
        const BottomBtn b = hit_test_bottom_buttons(x, y, win_w, win_h);
        switch (b) {
        case BottomBtn::Filename:
            info_open_ = !info_open_;
            if (info_open_) {
                left_visible_ = false;
                if (hovered_side_btn_ == SideBtn::Prev) hovered_side_btn_ = SideBtn::None;
            }
            break;
        case BottomBtn::Ocio:
            ocio_open_ = !ocio_open_;
            ocio_dropdown_ = OcioDropdown::None;
            ocio_list_scroll_ = 0;
            break;
        case BottomBtn::Histogram:
            hist_open_ = !hist_open_;
            break;
        case BottomBtn::FollowWindow:
            if (cb_.on_toggle_follow_window) cb_.on_toggle_follow_window();
            break;
        case BottomBtn::FitWindow:
            if (cb_.on_fit_window) cb_.on_fit_window();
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
            return false;
        }
        return true;
    }

    return false;
}

bool HudOverlay::on_mouse_up(int /*x*/, int /*y*/, int /*win_w*/, int /*win_h*/, int /*mods*/) {
    return false;
}

bool HudOverlay::on_mouse_wheel(int x, int y, int /*win_w*/, int /*win_h*/, int delta, int /*mods*/) {
    if (ocio_open_ && ocio_dropdown_ != OcioDropdown::None &&
        ocio_list_rect_.w > 0 && ocio_list_rect_.contains(x, y)) {
        if (ocio_list_max_scroll_ > 0) {
            const int step = (delta > 0) ? -36 : 36;
            ocio_list_scroll_ = std::clamp(ocio_list_scroll_ + step, 0, ocio_list_max_scroll_);
        }
        return true;
    }
    if (info_open_ && info_panel_rect_.w > 0 && info_panel_rect_.contains(x, y)) {
        if (info_max_scroll_ > 0) {
            const int step = (delta > 0) ? -36 : 36;
            info_scroll_y_ = std::clamp(info_scroll_y_ + step, 0, info_max_scroll_);
        }
        return true;
    }
    if (ocio_open_ && ocio_panel_rect_.w > 0 && ocio_panel_rect_.contains(x, y)) {
        return true;
    }
    return false;
}

bool HudOverlay::is_pointer_over_hud(int x, int y, int win_w, int win_h) const {
    if (top_visible_ && hit_test_top_buttons(x, y, win_w) != TopBtn::None) return true;
    if (ocio_open_ && ocio_dropdown_ != OcioDropdown::None && ocio_list_rect_.w > 0 && ocio_list_rect_.contains(x, y)) return true;
    if (info_open_ && info_panel_rect_.w > 0 && info_panel_rect_.contains(x, y)) return true;
    if (hist_open_ && hist_panel_rect_.w > 0 && hist_panel_rect_.contains(x, y)) return true;
    if (ocio_open_ && ocio_panel_rect_.w > 0 && ocio_panel_rect_.contains(x, y)) return true;
    if (open_btn_rect_.w > 0 && open_btn_rect_.contains(x, y)) return true;
    if (hit_test_side_buttons(x, y, win_w, win_h) != SideBtn::None) return true;
    if (bottom_visible_ && y >= win_h - kBarH) return true;
    return false;
}

bool HudOverlay::has_visible_content(const HudViewState& state) const {
    return !state.has_image || top_visible_ || left_visible_ || right_visible_ || bottom_visible_ ||
           (info_open_ && state.has_image) || (hist_open_ && state.has_image) ||
           (ocio_open_ && state.has_image);
}

void HudOverlay::draw_empty_prompt(int win_w, int win_h, const HudViewState& state) {
    open_btn_rect_ = {};
    if (state.has_image) {
        hovered_open_btn_ = false;
        return;
    }
    if (win_w < 180 || win_h < 100) return;

    constexpr int kOpenW = 132;
    constexpr int kOpenH = 36;
    const int cx = win_w / 2;
    const int cy = win_h / 2;
    open_btn_rect_ = {cx - kOpenW / 2, cy - kOpenH / 2 - 12, kOpenW, kOpenH};

    const float bg[4] = {1.0f, 1.0f, 1.0f, hovered_open_btn_ ? 0.16f : 0.09f};
    const float outline[4] = {1.0f, 1.0f, 1.0f, hovered_open_btn_ ? 0.30f : 0.18f};
    const float txt_col[4] = {1.0f, 1.0f, 1.0f, hovered_open_btn_ ? 0.98f : 0.90f};
    BUI_raster_widget(raster_,
                      static_cast<float>(open_btn_rect_.x), static_cast<float>(open_btn_rect_.y),
                      static_cast<float>(open_btn_rect_.w), static_cast<float>(open_btn_rect_.h),
                      6.0f, BUI_CORNER_ALL, bg, bg, outline, 1.0f, nullptr);
    draw_centered_text(raster_,
                       static_cast<float>(open_btn_rect_.x), static_cast<float>(open_btn_rect_.y),
                       static_cast<float>(open_btn_rect_.w), static_cast<float>(open_btn_rect_.h),
                       "Open Image", 10, BUI_FONT_BOLD, 13.0f, txt_col);

    const char* sub = "Drop an image here or press Ctrl+O";
    const int sub_len = static_cast<int>(std::strlen(sub));
    float sub_w = 0.0f;
    BUI_text_measure(nullptr, 0, 12.5f, sub, sub_len, &sub_w);
    const float sub_col[4] = {1.0f, 1.0f, 1.0f, 0.45f};
    BUI_raster_set_font(raster_, nullptr, 0);
    BUI_raster_text(raster_, static_cast<float>(cx) - sub_w * 0.5f,
                    static_cast<float>(open_btn_rect_.y + open_btn_rect_.h + 26),
                    sub, sub_len, 12.5f, sub_col);
}

void HudOverlay::draw_top_buttons(int win_w, const HudViewState& state) {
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
            if (state.is_maximized || state.is_fullscreen) {
                // Windows Restore icon (overlapping double-square, 10x10 footprint)
                BUI_raster_frame_rect(raster_, ix, iy + 2.0f, 8.0f, 8.0f, 1.0f, icon_col);
                BUI_raster_fill_rect(raster_, ix + 2.0f, iy, 8.0f, 1.0f, icon_col);
                BUI_raster_fill_rect(raster_, ix + 2.0f, iy + 1.0f, 1.0f, 1.0f, icon_col);
                BUI_raster_fill_rect(raster_, ix + 9.0f, iy + 1.0f, 1.0f, 7.0f, icon_col);
                BUI_raster_fill_rect(raster_, ix + 8.0f, iy + 7.0f, 1.0f, 1.0f, icon_col);
            } else {
                BUI_raster_frame_rect(raster_, ix, iy, 10.0f, 10.0f, 1.0f, icon_col);
            }
        } else if (b.id == TopBtn::Close) {
            BUI_raster_line(raster_, ix + 0.5f, iy + 0.5f, ix + 9.5f, iy + 9.5f, 1.25f, icon_col);
            BUI_raster_line(raster_, ix + 9.5f, iy + 0.5f, ix + 0.5f, iy + 9.5f, 1.25f, icon_col);
        }
    }
}

void HudOverlay::draw_side_pill_rect(SideBtn id, bool is_next, const RectI& r) {
    if (r.w <= 0 || r.h <= 0) return;

    const bool hov = (hovered_side_btn_ == id);
    const float bg[4] = {
        hov ? 0.16f : 0.08f,
        hov ? 0.16f : 0.08f,
        hov ? 0.18f : 0.09f,
        hov ? 0.84f : 0.62f,
    };
    const float outline[4] = {1.0f, 1.0f, 1.0f, hov ? 0.28f : 0.14f};
    const float icon_col[4] = {1.0f, 1.0f, 1.0f, hov ? 0.96f : 0.80f};

    BUI_raster_widget(raster_,
                      static_cast<float>(r.x), static_cast<float>(r.y),
                      static_cast<float>(r.w), static_cast<float>(r.h),
                      6.0f, BUI_CORNER_ALL, bg, bg, outline, 1.0f, nullptr);

    const float cx = r.x + r.w * 0.5f;
    const float cy = r.y + r.h * 0.5f;
    if (!is_next) {
        // Prev chevron '<'
        BUI_raster_line(raster_, cx + 3.0f, cy - 7.0f, cx - 3.5f, cy, 1.75f, icon_col);
        BUI_raster_line(raster_, cx - 3.5f, cy, cx + 3.0f, cy + 7.0f, 1.75f, icon_col);
    } else {
        // Next chevron '>'
        BUI_raster_line(raster_, cx - 3.0f, cy - 7.0f, cx + 3.5f, cy, 1.75f, icon_col);
        BUI_raster_line(raster_, cx + 3.5f, cy, cx - 3.0f, cy + 7.0f, 1.75f, icon_col);
    }
}

void HudOverlay::draw_side_buttons(int win_w, int win_h) {
    if (can_prev_ && left_visible_) {
        draw_side_pill_rect(SideBtn::Prev, false, compute_side_button(SideBtn::Prev, win_w, win_h));
    }
    if (can_next_ && right_visible_) {
        draw_side_pill_rect(SideBtn::Next, true, compute_side_button(SideBtn::Next, win_w, win_h));
    }
}

void HudOverlay::draw_info_panel(int win_w, int win_h, const HudViewState& state) {
    info_panel_rect_ = {};
    info_close_rect_ = {};
    if (!info_open_ || !state.has_image || state.info_sections.empty()) return;

    const int max_w = win_w - kInfoPanelMargin * 2;
    const int max_h = win_h - kBarH - kInfoPanelMargin * 2;
    if (max_w < 180 || max_h < 100) return;

    const int panel_w = std::min(kInfoPanelW, max_w);
    constexpr int kPadX = 16;
    constexpr int kHeaderH = 40;
    constexpr int kSecTitleH = 22;
    constexpr int kRowH = 21;
    constexpr int kSecGap = 10;
    constexpr int kPadBottom = 14;

    int content_h = kHeaderH + kPadBottom;
    for (size_t s = 0; s < state.info_sections.size(); ++s) {
        const auto& sec = state.info_sections[s];
        if (sec.rows.empty()) continue;
        if (s > 0) content_h += kSecGap;
        content_h += kSecTitleH + static_cast<int>(sec.rows.size()) * kRowH;
    }

    const int panel_h = std::min(content_h, max_h);
    info_max_scroll_ = std::max(0, content_h - panel_h);
    info_scroll_y_ = std::clamp(info_scroll_y_, 0, info_max_scroll_);
    const int panel_x = kInfoPanelMargin;
    const int panel_y = std::max(kInfoPanelMargin, win_h - kBarH - kInfoPanelMargin - panel_h);
    info_panel_rect_ = {panel_x, panel_y, panel_w, panel_h};

    const float bg[4] = {0.06f, 0.06f, 0.07f, 0.88f};
    const float outline[4] = {1.0f, 1.0f, 1.0f, 0.14f};
    const float white[4] = {1.0f, 1.0f, 1.0f, 0.94f};
    const float label_col[4] = {1.0f, 1.0f, 1.0f, 0.54f};
    const float sec_col[4] = {1.0f, 1.0f, 1.0f, 0.45f};
    const float div_col[4] = {1.0f, 1.0f, 1.0f, 0.09f};
    const float close_hov_bg[4] = {1.0f, 1.0f, 1.0f, 0.14f};

    BUI_raster_widget(raster_,
                      static_cast<float>(panel_x), static_cast<float>(panel_y),
                      static_cast<float>(panel_w), static_cast<float>(panel_h),
                      8.0f, BUI_CORNER_ALL, bg, bg, outline, 1.0f, nullptr);

    // Header: Details + close button
    BUI_raster_set_clip(raster_, panel_x + 1, panel_y + 1, panel_w - 2, panel_h - 2);
    BUI_raster_set_font(raster_, nullptr, BUI_FONT_BOLD);
    BUI_raster_text(raster_, static_cast<float>(panel_x + kPadX),
                    static_cast<float>(panel_y) + 25.0f, "Details", 7, 13.5f, white);

    constexpr int kCloseSz = 24;
    info_close_rect_ = {panel_x + panel_w - kPadX - kCloseSz + 4, panel_y + (kHeaderH - kCloseSz) / 2, kCloseSz, kCloseSz};
    if (hovered_info_close_) {
        BUI_raster_round_rect(raster_, static_cast<float>(info_close_rect_.x),
                              static_cast<float>(info_close_rect_.y),
                              static_cast<float>(info_close_rect_.w),
                              static_cast<float>(info_close_rect_.h), 4.0f, close_hov_bg);
    }
    {
        const float cx = info_close_rect_.x + info_close_rect_.w * 0.5f;
        const float cy = info_close_rect_.y + info_close_rect_.h * 0.5f;
        const float d = 4.0f;
        const float x_col[4] = {1.0f, 1.0f, 1.0f, hovered_info_close_ ? 0.96f : 0.68f};
        BUI_raster_line(raster_, cx - d, cy - d, cx + d, cy + d, 1.35f, x_col);
        BUI_raster_line(raster_, cx + d, cy - d, cx - d, cy + d, 1.35f, x_col);
    }

    // Header divider
    BUI_raster_fill_rect(raster_, static_cast<float>(panel_x + kPadX),
                         static_cast<float>(panel_y + kHeaderH - 1),
                         static_cast<float>(panel_w - kPadX * 2), 1.0f, div_col);

    // Clip scrollable body strictly below header
    const int body_y = panel_y + kHeaderH;
    const int body_h = std::max(0, panel_h - kHeaderH - 2);
    BUI_raster_set_clip(raster_, panel_x + 1, body_y, panel_w - 2, body_h);

    constexpr int kLabelColW = 80;
    const float val_x = static_cast<float>(panel_x + kPadX + kLabelColW);
    const float val_max_w = static_cast<float>(panel_w - kPadX * 2 - kLabelColW - (info_max_scroll_ > 0 ? 6 : 0));
    int cur_y = body_y + 4 - info_scroll_y_;

    for (size_t s = 0; s < state.info_sections.size(); ++s) {
        const auto& sec = state.info_sections[s];
        if (sec.rows.empty()) continue;

        if (s > 0) {
            BUI_raster_fill_rect(raster_, static_cast<float>(panel_x + kPadX),
                                 static_cast<float>(cur_y + 3),
                                 static_cast<float>(panel_w - kPadX * 2), 1.0f, div_col);
            cur_y += kSecGap;
        }

        BUI_raster_set_font(raster_, nullptr, BUI_FONT_BOLD);
        BUI_raster_text(raster_, static_cast<float>(panel_x + kPadX),
                        static_cast<float>(cur_y + 15), sec.title.c_str(),
                        static_cast<int>(sec.title.size()), 10.5f, sec_col);
        cur_y += kSecTitleH;

        BUI_raster_set_font(raster_, nullptr, 0);
        for (const auto& row : sec.rows) {
            const float ty = static_cast<float>(cur_y + 14);
            BUI_raster_text(raster_, static_cast<float>(panel_x + kPadX), ty,
                            row.label.c_str(), static_cast<int>(row.label.size()), 12.0f, label_col);

            const bool from_left = (row.label == "Folder");
            const std::string val = fit_text_ellipsis(row.value, 12.0f, 0, val_max_w, from_left);
            BUI_raster_text(raster_, val_x, ty, val.c_str(),
                            static_cast<int>(val.size()), 12.0f, white);
            cur_y += kRowH;
        }
    }

    // Subtle scrollbar thumb when content exceeds panel height
    if (info_max_scroll_ > 0 && body_h > 24) {
        const int track_h = body_h - 12;
        const float ratio = static_cast<float>(panel_h - kHeaderH) / static_cast<float>(content_h - kHeaderH);
        const float thumb_h = std::max(24.0f, track_h * ratio);
        const float t = static_cast<float>(info_scroll_y_) / static_cast<float>(info_max_scroll_);
        const float thumb_y = static_cast<float>(body_y + 6) + (track_h - thumb_h) * t;
        const float sb_col[4] = {1.0f, 1.0f, 1.0f, 0.24f};
        BUI_raster_round_rect(raster_, static_cast<float>(panel_x + panel_w - 7), thumb_y,
                              3.0f, thumb_h, 1.5f, sb_col);
    }

    BUI_raster_set_font(raster_, nullptr, 0);
    BUI_raster_set_clip(raster_, 0, 0, 0, 0);
}

void HudOverlay::draw_histogram_panel(int win_w, int win_h, const HudViewState& state) {
    hist_panel_rect_ = {};
    hist_close_rect_ = {};
    if (!hist_open_ || !state.has_image || !state.histogram.valid) return;

    const int max_w = win_w - kInfoPanelMargin * 2;
    const int max_h = win_h - kBarH - kInfoPanelMargin * 2;
    if (max_w < 160 || max_h < 100) return;

    constexpr int kHeaderPadX = 12;
    constexpr int kHeaderH = 34;
    constexpr int kHistPlotH = 112;

    const int panel_w = std::min(kHistPanelW, max_w);
    const int panel_h = std::min(kHeaderH + kHistPlotH, max_h);
    const int panel_x = win_w - kInfoPanelMargin - panel_w;
    const int panel_y = std::max(kInfoPanelMargin, win_h - kBarH - kInfoPanelMargin - panel_h);
    hist_panel_rect_ = {panel_x, panel_y, panel_w, panel_h};

    const float bg[4] = {0.06f, 0.06f, 0.07f, 0.88f};
    const float outline[4] = {1.0f, 1.0f, 1.0f, 0.14f};
    const float no_fill[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const float white[4] = {1.0f, 1.0f, 1.0f, 0.94f};
    const float div_col[4] = {1.0f, 1.0f, 1.0f, 0.09f};
    const float close_hov_bg[4] = {1.0f, 1.0f, 1.0f, 0.14f};
    const float grid_col[4] = {1.0f, 1.0f, 1.0f, 0.06f};
    constexpr float kRadius = 6.0f;

    BUI_raster_widget(raster_,
                      static_cast<float>(panel_x), static_cast<float>(panel_y),
                      static_cast<float>(panel_w), static_cast<float>(panel_h),
                      kRadius, BUI_CORNER_ALL, bg, bg, nullptr, 0.0f, nullptr);

    BUI_raster_set_clip(raster_, panel_x + 1, panel_y + 1, panel_w - 2, panel_h - 2);
    BUI_raster_set_font(raster_, nullptr, BUI_FONT_BOLD);
    BUI_raster_text(raster_, static_cast<float>(panel_x + kHeaderPadX),
                    static_cast<float>(panel_y) + 21.5f, "Histogram", 9, 13.0f, white);

    constexpr int kCloseSz = 22;
    hist_close_rect_ = {panel_x + panel_w - kHeaderPadX - kCloseSz + 4, panel_y + (kHeaderH - kCloseSz) / 2, kCloseSz, kCloseSz};
    if (hovered_hist_close_) {
        BUI_raster_round_rect(raster_, static_cast<float>(hist_close_rect_.x),
                              static_cast<float>(hist_close_rect_.y),
                              static_cast<float>(hist_close_rect_.w),
                              static_cast<float>(hist_close_rect_.h), 4.0f, close_hov_bg);
    }
    {
        const float cx = hist_close_rect_.x + hist_close_rect_.w * 0.5f;
        const float cy = hist_close_rect_.y + hist_close_rect_.h * 0.5f;
        const float d = 3.8f;
        const float x_col[4] = {1.0f, 1.0f, 1.0f, hovered_hist_close_ ? 0.96f : 0.68f};
        BUI_raster_line(raster_, cx - d, cy - d, cx + d, cy + d, 1.35f, x_col);
        BUI_raster_line(raster_, cx + d, cy - d, cx - d, cy + d, 1.35f, x_col);
    }

    BUI_raster_fill_rect(raster_, static_cast<float>(panel_x + 1),
                         static_cast<float>(panel_y + kHeaderH - 1),
                         static_cast<float>(panel_w - 2), 1.0f, div_col);

    // Full-bleed histogram plot (zero inner padding)
    const float px0 = static_cast<float>(panel_x + 1);
    const float py0 = static_cast<float>(panel_y + kHeaderH);
    const float pw = std::max(1.0f, static_cast<float>(panel_w - 2));
    const float ph = std::max(1.0f, static_cast<float>(panel_h - kHeaderH - 1));
    const float base_y = py0 + ph;

    for (int g = 1; g <= 3; ++g) {
        const float gx = std::floor(px0 + pw * (static_cast<float>(g) * 0.25f));
        BUI_raster_fill_rect(raster_, gx, py0, 1.0f, ph, grid_col);
    }

    const int cols = std::max(1, static_cast<int>(pw));
    const float r_fill[4] = {0.95f, 0.24f, 0.24f, 0.28f};
    const float g_fill[4] = {0.22f, 0.85f, 0.34f, 0.28f};
    const float b_fill[4] = {0.24f, 0.56f, 1.00f, 0.30f};
    const float r_line[4] = {0.98f, 0.32f, 0.32f, 0.90f};
    const float g_line[4] = {0.28f, 0.90f, 0.40f, 0.90f};
    const float b_line[4] = {0.34f, 0.66f, 1.00f, 0.92f};

    auto sample_col = [](const float bins[256], int col, int num_cols) -> float {
        const int b0 = (col * 256) / num_cols;
        const int b1 = std::max(b0 + 1, ((col + 1) * 256) / num_cols);
        float m = 0.0f;
        for (int b = b0; b < b1 && b < 256; ++b) {
            if (bins[b] > m) m = bins[b];
        }
        return m;
    };

    auto corner_cut = [&](int col) -> float {
        const float edge_dist = static_cast<float>(std::min(col, cols - 1 - col));
        if (edge_dist >= kRadius) return 0.0f;
        const float dx = kRadius - edge_dist;
        return std::max(0.0f, kRadius - std::sqrt(std::max(0.0f, kRadius * kRadius - dx * dx)));
    };

    for (int c = 0; c < cols; ++c) {
        const float x = px0 + static_cast<float>(c);
        const float cut = corner_cut(c);
        const float col_base = base_y - cut;
        const float hr = std::max(0.0f, sample_col(state.histogram.r, c, cols) * ph - cut);
        const float hg = std::max(0.0f, sample_col(state.histogram.g, c, cols) * ph - cut);
        const float hb = std::max(0.0f, sample_col(state.histogram.b, c, cols) * ph - cut);
        if (hr > 0.5f) BUI_raster_fill_rect(raster_, x, col_base - hr, 1.0f, hr, r_fill);
        if (hg > 0.5f) BUI_raster_fill_rect(raster_, x, col_base - hg, 1.0f, hg, g_fill);
        if (hb > 0.5f) BUI_raster_fill_rect(raster_, x, col_base - hb, 1.0f, hb, b_fill);
    }

    auto draw_curve = [&](const float bins[256], const float col[4]) {
        float prev_x = px0;
        float prev_y = std::min(base_y - corner_cut(0), base_y - sample_col(bins, 0, cols) * ph);
        for (int c = 1; c < cols; ++c) {
            const float cx = px0 + static_cast<float>(c);
            const float cy = std::min(base_y - corner_cut(c), base_y - sample_col(bins, c, cols) * ph);
            BUI_raster_line(raster_, prev_x, prev_y, cx, cy, 1.25f, col);
            prev_x = cx;
            prev_y = cy;
        }
    };
    draw_curve(state.histogram.r, r_line);
    draw_curve(state.histogram.g, g_line);
    draw_curve(state.histogram.b, b_line);

    BUI_raster_set_clip(raster_, 0, 0, 0, 0);
    BUI_raster_widget(raster_,
                      static_cast<float>(panel_x), static_cast<float>(panel_y),
                      static_cast<float>(panel_w), static_cast<float>(panel_h),
                      kRadius, BUI_CORNER_ALL, no_fill, no_fill, outline, 1.0f, nullptr);
    BUI_raster_set_font(raster_, nullptr, 0);
}

void HudOverlay::draw_ocio_panel(int win_w, int win_h, const HudViewState& state) {
    ocio_panel_rect_ = {};
    ocio_close_rect_ = {};
    ocio_toggle_rect_ = {};
    ocio_row_rects_[0] = {};
    ocio_row_rects_[1] = {};
    ocio_row_rects_[2] = {};
    ocio_list_rect_ = {};
    ocio_list_items_.clear();
    ocio_list_max_scroll_ = 0;
    if (!ocio_open_ || !state.has_image) return;

    const int anchor_bottom = (hist_open_ && hist_panel_rect_.w > 0)
                                  ? (hist_panel_rect_.y - 10)
                                  : (win_h - kBarH - kInfoPanelMargin);
    const int max_w = win_w - kInfoPanelMargin * 2;
    const int max_h = anchor_bottom - kInfoPanelMargin;
    if (max_w < 180 || max_h < 100) return;

    constexpr int kPadX = 12;
    constexpr int kHeaderH = 34;
    constexpr int kRowH = 26;
    constexpr int kRowGap = 8;
    constexpr int kPadTop = 10;
    constexpr int kPadBottom = 12;
    constexpr float kRadius = 6.0f;

    const std::vector<std::string>* active_list = nullptr;
    std::string active_val;
    int active_row_idx = -1;
    if (state.ocio.available) {
        if (ocio_dropdown_ == OcioDropdown::Input) {
            active_list = &state.ocio.input_spaces;
            active_val = state.ocio.input_space;
            active_row_idx = 0;
        } else if (ocio_dropdown_ == OcioDropdown::Display) {
            active_list = &state.ocio.displays;
            active_val = state.ocio.display;
            active_row_idx = 1;
        } else if (ocio_dropdown_ == OcioDropdown::View) {
            active_list = &state.ocio.views;
            active_val = state.ocio.view;
            active_row_idx = 2;
        }
    }

    const int base_h = kHeaderH + kPadTop + 3 * kRowH + 2 * kRowGap + kPadBottom;
    const int panel_w = std::min(kHistPanelW, max_w);
    const int panel_h = std::min(base_h, max_h);
    const int panel_x = win_w - kInfoPanelMargin - panel_w;
    const int panel_y = std::max(kInfoPanelMargin, anchor_bottom - panel_h);
    ocio_panel_rect_ = {panel_x, panel_y, panel_w, panel_h};

    const float bg[4] = {0.06f, 0.06f, 0.07f, 0.88f};
    const float outline[4] = {1.0f, 1.0f, 1.0f, 0.14f};
    const float white[4] = {1.0f, 1.0f, 1.0f, 0.94f};
    const float label_col[4] = {1.0f, 1.0f, 1.0f, 0.54f};
    const float div_col[4] = {1.0f, 1.0f, 1.0f, 0.09f};
    const float close_hov_bg[4] = {1.0f, 1.0f, 1.0f, 0.14f};

    BUI_raster_widget(raster_,
                      static_cast<float>(panel_x), static_cast<float>(panel_y),
                      static_cast<float>(panel_w), static_cast<float>(panel_h),
                      kRadius, BUI_CORNER_ALL, bg, bg, outline, 1.0f, nullptr);

    BUI_raster_set_clip(raster_, panel_x + 1, panel_y + 1, panel_w - 2, panel_h - 2);
    BUI_raster_set_font(raster_, nullptr, BUI_FONT_BOLD);
    BUI_raster_text(raster_, static_cast<float>(panel_x + kPadX),
                    static_cast<float>(panel_y) + 21.5f, "OCIO", 4, 13.0f, white);

    constexpr int kCloseSz = 22;
    ocio_close_rect_ = {panel_x + panel_w - kPadX - kCloseSz + 4, panel_y + (kHeaderH - kCloseSz) / 2, kCloseSz, kCloseSz};
    if (hovered_ocio_close_) {
        BUI_raster_round_rect(raster_, static_cast<float>(ocio_close_rect_.x),
                              static_cast<float>(ocio_close_rect_.y),
                              static_cast<float>(ocio_close_rect_.w),
                              static_cast<float>(ocio_close_rect_.h), 4.0f, close_hov_bg);
    }
    {
        const float cx = ocio_close_rect_.x + ocio_close_rect_.w * 0.5f;
        const float cy = ocio_close_rect_.y + ocio_close_rect_.h * 0.5f;
        const float d = 3.8f;
        const float x_col[4] = {1.0f, 1.0f, 1.0f, hovered_ocio_close_ ? 0.96f : 0.68f};
        BUI_raster_line(raster_, cx - d, cy - d, cx + d, cy + d, 1.35f, x_col);
        BUI_raster_line(raster_, cx + d, cy - d, cx - d, cy + d, 1.35f, x_col);
    }

    // ON / OFF toggle pill in header
    {
        constexpr int kTogW = 39;
        constexpr int kTogH = 20;
        ocio_toggle_rect_ = {ocio_close_rect_.x - 8 - kTogW, panel_y + (kHeaderH - kTogH) / 2, kTogW, kTogH};
        const bool on = state.ocio.enabled;
        const float tog_bg[4] = {
            on ? 0.20f : 1.0f,
            on ? 0.68f : 1.0f,
            on ? 0.42f : 1.0f,
            on ? (hovered_ocio_toggle_ ? 0.46f : 0.34f) : (hovered_ocio_toggle_ ? 0.16f : 0.08f)
        };
        const float tog_out[4] = {
            on ? 0.30f : 1.0f,
            on ? 0.85f : 1.0f,
            on ? 0.55f : 1.0f,
            on ? 0.55f : 0.18f
        };
        BUI_raster_widget(raster_,
                          static_cast<float>(ocio_toggle_rect_.x), static_cast<float>(ocio_toggle_rect_.y),
                          static_cast<float>(ocio_toggle_rect_.w), static_cast<float>(ocio_toggle_rect_.h),
                          4.0f, BUI_CORNER_ALL, tog_bg, tog_bg, tog_out, 1.0f, nullptr);
        const char* tlbl = on ? "ON" : "OFF";
        const int tlen = on ? 2 : 3;
        const float tcol[4] = {1.0f, 1.0f, 1.0f, on ? 0.96f : 0.62f};
        draw_centered_text(raster_,
                           static_cast<float>(ocio_toggle_rect_.x),
                           static_cast<float>(ocio_toggle_rect_.y),
                           static_cast<float>(ocio_toggle_rect_.w),
                           static_cast<float>(ocio_toggle_rect_.h),
                           tlbl, tlen, BUI_FONT_BOLD, 10.5f, tcol);
    }

    BUI_raster_fill_rect(raster_, static_cast<float>(panel_x + 1),
                         static_cast<float>(panel_y + kHeaderH - 1),
                         static_cast<float>(panel_w - 2), 1.0f, div_col);

    if (!state.ocio.available) {
        BUI_raster_set_font(raster_, nullptr, 0);
        BUI_raster_text(raster_, static_cast<float>(panel_x + kPadX),
                        static_cast<float>(panel_y + kHeaderH + 24), "OCIO unavailable", 16, 12.0f, label_col);
        BUI_raster_set_clip(raster_, 0, 0, 0, 0);
        return;
    }

    constexpr int kLabelW = 54;
    const int sel_x = panel_x + kPadX + kLabelW;
    const int sel_w = panel_w - kPadX * 2 - kLabelW;
    const char* row_labels[3] = {"Input", "Display", "View"};
    const std::string row_vals[3] = {state.ocio.input_space, state.ocio.display, state.ocio.view};
    int cur_y = panel_y + kHeaderH + kPadTop;

    const bool has_popup = (active_row_idx >= 0 && active_list && !active_list->empty());
    BUI_raster_set_font(raster_, nullptr, 0);
    for (int i = 0; i < 3; ++i) {
        ocio_row_rects_[i] = {sel_x, cur_y, sel_w, kRowH};
        const bool expanded = (has_popup && active_row_idx == i);
        const bool hov = (hovered_ocio_row_ == i);

        BUI_raster_text(raster_, static_cast<float>(panel_x + kPadX),
                        static_cast<float>(cur_y) + kRowH * 0.5f + 4.0f,
                        row_labels[i], static_cast<int>(std::strlen(row_labels[i])), 12.0f, label_col);

        const float sbg[4] = {1.0f, 1.0f, 1.0f, expanded ? 0.14f : (hov ? 0.11f : 0.06f)};
        const float sout[4] = {1.0f, 1.0f, 1.0f, expanded ? 0.28f : 0.14f};
        BUI_raster_widget(raster_, static_cast<float>(sel_x), static_cast<float>(cur_y),
                          static_cast<float>(sel_w), static_cast<float>(kRowH),
                          4.0f, BUI_CORNER_ALL, sbg, sbg, sout, 1.0f, nullptr);

        const std::string disp_val = fit_text_ellipsis(row_vals[i], 11.5f, 0, static_cast<float>(sel_w - 24), false);
        BUI_raster_text(raster_, static_cast<float>(sel_x + 8),
                        static_cast<float>(cur_y) + kRowH * 0.5f + 4.0f,
                        disp_val.c_str(), static_cast<int>(disp_val.size()), 11.5f, white);

        // Small chevron on right of selector
        const float chx = static_cast<float>(sel_x + sel_w - 11);
        const float chy = static_cast<float>(cur_y) + kRowH * 0.5f;
        const float ch_col[4] = {1.0f, 1.0f, 1.0f, 0.55f};
        if (expanded) {
            BUI_raster_line(raster_, chx - 3.0f, chy + 1.5f, chx, chy - 1.5f, 1.25f, ch_col);
            BUI_raster_line(raster_, chx, chy - 1.5f, chx + 3.0f, chy + 1.5f, 1.25f, ch_col);
        } else {
            BUI_raster_line(raster_, chx - 3.0f, chy - 1.5f, chx, chy + 1.5f, 1.25f, ch_col);
            BUI_raster_line(raster_, chx, chy + 1.5f, chx + 3.0f, chy - 1.5f, 1.25f, ch_col);
        }

        cur_y += kRowH + kRowGap;
    }

    // Release panel clip before drawing floating popup menu
    BUI_raster_set_clip(raster_, 0, 0, 0, 0);

    if (has_popup) {
        ocio_list_items_ = *active_list;
        const RectI& anchor = ocio_row_rects_[active_row_idx];
        constexpr int kPopupGap = 4;
        constexpr int kMaxPopupH = 216 + kOcioListPadY * 2;
        const int full_content_h = static_cast<int>(ocio_list_items_.size()) * kOcioItemH;
        const int full_popup_h = full_content_h + kOcioListPadY * 2;
        const int space_above = std::max(0, anchor.y - kPopupGap - kInfoPanelMargin);
        const int space_below = std::max(0, (win_h - kBarH - kInfoPanelMargin) - (anchor.y + anchor.h + kPopupGap));

        const bool place_above = (space_above >= std::min(full_popup_h, kMaxPopupH)) || (space_above >= space_below);
        const int avail_h = place_above ? space_above : space_below;
        const int popup_h = std::min(full_popup_h, std::min(kMaxPopupH, avail_h));
        if (popup_h >= kOcioItemH + kOcioListPadY * 2) {
            const int popup_w = panel_w - kPadX * 2;
            const int popup_x = panel_x + kPadX;
            const int popup_y = place_above ? (anchor.y - kPopupGap - popup_h)
                                            : (anchor.y + anchor.h + kPopupGap);
            ocio_list_rect_ = {popup_x, popup_y, popup_w, popup_h};
            const int inner_h = popup_h - kOcioListPadY * 2;
            ocio_list_max_scroll_ = std::max(0, full_content_h - inner_h);
            ocio_list_scroll_ = std::clamp(ocio_list_scroll_, 0, ocio_list_max_scroll_);

            // Soft drop shadow + elevated popup container
            const float shadow[4] = {0.0f, 0.0f, 0.0f, 0.45f};
            BUI_raster_round_rect(raster_, static_cast<float>(popup_x - 2), static_cast<float>(popup_y + 2),
                                  static_cast<float>(popup_w + 4), static_cast<float>(popup_h + 4), 8.0f, shadow);
            const float lbg[4] = {0.08f, 0.08f, 0.095f, 0.96f};
            const float lout[4] = {1.0f, 1.0f, 1.0f, 0.20f};
            BUI_raster_widget(raster_, static_cast<float>(popup_x), static_cast<float>(popup_y),
                              static_cast<float>(popup_w), static_cast<float>(popup_h),
                              kRadius, BUI_CORNER_ALL, lbg, lbg, lout, 1.0f, nullptr);

            BUI_raster_set_clip(raster_, popup_x + 1, popup_y + kOcioListPadY,
                                popup_w - 2, inner_h);
            const float item_max_w = static_cast<float>(popup_w - 16 - (ocio_list_max_scroll_ > 0 ? 6 : 0));
            for (int k = 0; k < static_cast<int>(ocio_list_items_.size()); ++k) {
                const int iy = popup_y + kOcioListPadY + k * kOcioItemH - ocio_list_scroll_;
                if (iy + kOcioItemH < popup_y + kOcioListPadY || iy > popup_y + popup_h - kOcioListPadY) continue;
                const bool is_cur = (ocio_list_items_[static_cast<size_t>(k)] == active_val);
                const bool is_hov = (hovered_ocio_item_ == k);
                if (is_cur || is_hov) {
                    const float ibg[4] = {1.0f, 1.0f, 1.0f, is_cur ? 0.18f : 0.10f};
                    BUI_raster_fill_rect(raster_, static_cast<float>(popup_x + 1), static_cast<float>(iy),
                                         static_cast<float>(popup_w - 2), static_cast<float>(kOcioItemH), ibg);
                }
                const std::string item_txt = fit_text_ellipsis(ocio_list_items_[static_cast<size_t>(k)], 11.5f,
                                                               is_cur ? BUI_FONT_BOLD : 0, item_max_w, false);
                BUI_raster_set_font(raster_, nullptr, is_cur ? BUI_FONT_BOLD : 0);
                const float icol[4] = {1.0f, 1.0f, 1.0f, is_cur ? 0.98f : 0.82f};
                BUI_raster_text(raster_, static_cast<float>(popup_x + 8),
                                static_cast<float>(iy) + kOcioItemH * 0.5f + 4.0f,
                                item_txt.c_str(), static_cast<int>(item_txt.size()), 11.5f, icol);
            }
            BUI_raster_set_font(raster_, nullptr, 0);

            if (ocio_list_max_scroll_ > 0 && inner_h > 20) {
                const int track_h = inner_h - 4;
                const float ratio = static_cast<float>(inner_h) / static_cast<float>(full_content_h);
                const float thumb_h = std::max(18.0f, track_h * ratio);
                const float t = static_cast<float>(ocio_list_scroll_) / static_cast<float>(ocio_list_max_scroll_);
                const float thumb_y = static_cast<float>(popup_y + kOcioListPadY + 2) + (track_h - thumb_h) * t;
                const float sb_col[4] = {1.0f, 1.0f, 1.0f, 0.28f};
                BUI_raster_round_rect(raster_, static_cast<float>(popup_x + popup_w - 6),
                                      thumb_y, 3.0f, thumb_h, 1.5f, sb_col);
            }
            BUI_raster_set_clip(raster_, 0, 0, 0, 0);
        }
    }

    BUI_raster_set_font(raster_, nullptr, 0);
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

    // --- Left: File name + metadata (Format | Bit depth | Dimensions | File size) ---
    if (!state.filename.empty() && L.filename_area.w > 24) {
        BUI_raster_set_font(raster_, nullptr, 0);
        const float bar_mid_y = static_cast<float>(L.bar.y) + kBarH * 0.5f;
        const float fn_font_sz = 13.5f;
        const float meta_font_sz = 12.5f;
        const float fn_text_y = bar_mid_y + 4.5f;
        const float meta_text_y = bar_mid_y + 4.5f;
        const float sep_col[4] = {1.0f, 1.0f, 1.0f, 0.22f};
        const float no_fill[4] = {0.0f, 0.0f, 0.0f, 0.0f};

        const bool has_meta = state.has_image && state.img_width > 0 && state.img_height > 0;
        std::string fmt_str = strip_bit_depth_suffix(state.format_name);
        std::string depth_str;
        std::string dim_str;
        std::string size_str;
        if (has_meta) {
            depth_str = format_bit_depth(state.bit_depth, state.is_float);
            char dim_buf[48];
            std::snprintf(dim_buf, sizeof(dim_buf), "%d x %d", state.img_width, state.img_height);
            dim_str = dim_buf;
            if (state.file_size > 0) {
                size_str = format_file_size(state.file_size);
            }
        }

        auto measure_w = [](const std::string& s, float sz) -> float {
            if (s.empty()) return 0.0f;
            float w = 0.0f;
            BUI_text_measure(nullptr, 0, sz, s.c_str(), static_cast<int>(s.size()), &w);
            return w;
        };

        constexpr float kSepPad = 12.0f;
        constexpr float kSepW = 1.0f;
        constexpr float kIconSz = 13.0f;
        constexpr float kIconGap = 6.0f;

        const float fn_full_w = measure_w(state.filename, fn_font_sz);
        const float fmt_w = measure_w(fmt_str, meta_font_sz);
        const float depth_w = measure_w(depth_str, meta_font_sz);
        const float dim_w = measure_w(dim_str, meta_font_sz);
        const float size_w = measure_w(size_str, meta_font_sz);

        const float item_fmt_w = (has_meta && !fmt_str.empty()) ? (kSepPad + kSepW + kSepPad + fmt_w) : 0.0f;
        const float item_depth_w = (has_meta && !depth_str.empty()) ? (kSepPad + kSepW + kSepPad + depth_w) : 0.0f;
        const float item_dim_w = (has_meta && !dim_str.empty()) ? (kSepPad + kSepW + kSepPad + kIconSz + kIconGap + dim_w) : 0.0f;
        const float item_size_w = (has_meta && !size_str.empty()) ? (kSepPad + kSepW + kSepPad + kIconSz + kIconGap + size_w) : 0.0f;

        const float avail_w = static_cast<float>(L.filename_area.w);
        const float min_fn_w = std::min(fn_full_w, 80.0f);

        // Progressively fit as many brief info items as space allows alongside the filename.
        float fit_meta_w = 0.0f;
        bool show_fmt = false, show_depth = false, show_dim = false, show_size = false;
        if (item_fmt_w > 0.0f && min_fn_w + fit_meta_w + item_fmt_w <= avail_w) {
            show_fmt = true;
            fit_meta_w += item_fmt_w;
        }
        if (item_depth_w > 0.0f && min_fn_w + fit_meta_w + item_depth_w <= avail_w) {
            show_depth = true;
            fit_meta_w += item_depth_w;
        }
        if (item_dim_w > 0.0f && min_fn_w + fit_meta_w + item_dim_w <= avail_w) {
            show_dim = true;
            fit_meta_w += item_dim_w;
        }
        if (item_size_w > 0.0f && min_fn_w + fit_meta_w + item_size_w <= avail_w) {
            show_size = true;
            fit_meta_w += item_size_w;
        }

        const float fn_max_w = std::min(fn_full_w, std::max(0.0f, avail_w - fit_meta_w));
        const std::string fn_display = (fn_full_w > fn_max_w + 0.5f)
                                           ? fit_text_ellipsis(state.filename, fn_font_sz, 0, fn_max_w, false)
                                           : state.filename;
        const float fn_actual_w = std::min(fn_max_w, measure_w(fn_display, fn_font_sz));

        // Clickable filename button (toggles left-side full metadata panel)
        const int fn_draw_w = static_cast<int>(std::ceil(fn_actual_w));
        filename_btn_rect_ = {L.filename_area.x - 6, L.bar.y + (kBarH - 28) / 2, fn_draw_w + 12, 28};
        const bool fn_hov = (hovered_bottom_btn_ == BottomBtn::Filename);
        if (info_open_ || fn_hov) {
            const float fn_bg[4] = {1.0f, 1.0f, 1.0f, fn_hov ? 0.14f : 0.10f};
            BUI_raster_round_rect(raster_, static_cast<float>(filename_btn_rect_.x),
                                  static_cast<float>(filename_btn_rect_.y),
                                  static_cast<float>(filename_btn_rect_.w),
                                  static_cast<float>(filename_btn_rect_.h), 4.0f, fn_bg);
        }

        // Draw filename
        BUI_raster_set_clip(raster_, L.filename_area.x, L.filename_area.y,
                            L.filename_area.w, L.filename_area.h);
        BUI_raster_text(raster_, static_cast<float>(L.filename_area.x), fn_text_y,
                        fn_display.c_str(), static_cast<int>(fn_display.size()), fn_font_sz, white);

        if (show_fmt || show_depth || show_dim || show_size) {
            float cur_x = static_cast<float>(L.filename_area.x) + static_cast<float>(fn_draw_w);
            const float sep_y = std::floor(bar_mid_y - 7.0f);
            const float icon_y = std::floor(bar_mid_y - kIconSz * 0.5f);

            auto draw_sep = [&]() {
                cur_x += kSepPad;
                BUI_raster_fill_rect(raster_, std::floor(cur_x), sep_y, kSepW, 14.0f, sep_col);
                cur_x += kSepW + kSepPad;
            };

            // Format (e.g. JPG, PNG, EXR, AVIF)
            if (show_fmt) {
                draw_sep();
                BUI_raster_text(raster_, cur_x, meta_text_y,
                                fmt_str.c_str(), static_cast<int>(fmt_str.size()), meta_font_sz, white_dim);
                cur_x += fmt_w;
            }

            // Bit depth (e.g. 8-bit, 10-bit, 16-bit, 16F, 32F)
            if (show_depth) {
                draw_sep();
                BUI_raster_text(raster_, cur_x, meta_text_y,
                                depth_str.c_str(), static_cast<int>(depth_str.size()), meta_font_sz, white_dim);
                cur_x += depth_w;
            }

            // Dimensions (nested-squares icon + W x H)
            if (show_dim) {
                draw_sep();
                const float ix = std::floor(cur_x);
                BUI_raster_widget(raster_, ix, icon_y, 13.0f, 13.0f, 2.0f, BUI_CORNER_ALL,
                                  no_fill, no_fill, white_dim, 1.2f, nullptr);
                BUI_raster_widget(raster_, ix + 4.0f, icon_y + 4.0f, 9.0f, 9.0f, 1.5f, BUI_CORNER_ALL,
                                  no_fill, no_fill, white_dim, 1.2f, nullptr);
                BUI_raster_widget(raster_, ix + 8.0f, icon_y + 8.0f, 5.0f, 5.0f, 1.0f, BUI_CORNER_ALL,
                                  no_fill, no_fill, white_dim, 1.2f, nullptr);
                cur_x += kIconSz + kIconGap;
                BUI_raster_text(raster_, cur_x, meta_text_y,
                                dim_str.c_str(), static_cast<int>(dim_str.size()), meta_font_sz, white_dim);
                cur_x += dim_w;
            }

            // File size (floppy disk icon + size)
            if (show_size) {
                draw_sep();
                const float ix = std::floor(cur_x);
                const float iy = icon_y;
                const float st = 1.2f;
                // Outer chamfered floppy outline
                BUI_raster_fill_rect(raster_, ix, iy, 9.5f, st, white_dim);                // top
                BUI_raster_fill_rect(raster_, ix, iy, st, 13.0f, white_dim);               // left
                BUI_raster_fill_rect(raster_, ix, iy + 13.0f - st, 13.0f, st, white_dim);  // bottom
                BUI_raster_fill_rect(raster_, ix + 13.0f - st, iy + 3.5f, st, 9.5f, white_dim); // right
                BUI_raster_line(raster_, ix + 9.2f, iy + 0.5f, ix + 12.5f, iy + 3.8f, 1.25f, white_dim);
                // Top shutter
                BUI_raster_fill_rect(raster_, ix + 3.0f, iy, st, 4.5f, white_dim);
                BUI_raster_fill_rect(raster_, ix + 8.0f, iy, st, 4.5f, white_dim);
                BUI_raster_fill_rect(raster_, ix + 3.0f, iy + 4.0f, 6.2f, st, white_dim);
                BUI_raster_fill_rect(raster_, ix + 6.2f, iy + 1.5f, st, 2.0f, white_dim);
                // Bottom label
                BUI_raster_fill_rect(raster_, ix + 3.0f, iy + 7.5f, 7.0f, st, white_dim);
                BUI_raster_fill_rect(raster_, ix + 3.0f, iy + 7.5f, st, 5.0f, white_dim);
                BUI_raster_fill_rect(raster_, ix + 9.0f, iy + 7.5f, st, 5.0f, white_dim);
                cur_x += kIconSz + kIconGap;
                BUI_raster_text(raster_, cur_x, meta_text_y,
                                size_str.c_str(), static_cast<int>(size_str.size()), meta_font_sz, white_dim);
            }
        }

        BUI_raster_set_clip(raster_, 0, 0, 0, 0);
    }

    // --- Right: OCIO toggle button ---
    {
        const RectI& r = L.ocio_btn;
        const bool hov = (hovered_bottom_btn_ == BottomBtn::Ocio);
        if (ocio_open_ || hov) {
            const float obg[4] = {1.0f, 1.0f, 1.0f, hov ? 0.14f : 0.10f};
            BUI_raster_round_rect(raster_, static_cast<float>(r.x), static_cast<float>(r.y),
                                  static_cast<float>(r.w), static_cast<float>(r.h), 4.0f, obg);
        }
        const bool active = state.ocio.enabled;
        const int flags = BUI_FONT_BOLD;
        const float fsz = 11.5f;
        const float x_off = active ? 3.0f : 0.0f;
        draw_centered_text(raster_, static_cast<float>(r.x), static_cast<float>(r.y),
                           static_cast<float>(r.w), static_cast<float>(r.h),
                           "OCIO", 4, flags, fsz, (ocio_open_ || hov || active) ? white : white_dim, x_off);
        if (active) {
            float tw = 0.0f;
            BUI_text_measure(nullptr, flags, fsz, "OCIO", 4, &tw);
            const float tx = r.x + (r.w - tw) * 0.5f + x_off;
            const float dot_col[4] = {0.28f, 0.88f, 0.50f, 0.95f};
            BUI_raster_round_rect(raster_, tx - 7.0f, r.y + r.h * 0.5f - 2.0f, 4.0f, 4.0f, 2.0f, dot_col);
        }
    }

    // --- Right: Histogram toggle button ---
    {
        const RectI& r = L.hist_btn;
        const bool hov = (hovered_bottom_btn_ == BottomBtn::Histogram);
        if (hist_open_ || hov) {
            const float hbg[4] = {1.0f, 1.0f, 1.0f, hov ? 0.14f : 0.10f};
            BUI_raster_round_rect(raster_, static_cast<float>(r.x), static_cast<float>(r.y),
                                  static_cast<float>(r.w), static_cast<float>(r.h), 4.0f, hbg);
        }
        const float* col = (hist_open_ || hov) ? white : white_dim;
        const float iw = 16.0f;
        const float ih = 13.0f;
        const float bx = std::floor(r.x + (r.w - iw) * 0.5f);
        const float by = std::floor(r.y + (r.h - ih) * 0.5f);
        const float base = by + ih;
        // Baseline + 5-bar histogram silhouette
        BUI_raster_fill_rect(raster_, bx, base - 1.25f, iw, 1.25f, col);
        const float heights[5] = {4.0f, 9.0f, 12.0f, 7.0f, 5.0f};
        for (int i = 0; i < 5; ++i) {
            const float x = bx + 1.0f + i * 3.0f;
            BUI_raster_fill_rect(raster_, x, base - heights[i], 2.0f, heights[i] - 1.0f, col);
        }
    }

    // --- Right: Compact dark-mode RGBA segmented switch ---
    {
        const float pill_bg[4] = {1.0f, 1.0f, 1.0f, 0.06f};
        const float pill_outline[4] = {1.0f, 1.0f, 1.0f, 0.14f};
        const float active_bg[4] = {1.0f, 1.0f, 1.0f, 0.22f};
        const float active_outline[4] = {1.0f, 1.0f, 1.0f, 0.28f};
        const float seg_hover_bg[4] = {1.0f, 1.0f, 1.0f, 0.10f};
        const float inactive_text[4] = {1.0f, 1.0f, 1.0f, 0.62f};
        const float active_text[4] = {1.0f, 1.0f, 1.0f, 0.96f};
        const float divider[4] = {1.0f, 1.0f, 1.0f, 0.12f};

        BUI_raster_widget(raster_,
                          static_cast<float>(L.ch_group.x), static_cast<float>(L.ch_group.y),
                          static_cast<float>(L.ch_group.w), static_cast<float>(L.ch_group.h),
                          4.0f, BUI_CORNER_ALL, pill_bg, pill_bg, pill_outline, 1.0f, nullptr);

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
                                  4.0f, corners, active_bg, active_bg, active_outline, 1.0f, nullptr);
            } else if (hov) {
                BUI_raster_widget(raster_,
                                  static_cast<float>(r.x), static_cast<float>(r.y),
                                  static_cast<float>(r.w), static_cast<float>(r.h),
                                  4.0f, corners, seg_hover_bg, seg_hover_bg, nullptr, 0.0f, nullptr);
            }

            if (i > 0 && !active && state.channel != kModes[i - 1]) {
                BUI_raster_fill_rect(raster_, static_cast<float>(r.x),
                                     static_cast<float>(r.y + 6), 1.0f,
                                     static_cast<float>(r.h - 12), divider);
            }

            const char* lbl = kLabels[i];
            const int len = static_cast<int>(std::strlen(lbl));
            const int font_flags = active ? BUI_FONT_BOLD : 0;
            const float font_sz = 11.5f;
            draw_centered_text(raster_, static_cast<float>(r.x), static_cast<float>(r.y),
                               static_cast<float>(r.w), static_cast<float>(r.h),
                               lbl, len, font_flags, font_sz,
                               active ? active_text : (hov ? white : inactive_text));
        }
        BUI_raster_set_font(raster_, nullptr, 0);
    }

    // --- Right: Window Follow Image Size toggle button ---
    {
        const RectI& r = L.follow_win_btn;
        const bool active = state.follow_image_size;
        const bool hov = (hovered_bottom_btn_ == BottomBtn::FollowWindow);
        if (active || hov) {
            const float fbg[4] = {1.0f, 1.0f, 1.0f, hov ? 0.16f : 0.11f};
            const float fout[4] = {1.0f, 1.0f, 1.0f, active ? 0.24f : 0.0f};
            BUI_raster_widget(raster_, static_cast<float>(r.x), static_cast<float>(r.y),
                              static_cast<float>(r.w), static_cast<float>(r.h),
                              4.0f, BUI_CORNER_ALL, fbg, fbg, active ? fout : nullptr, active ? 1.0f : 0.0f, nullptr);
        }

        const float* col = (active || hov) ? white : white_dim;
        const float no_fill[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const float bw = 17.0f;
        const float bh = 14.0f;
        const float fx = std::floor(r.x + (r.w - bw) * 0.5f);
        const float fy = std::floor(r.y + (r.h - bh) * 0.5f);
        // Outer frame (17x14) + diagonal two-way resize arrow inside
        BUI_raster_widget(raster_, fx, fy, bw, bh, 2.0f, BUI_CORNER_ALL,
                          no_fill, no_fill, col, 1.25f, nullptr);
        const float x0 = fx + 4.2f, y0 = fy + 3.6f;
        const float x1 = fx + bw - 4.2f, y1 = fy + bh - 3.6f;
        BUI_raster_line(raster_, x0, y0, x1, y1, 1.25f, col);
        BUI_raster_line(raster_, x0, y0, x0 + 3.4f, y0, 1.25f, col);
        BUI_raster_line(raster_, x0, y0, x0, y0 + 3.4f, 1.25f, col);
        BUI_raster_line(raster_, x1, y1, x1 - 3.4f, y1, 1.25f, col);
        BUI_raster_line(raster_, x1, y1, x1, y1 - 3.4f, 1.25f, col);
    }

    // --- Right: Fit Window to Image button ---
    {
        const RectI& r = L.fit_win_btn;
        const bool hov = (hovered_bottom_btn_ == BottomBtn::FitWindow);
        if (hov) {
            BUI_raster_round_rect(raster_, static_cast<float>(r.x), static_cast<float>(r.y),
                                  static_cast<float>(r.w), static_cast<float>(r.h), 4.0f, hover_bg);
        }

        const float* col = hov ? white : white_dim;
        const float no_fill[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const float bw = 17.0f;
        const float bh = 14.0f;
        const float wx = std::floor(r.x + (r.w - bw) * 0.5f);
        const float wy = std::floor(r.y + (r.h - bh) * 0.5f);
        // Window frame (17x14) with top titlebar line and tightly fitted inner image rect
        BUI_raster_widget(raster_, wx, wy, bw, bh, 2.0f, BUI_CORNER_ALL,
                          no_fill, no_fill, col, 1.25f, nullptr);
        BUI_raster_fill_rect(raster_, wx + 1.0f, wy + 3.5f, bw - 2.0f, 1.1f, col);
        BUI_raster_round_rect(raster_, wx + 2.5f, wy + 5.75f, bw - 5.0f, bh - 8.25f, 1.0f, col);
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
        const float sz = 17.0f;
        const float fx = std::floor(r.x + (r.w - sz) * 0.5f);
        const float fy = std::floor(r.y + (r.h - sz) * 0.5f);
        const float arm = 5.5f;
        const float t = 1.5f;

        if (!state.is_fullscreen) {
            // Expand corners (outward, 17x17)
            // Top-left
            BUI_raster_fill_rect(raster_, fx, fy, arm, t, col);
            BUI_raster_fill_rect(raster_, fx, fy, t, arm, col);
            // Top-right
            BUI_raster_fill_rect(raster_, fx + sz - arm, fy, arm, t, col);
            BUI_raster_fill_rect(raster_, fx + sz - t, fy, t, arm, col);
            // Bottom-left
            BUI_raster_fill_rect(raster_, fx, fy + sz - t, arm, t, col);
            BUI_raster_fill_rect(raster_, fx, fy + sz - arm, t, arm, col);
            // Bottom-right
            BUI_raster_fill_rect(raster_, fx + sz - arm, fy + sz - t, arm, t, col);
            BUI_raster_fill_rect(raster_, fx + sz - t, fy + sz - arm, t, arm, col);
        } else {
            // Collapse corners (inward, 17x17)
            const float x_in_l = fx + arm - t;
            const float x_in_r = fx + sz - arm;
            const float y_in_t = fy + arm - t;
            const float y_in_b = fy + sz - arm;
            // Top-left pointing in
            BUI_raster_fill_rect(raster_, fx, y_in_t, arm, t, col);
            BUI_raster_fill_rect(raster_, x_in_l, fy, t, arm, col);
            // Top-right pointing in
            BUI_raster_fill_rect(raster_, x_in_r, y_in_t, arm, t, col);
            BUI_raster_fill_rect(raster_, x_in_r, fy, t, arm, col);
            // Bottom-left pointing in
            BUI_raster_fill_rect(raster_, fx, y_in_b, arm, t, col);
            BUI_raster_fill_rect(raster_, x_in_l, y_in_b, t, arm, col);
            // Bottom-right pointing in
            BUI_raster_fill_rect(raster_, x_in_r, y_in_b, arm, t, col);
            BUI_raster_fill_rect(raster_, x_in_r, y_in_b, t, arm, col);
        }
    }
}

bool HudOverlay::compute_tooltip_layout(int win_w, int win_h, const HudViewState& state,
                                        const char*& out_text, int& out_tx, int& out_ty,
                                        int& out_tw, int& out_th) const {
    if (!tooltip_visible_) return false;
    const char* text = nullptr;
    RectI anchor{};
    bool place_beside_right = false;
    bool place_beside_left = false;

    if (top_visible_ && hovered_top_btn_ != TopBtn::None) {
        if (hovered_top_btn_ == TopBtn::Min) {
            text = "Minimize";
            anchor = {win_w - kBtnW * 3, 0, kBtnW, kBtnH};
        } else if (hovered_top_btn_ == TopBtn::Max) {
            text = state.is_maximized ? "Restore" : "Maximize";
            anchor = {win_w - kBtnW * 2, 0, kBtnW, kBtnH};
        } else if (hovered_top_btn_ == TopBtn::Close) {
            text = "Close";
            anchor = {win_w - kBtnW, 0, kBtnW, kBtnH};
        }
    } else if (!state.has_image && hovered_open_btn_ && open_btn_rect_.w > 0) {
        text = "Open Image (Ctrl+O)";
        anchor = open_btn_rect_;
    } else if (state.has_image && hovered_ocio_item_ >= 0) {
        return false;
    } else if (state.has_image && hovered_info_close_ && info_close_rect_.w > 0) {
        text = "Close Details";
        anchor = info_close_rect_;
    } else if (state.has_image && hovered_hist_close_ && hist_close_rect_.w > 0) {
        text = "Close Histogram";
        anchor = hist_close_rect_;
    } else if (state.has_image && hovered_ocio_close_ && ocio_close_rect_.w > 0) {
        text = "Close OCIO";
        anchor = ocio_close_rect_;
    } else if (state.has_image && hovered_ocio_toggle_ && ocio_toggle_rect_.w > 0) {
        text = state.ocio.enabled ? "Disable OCIO (O)" : "Enable OCIO (O)";
        anchor = ocio_toggle_rect_;
    } else if (state.has_image && hovered_ocio_row_ >= 0 && hovered_ocio_row_ < 3 && ocio_row_rects_[hovered_ocio_row_].w > 0) {
        static constexpr const char* kOcioRowTips[3] = {"Input Color Space", "Display Device", "View Transform"};
        text = kOcioRowTips[hovered_ocio_row_];
        anchor = ocio_row_rects_[hovered_ocio_row_];
    } else if (state.has_image && bottom_visible_ && hovered_bottom_btn_ != BottomBtn::None) {
        const auto L = compute_bottom_layout(win_w, win_h);
        switch (hovered_bottom_btn_) {
        case BottomBtn::Filename:
            text = "Details (I)";
            anchor = filename_btn_rect_;
            break;
        case BottomBtn::Ocio:
            text = "OpenColorIO (O)";
            anchor = L.ocio_btn;
            break;
        case BottomBtn::Histogram:
            text = "Histogram (H)";
            anchor = L.hist_btn;
            break;
        case BottomBtn::ChRGB:
            text = "RGB Channels (C)";
            anchor = L.ch_btns[0];
            break;
        case BottomBtn::ChR:
            text = "Red Channel (R)";
            anchor = L.ch_btns[1];
            break;
        case BottomBtn::ChG:
            text = "Green Channel (G)";
            anchor = L.ch_btns[2];
            break;
        case BottomBtn::ChB:
            text = "Blue Channel (B)";
            anchor = L.ch_btns[3];
            break;
        case BottomBtn::ChA:
            text = "Alpha Channel (A)";
            anchor = L.ch_btns[4];
            break;
        case BottomBtn::FitWindow:
            text = "Fit Window to Image";
            anchor = L.fit_win_btn;
            break;
        case BottomBtn::FollowWindow:
            text = state.follow_image_size ? "Follow Image Size: ON" : "Follow Image Size: OFF";
            anchor = L.follow_win_btn;
            break;
        case BottomBtn::Fullscreen:
            text = state.is_fullscreen ? "Exit Fullscreen (F11)" : "Fullscreen (F11)";
            anchor = L.fs_btn;
            break;
        case BottomBtn::None:
            break;
        }
    } else if (state.has_image && hovered_side_btn_ != SideBtn::None) {
        anchor = compute_side_button(hovered_side_btn_, win_w, win_h);
        if (hovered_side_btn_ == SideBtn::Prev) {
            text = "Previous Image (Left)";
            place_beside_right = true;
        } else if (hovered_side_btn_ == SideBtn::Next) {
            text = "Next Image (Right)";
            place_beside_left = true;
        }
    }

    if (!text || anchor.w <= 0 || anchor.h <= 0) return false;

    const int len = static_cast<int>(std::strlen(text));
    const float font_sz = 11.5f;
    float tw = 0.0f;
    BUI_text_measure(nullptr, 0, font_sz, text, len, &tw);
    const int tip_w = static_cast<int>(std::ceil(tw)) + 16;
    constexpr int tip_h = 24;
    constexpr int gap = 7;
    constexpr int margin = 8;

    int tx = 0;
    int ty = 0;
    if (place_beside_right) {
        tx = anchor.x + anchor.w + gap;
        ty = anchor.y + (anchor.h - tip_h) / 2;
    } else if (place_beside_left) {
        tx = anchor.x - gap - tip_w;
        ty = anchor.y + (anchor.h - tip_h) / 2;
    } else {
        tx = anchor.x + (anchor.w - tip_w) / 2;
        ty = anchor.y - gap - tip_h;
        if (ty < 6) {
            ty = anchor.y + anchor.h + gap;
        }
    }
    tx = std::clamp(tx, margin, std::max(margin, win_w - tip_w - margin));
    ty = std::clamp(ty, 6, std::max(6, win_h - tip_h - 6));

    out_text = text;
    out_tx = tx;
    out_ty = ty;
    out_tw = tip_w;
    out_th = tip_h;
    return true;
}

void HudOverlay::draw_tooltip(int win_w, int win_h, const HudViewState& state) {
    const char* text = nullptr;
    int tx = 0, ty = 0, tip_w = 0, tip_h = 0;
    if (!compute_tooltip_layout(win_w, win_h, state, text, tx, ty, tip_w, tip_h)) return;

    const int len = static_cast<int>(std::strlen(text));
    constexpr float font_sz = 11.5f;
    BUI_raster_set_clip(raster_, 0, 0, 0, 0);
    const float bg[4] = {0.08f, 0.08f, 0.095f, 0.96f};
    const float outline[4] = {1.0f, 1.0f, 1.0f, 0.18f};
    const float fg[4] = {1.0f, 1.0f, 1.0f, 0.92f};
    BUI_raster_widget(raster_, static_cast<float>(tx), static_cast<float>(ty),
                      static_cast<float>(tip_w), static_cast<float>(tip_h),
                      5.0f, BUI_CORNER_ALL, bg, bg, outline, 1.0f, nullptr);
    draw_centered_text(raster_, static_cast<float>(tx), static_cast<float>(ty),
                       static_cast<float>(tip_w), static_cast<float>(tip_h),
                       text, len, 0, font_sz, fg);
}

bool HudOverlay::render(int win_w, int win_h, const HudViewState& state) {
    layers_.clear();
    if (win_w <= 0 || win_h <= 0) return false;
    if (!has_visible_content(state)) {
        release_unused_buffers();
        return false;
    }

    width_ = win_w;
    height_ = win_h;

    const bool need_full = state.has_image && (info_open_ || hist_open_ || ocio_open_);

    if (need_full) {
        if (!full_raster_) {
            full_raster_ = BUI_raster_create(win_w, win_h);
            BUI_raster_set_alpha(full_raster_, 1);
        }
        raster_ = full_raster_;
        BUI_raster_begin_frame(raster_, win_w, win_h);
        BUI_raster_clear(raster_, 0, 0, win_w, win_h);

        draw_empty_prompt(win_w, win_h, state);
        draw_side_buttons(win_w, win_h);
        draw_info_panel(win_w, win_h, state);
        draw_histogram_panel(win_w, win_h, state);
        draw_ocio_panel(win_w, win_h, state);
        draw_bottom_bar(win_w, win_h, state);
        draw_top_buttons(win_w, state);
        draw_tooltip(win_w, win_h, state);

        BUI_raster_end_frame(raster_);

        if (const uint32_t* px = BUI_raster_pixels(raster_)) {
            HudLayer layer{};
            layer.x = 0;
            layer.y = 0;
            layer.w = win_w;
            layer.h = win_h;
            layer.pixels.assign(px, px + static_cast<size_t>(win_w) * static_cast<size_t>(win_h));
            layers_.push_back(std::move(layer));
        }
        return !layers_.empty();
    }

    // Fast low-memory strip path: free full-window rasterizer and render only the small active HUD strips.
    if (full_raster_) {
        BUI_raster_free(full_raster_);
        full_raster_ = nullptr;
    }
    info_panel_rect_ = {};
    info_close_rect_ = {};
    hist_panel_rect_ = {};
    hist_close_rect_ = {};
    ocio_panel_rect_ = {};
    ocio_close_rect_ = {};
    ocio_toggle_rect_ = {};
    ocio_list_rect_ = {};
    for (auto& r : ocio_row_rects_) r = {};

    auto render_strip = [&](int sx, int sy, int sw, int sh, auto&& draw_fn) {
        if (sw <= 0 || sh <= 0) return;
        if (!strip_raster_) {
            strip_raster_ = BUI_raster_create(sw, sh);
            BUI_raster_set_alpha(strip_raster_, 1);
        }
        raster_ = strip_raster_;
        BUI_raster_begin_frame(raster_, sw, sh);
        BUI_raster_clear(raster_, 0, 0, sw, sh);
        draw_fn();
        BUI_raster_end_frame(raster_);
        if (const uint32_t* px = BUI_raster_pixels(raster_)) {
            HudLayer layer{};
            layer.x = sx;
            layer.y = sy;
            layer.w = sw;
            layer.h = sh;
            layer.pixels.assign(px, px + static_cast<size_t>(sw) * static_cast<size_t>(sh));
            layers_.push_back(std::move(layer));
        }
    };

    // 1. Empty prompt (only when no image is open)
    if (!state.has_image) {
        if (win_w >= 180 && win_h >= 100) {
            const int pw = std::min(win_w, 360);
            const int ph = std::min(win_h, 120);
            const int ox = (win_w - pw) / 2;
            const int oy = (win_h - ph) / 2;
            render_strip(ox, oy, pw, ph, [&]() {
                draw_empty_prompt(pw, ph, state);
            });
            if (open_btn_rect_.w > 0) {
                open_btn_rect_.x += ox;
                open_btn_rect_.y += oy;
            }
        } else {
            open_btn_rect_ = {};
        }
    } else {
        open_btn_rect_ = {};
        hovered_open_btn_ = false;
    }

    // 2. Side Prev/Next pills
    if (state.has_image) {
        auto emit_pill = [&](SideBtn id, bool visible, bool is_next) {
            if (!visible) return;
            const RectI r = compute_side_button(id, win_w, win_h);
            if (r.w <= 0 || r.h <= 0) return;
            const int pad = 2;
            render_strip(r.x - pad, r.y - pad, r.w + pad * 2, r.h + pad * 2, [&]() {
                draw_side_pill_rect(id, is_next, RectI{pad, pad, r.w, r.h});
            });
        };
        emit_pill(SideBtn::Prev, can_prev_ && left_visible_, false);
        emit_pill(SideBtn::Next, can_next_ && right_visible_, true);

        // 3. Bottom bar strip
        if (bottom_visible_ && win_h >= kBarH) {
            const int bar_y = win_h - kBarH;
            render_strip(0, bar_y, win_w, kBarH, [&]() {
                draw_bottom_bar(win_w, kBarH, state);
            });
            if (filename_btn_rect_.w > 0) {
                filename_btn_rect_.y += bar_y;
            }
        } else {
            filename_btn_rect_ = {};
        }
    } else {
        filename_btn_rect_ = {};
    }

    // 4. Top-right window buttons strip
    if (top_visible_ && win_w >= kBtnW * 3) {
        const int tw = kBtnW * 3;
        render_strip(win_w - tw, 0, tw, kBtnH, [&]() {
            draw_top_buttons(tw, state);
        });
    }

    // 5. Tooltip strip (if active)
    {
        const char* tip_text = nullptr;
        int tx = 0, ty = 0, tw = 0, th = 0;
        if (compute_tooltip_layout(win_w, win_h, state, tip_text, tx, ty, tw, th)) {
            const int pad = 2;
            const int len = static_cast<int>(std::strlen(tip_text));
            render_strip(tx - pad, ty - pad, tw + pad * 2, th + pad * 2, [&]() {
                constexpr float font_sz = 11.5f;
                const float bg[4] = {0.08f, 0.08f, 0.095f, 0.96f};
                const float outline[4] = {1.0f, 1.0f, 1.0f, 0.18f};
                const float fg[4] = {1.0f, 1.0f, 1.0f, 0.92f};
                BUI_raster_widget(raster_, static_cast<float>(pad), static_cast<float>(pad),
                                  static_cast<float>(tw), static_cast<float>(th),
                                  5.0f, BUI_CORNER_ALL, bg, bg, outline, 1.0f, nullptr);
                draw_centered_text(raster_, static_cast<float>(pad), static_cast<float>(pad),
                                   static_cast<float>(tw), static_cast<float>(th),
                                   tip_text, len, 0, font_sz, fg);
            });
        }
    }

    return !layers_.empty();
}

const uint32_t* HudOverlay::pixels() const {
    return raster_ ? BUI_raster_pixels(raster_) : nullptr;
}

} // namespace viewexer
