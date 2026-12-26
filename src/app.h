#pragma once

#include "color_manager.h"
#include "folder.h"
#include "hud.h"
#include "image.h"
#include "preloader.h"
#include "renderer.h"
#include "window.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace viewexer {

class App {
public:
    bool init(HINSTANCE instance,
              const std::optional<std::filesystem::path>& initial_file,
              const std::optional<std::filesystem::path>& custom_ocio = std::nullopt);
    int run();

private:
    bool open_path(const std::filesystem::path& path, bool autofit, bool prefer_fileshelf = false);
    void open_file_dialog();
    void load_current_folder_image(bool autofit);
    void apply_loaded_image(std::shared_ptr<const ImageData> img, bool autofit,
                            bool is_preview, bool preserve_view = false);
    void on_async_ready();
    int viewport_decode_max_dim() const;
    void maybe_upgrade_full_res();
    void schedule_adjacent_prefetch();

    void set_active_layer(size_t index);
    void cycle_layer(int delta);
    void step_anim_frame(int delta);
    bool ensure_color_manager();
    void start_ocio_background_warm();
    void apply_auto_color_routing();
    void rebuild_ocio_shader();
    void toggle_ocio_enabled();
    void set_ocio_input_space(const std::string& space);
    void set_ocio_display(const std::string& display);
    void set_ocio_view(const std::string& view);
    void cycle_ocio_view(int delta);
    void cycle_ocio_input_space(int delta);

    void fit_to_window();
    void set_actual_size();
    void fit_window_to_image();
    void toggle_follow_image_size();
    void zoom_at(int cursor_x, int cursor_y, float factor);
    void set_channel(ChannelMode mode);
    void set_exposure(float ev);
    void show_toast(const std::string& text);

    bool screen_to_image(int sx, int sy, int& out_ix, int& out_iy) const;
    std::vector<std::string> build_stats_lines() const;
    std::vector<HudMetaSection> build_info_sections() const;
    const HudHistogram& get_or_build_histogram();

    void on_resize(int w, int h);
    void on_mouse_move(int x, int y, int mods);
    void on_mouse_leave();
    void on_lbutton_down(int x, int y, int mods);
    void on_lbutton_up(int x, int y, int mods);
    void on_lbutton_dblclk(int x, int y);
    void on_mouse_wheel(int x, int y, int delta, int mods);
    void on_key_down(UINT vk, int mods);
    void render_frame();

    Window window_;
    Renderer renderer_;
    HudOverlay hud_;
    ColorManager color_mgr_;
    ImagePreloader preloader_;
    FolderNavigator folder_;
    std::shared_ptr<const ImageData> image_;

    uint64_t load_generation_ = 0;
    int nav_dir_ = 1;
    bool pending_autofit_ = false;
    bool is_showing_preview_ = false;
    bool full_res_requested_ = false;
    bool ready_preserve_view_ = false;
    std::mutex async_mtx_;
    uint64_t ready_generation_ = 0;
    CachedImage ready_result_{};
    bool has_ready_result_ = false;

    size_t active_layer_ = 0;

    size_t anim_frame_ = 0;
    bool anim_paused_ = false;
    std::chrono::steady_clock::time_point anim_next_tick_{};

    std::mutex ocio_init_mtx_;
    std::atomic<bool> ocio_warm_started_{false};
    std::atomic<bool> shutting_down_{false};
    std::thread ocio_warm_thread_;
    bool ocio_attempted_init_ = false;
    bool ocio_enabled_ = false;
    std::string ocio_input_space_;
    std::string ocio_display_;
    std::string ocio_view_;

    float zoom_ = 1.0f;
    float pan_x_ = 0.0f;
    float pan_y_ = 0.0f;
    bool fitted_ = true;
    bool follow_image_size_ = false;

    float exposure_ = 0.0f;
    ChannelMode channel_ = ChannelMode::RGB;
    AlphaBgMode alpha_bg_ = AlphaBgMode::Black;
    bool premult_alpha_ = false;
    bool ignore_alpha_ = false;

    bool show_stats_ = false;
    int mouse_x_ = -1;
    int mouse_y_ = -1;

    bool panning_ = false;
    int drag_last_x_ = 0;
    int drag_last_y_ = 0;

    std::string toast_text_;
    std::chrono::steady_clock::time_point toast_start_{};
    bool toast_active_ = false;

    const ImageData* hist_image_ = nullptr;
    size_t hist_layer_ = 0;
    size_t hist_frame_ = 0;
    float hist_exposure_ = 0.0f;
    HudHistogram hist_cache_{};
};

} // namespace viewexer
