#pragma once

#include <windows.h>

#include <filesystem>
#include <functional>
#include <string>

namespace viewexer {

struct WindowCallbacks {
    std::function<void(int w, int h)> on_resize;
    std::function<void(int x, int y, int mods)> on_mouse_move;
    std::function<void()> on_mouse_leave;
    std::function<void(int x, int y, int mods)> on_lbutton_down;
    std::function<void(int x, int y, int mods)> on_lbutton_up;
    std::function<void(int x, int y)> on_lbutton_dblclk;
    std::function<void(int x, int y, int delta, int mods)> on_mouse_wheel;
    std::function<void(UINT vk, int mods)> on_key_down;
    std::function<void(const std::filesystem::path& path)> on_file_drop;
    std::function<void()> on_paint;
    std::function<void()> on_async_ready;
    std::function<bool(int x, int y)> is_point_on_hud;
};

class Window {
public:
    bool create(HINSTANCE instance, const std::wstring& title, int width, int height, WindowCallbacks cb);
    void show();
    void close();

    HWND hwnd() const { return hwnd_; }
    int width() const { return width_; }
    int height() const { return height_; }
    bool is_fullscreen() const { return fullscreen_; }
    bool is_maximized() const;

    void set_title(const std::wstring& title);
    void minimize();
    void toggle_maximize();
    void toggle_fullscreen();
    void begin_drag_move();
    void autofit_to_image(int img_w, int img_h);
    void fit_to_size(int target_w, int target_h);
    bool fit_to_aspect_size(int target_w, int target_h, float aspect);
    void set_locked_aspect(float aspect) { locked_aspect_ = aspect; }
    bool load_bool_setting(const wchar_t* name, bool default_val) const;
    void save_bool_setting(const wchar_t* name, bool val) const;
    void request_redraw();
    void post_async_ready();

private:
    static LRESULT CALLBACK wnd_proc_static(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT wnd_proc(UINT msg, WPARAM wp, LPARAM lp);
    bool load_window_state(int& x, int& y, int& w, int& h, bool& maximized) const;
    void save_window_state() const;
    void update_normal_rect();

    HWND hwnd_ = nullptr;
    int width_ = 1280;
    int height_ = 720;
    bool tracking_mouse_ = false;
    bool fullscreen_ = false;
    bool start_maximized_ = false;
    bool has_normal_rect_ = false;
    float locked_aspect_ = 0.0f;
    RECT normal_rect_{};
    WINDOWPLACEMENT saved_placement_{sizeof(WINDOWPLACEMENT)};
    WindowCallbacks cb_;
};

} // namespace viewexer
