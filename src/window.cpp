#include "window.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>

namespace viewexer {

namespace {

int current_mods() {
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= 1;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= 2;
    if (GetKeyState(VK_MENU) & 0x8000) m |= 4;
    return m;
}

} // namespace

bool Window::load_window_state(int& x, int& y, int& w, int& h, bool& maximized) const {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\viewexer", 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    auto read_dword = [key](const wchar_t* name, DWORD& out) -> bool {
        DWORD type = 0;
        DWORD sz = sizeof(out);
        return RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&out), &sz) == ERROR_SUCCESS &&
               type == REG_DWORD;
    };
    DWORD dx = 0, dy = 0, dw = 0, dh = 0, dmax = 0;
    const bool ok = read_dword(L"WinX", dx) && read_dword(L"WinY", dy) &&
                    read_dword(L"WinW", dw) && read_dword(L"WinH", dh);
    read_dword(L"WinMaximized", dmax);
    RegCloseKey(key);
    if (!ok) return false;

    x = static_cast<int>(dx);
    y = static_cast<int>(dy);
    w = static_cast<int>(dw);
    h = static_cast<int>(dh);
    maximized = (dmax != 0);
    if (w < 320 || h < 240 || w > 16384 || h > 16384) return false;

    RECT rc{x, y, x + w, y + h};
    HMONITOR mon = MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (GetMonitorInfoW(mon, &mi)) {
        const int work_w = mi.rcWork.right - mi.rcWork.left;
        const int work_h = mi.rcWork.bottom - mi.rcWork.top;
        w = std::min(w, std::max(320, work_w));
        h = std::min(h, std::max(240, work_h));
        if (x + w < mi.rcWork.left + 80 || x > mi.rcWork.right - 80) {
            x = mi.rcWork.left + (work_w - w) / 2;
        }
        if (y < mi.rcWork.top || y > mi.rcWork.bottom - 40) {
            y = std::clamp(y, static_cast<int>(mi.rcWork.top), std::max<int>(mi.rcWork.top, mi.rcWork.bottom - h));
        }
    }
    return true;
}

void Window::save_window_state() const {
    if (!has_normal_rect_) return;
    const int w = normal_rect_.right - normal_rect_.left;
    const int h = normal_rect_.bottom - normal_rect_.top;
    if (w < 320 || h < 240) return;

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\viewexer", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    auto write_dword = [key](const wchar_t* name, DWORD val) {
        RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    };
    const bool maximized = fullscreen_ ? (saved_placement_.showCmd == SW_SHOWMAXIMIZED) : is_maximized();
    write_dword(L"WinX", static_cast<DWORD>(normal_rect_.left));
    write_dword(L"WinY", static_cast<DWORD>(normal_rect_.top));
    write_dword(L"WinW", static_cast<DWORD>(w));
    write_dword(L"WinH", static_cast<DWORD>(h));
    write_dword(L"WinMaximized", maximized ? 1u : 0u);
    RegCloseKey(key);
}

bool Window::load_bool_setting(const wchar_t* name, bool default_val) const {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\viewexer", 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return default_val;
    }
    DWORD val = 0, type = 0, sz = sizeof(val);
    const bool ok = RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS &&
                    type == REG_DWORD;
    RegCloseKey(key);
    return ok ? (val != 0) : default_val;
}

void Window::save_bool_setting(const wchar_t* name, bool val) const {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\viewexer", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    const DWORD dw = val ? 1u : 0u;
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dw), sizeof(dw));
    RegCloseKey(key);
}

void Window::update_normal_rect() {
    if (!hwnd_ || fullscreen_ || is_maximized() || IsIconic(hwnd_)) return;
    RECT rc{};
    if (GetWindowRect(hwnd_, &rc) && (rc.right - rc.left) >= 320 && (rc.bottom - rc.top) >= 240) {
        normal_rect_ = rc;
        has_normal_rect_ = true;
    }
}

bool Window::create(HINSTANCE instance, const std::wstring& title, int width, int height, WindowCallbacks cb) {
    cb_ = std::move(cb);
    width_ = width;
    height_ = height;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &Window::wnd_proc_static;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"ViewexerWindowClass";
    RegisterClassExW(&wc);

    int x = 0, y = 0, w = width, h = height;
    start_maximized_ = false;
    if (!load_window_state(x, y, w, h, start_maximized_)) {
        // Center on primary monitor work area.
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        x = work.left + ((work.right - work.left) - w) / 2;
        y = work.top + ((work.bottom - work.top) - h) / 2;
    }
    normal_rect_ = {x, y, x + w, y + h};
    has_normal_rect_ = true;

    const DWORD style = WS_OVERLAPPEDWINDOW;
    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        wc.lpszClassName,
        title.c_str(),
        style,
        x, y, w, h,
        nullptr, nullptr, instance, this);
    if (!hwnd_) return false;

    // Native dark frame + DWM open/close/min/max animations + crisp Win11 shadow/rounded corners.
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    BOOL disable_transitions = FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &disable_transitions, sizeof(disable_transitions));
    MARGINS shadow = {0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(hwnd_, &shadow);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    DragAcceptFiles(hwnd_, TRUE);

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    width_ = std::max<int>(rc.right - rc.left, 1);
    height_ = std::max<int>(rc.bottom - rc.top, 1);

    return true;
}

void Window::show() {
    ShowWindow(hwnd_, start_maximized_ ? SW_SHOWMAXIMIZED : SW_SHOW);
    UpdateWindow(hwnd_);
}

void Window::close() {
    if (hwnd_) {
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
}

bool Window::is_maximized() const {
    return hwnd_ && IsZoomed(hwnd_) != FALSE;
}

void Window::set_title(const std::wstring& title) {
    if (hwnd_) SetWindowTextW(hwnd_, title.c_str());
}

void Window::minimize() {
    if (!hwnd_) return;
    ReleaseCapture();
    ShowWindow(hwnd_, SW_MINIMIZE);
}

void Window::toggle_maximize() {
    if (!hwnd_) return;
    if (fullscreen_) {
        toggle_fullscreen();
        return;
    }
    ReleaseCapture();
    ShowWindow(hwnd_, is_maximized() ? SW_RESTORE : SW_MAXIMIZE);
}

void Window::toggle_fullscreen() {
    if (!hwnd_) return;
    if (!fullscreen_) {
        saved_placement_.length = sizeof(saved_placement_);
        GetWindowPlacement(hwnd_, &saved_placement_);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(
            hwnd_, HWND_TOP,
            mi.rcMonitor.left, mi.rcMonitor.top,
            mi.rcMonitor.right - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top,
            SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        fullscreen_ = true;
    } else {
        const DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, style);
        SetWindowPlacement(hwnd_, &saved_placement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        fullscreen_ = false;
    }
}

void Window::begin_drag_move() {
    if (!hwnd_ || fullscreen_) return;
    ReleaseCapture();
    SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
}

void Window::autofit_to_image(int img_w, int img_h) {
    if (!hwnd_ || img_w <= 0 || img_h <= 0 || fullscreen_ || is_maximized()) return;

    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
    const int work_w = mi.rcWork.right - mi.rcWork.left;
    const int work_h = mi.rcWork.bottom - mi.rcWork.top;

    // Match mpv's autofit-larger=90%x90%
    const int max_w = static_cast<int>(work_w * 0.90f);
    const int max_h = static_cast<int>(work_h * 0.90f);

    float scale = 1.0f;
    if (img_w > max_w || img_h > max_h) {
        scale = std::min(static_cast<float>(max_w) / img_w, static_cast<float>(max_h) / img_h);
    }

    int target_w = std::clamp(static_cast<int>(std::round(img_w * scale)), 320, std::max(320, max_w));
    int target_h = std::clamp(static_cast<int>(std::round(img_h * scale)), 240, std::max(240, max_h));

    RECT cur{};
    GetWindowRect(hwnd_, &cur);
    const int cur_cx = (cur.left + cur.right) / 2;
    const int cur_cy = (cur.top + cur.bottom) / 2;
    int x = cur_cx - target_w / 2;
    int y = cur_cy - target_h / 2;
    x = std::clamp(x, static_cast<int>(mi.rcWork.left), std::max<int>(mi.rcWork.left, mi.rcWork.right - target_w));
    y = std::clamp(y, static_cast<int>(mi.rcWork.top), std::max<int>(mi.rcWork.top, mi.rcWork.bottom - target_h));
    SetWindowPos(hwnd_, nullptr, x, y, target_w, target_h, SWP_NOZORDER | SWP_NOACTIVATE);
    update_normal_rect();
}

void Window::fit_to_size(int target_w, int target_h) {
    if (!hwnd_ || target_w <= 0 || target_h <= 0) return;
    if (fullscreen_) {
        toggle_fullscreen();
    }
    if (is_maximized()) {
        ShowWindow(hwnd_, SW_RESTORE);
    }

    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
    const int work_w = mi.rcWork.right - mi.rcWork.left;
    const int work_h = mi.rcWork.bottom - mi.rcWork.top;

    target_w = std::clamp(target_w, 320, std::max(320, work_w));
    target_h = std::clamp(target_h, 240, std::max(240, work_h));

    RECT cur{};
    GetWindowRect(hwnd_, &cur);
    const int cur_cx = (cur.left + cur.right) / 2;
    const int cur_cy = (cur.top + cur.bottom) / 2;
    int x = cur_cx - target_w / 2;
    int y = cur_cy - target_h / 2;
    x = std::clamp(x, static_cast<int>(mi.rcWork.left), std::max<int>(mi.rcWork.left, mi.rcWork.right - target_w));
    y = std::clamp(y, static_cast<int>(mi.rcWork.top), std::max<int>(mi.rcWork.top, mi.rcWork.bottom - target_h));

    SetWindowPos(hwnd_, nullptr, x, y, target_w, target_h, SWP_NOZORDER | SWP_NOACTIVATE);
    update_normal_rect();
}

bool Window::fit_to_aspect_size(int target_w, int target_h, float aspect) {
    if (!hwnd_ || fullscreen_ || is_maximized() || aspect <= 0.0f) return false;

    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
    const int work_w = mi.rcWork.right - mi.rcWork.left;
    const int work_h = mi.rcWork.bottom - mi.rcWork.top;

    const int min_w = std::max(200, static_cast<int>(std::round(200.0f * aspect)));
    const int min_h = std::max(200, static_cast<int>(std::round(200.0f / aspect)));
    const float max_scale = std::min(static_cast<float>(work_w) / aspect, static_cast<float>(work_h));
    const int max_h = std::max(min_h, static_cast<int>(std::floor(max_scale)));
    const int max_w = std::max(min_w, static_cast<int>(std::floor(max_scale * aspect)));

    int clamped_w = target_w;
    int clamped_h = target_h;
    bool clamped = false;
    if (clamped_w > max_w || clamped_h > max_h) {
        clamped_w = max_w;
        clamped_h = max_h;
        clamped = true;
    } else if (clamped_w < min_w || clamped_h < min_h) {
        clamped_w = min_w;
        clamped_h = min_h;
        clamped = true;
    }

    if (clamped_w != width_ || clamped_h != height_) {
        RECT cur{};
        GetWindowRect(hwnd_, &cur);
        const int cur_cx = (cur.left + cur.right) / 2;
        const int cur_cy = (cur.top + cur.bottom) / 2;
        int x = cur_cx - clamped_w / 2;
        int y = cur_cy - clamped_h / 2;
        x = std::clamp(x, static_cast<int>(mi.rcWork.left), std::max<int>(mi.rcWork.left, mi.rcWork.right - clamped_w));
        y = std::clamp(y, static_cast<int>(mi.rcWork.top), std::max<int>(mi.rcWork.top, mi.rcWork.bottom - clamped_h));
        SetWindowPos(hwnd_, nullptr, x, y, clamped_w, clamped_h, SWP_NOZORDER | SWP_NOACTIVATE);
        update_normal_rect();
    }
    return !clamped;
}

void Window::request_redraw() {
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Window::post_async_ready() {
    if (hwnd_) PostMessageW(hwnd_, WM_APP + 1, 0, 0);
}

LRESULT CALLBACK Window::wnd_proc_static(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Window* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<Window*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->wnd_proc(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT Window::wnd_proc(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCACTIVATE:
        return TRUE;

    case WM_NCCALCSIZE:
        if (wp == TRUE) {
            if (is_maximized() && !fullscreen_) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
                MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
                    params->rgrc[0] = mi.rcWork;
                }
            }
            return 0;
        }
        break;

    case WM_NCHITTEST: {
        if (!fullscreen_ && !is_maximized()) {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT rc{};
            GetWindowRect(hwnd_, &rc);
            constexpr int border = 6;
            const bool left = pt.x < rc.left + border;
            const bool right = pt.x >= rc.right - border;
            const bool top = pt.y < rc.top + border;
            const bool bottom = pt.y >= rc.bottom - border;

            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }
        return HTCLIENT;
    }

    case WM_SIZING: {
        if (locked_aspect_ > 0.0f && !fullscreen_ && !is_maximized()) {
            auto* r = reinterpret_cast<RECT*>(lp);
            const float a = locked_aspect_;
            const int min_w = std::max(200, static_cast<int>(std::round(200.0f * a)));
            const int min_h = std::max(200, static_cast<int>(std::round(200.0f / a)));
            int w = r->right - r->left;
            int h = r->bottom - r->top;

            switch (wp) {
            case WMSZ_LEFT:
            case WMSZ_RIGHT:
                w = std::max(w, min_w);
                h = std::max(min_h, static_cast<int>(std::round(static_cast<float>(w) / a)));
                if (wp == WMSZ_LEFT) r->left = r->right - w;
                else r->right = r->left + w;
                r->bottom = r->top + h;
                break;
            case WMSZ_TOP:
            case WMSZ_BOTTOM:
                h = std::max(h, min_h);
                w = std::max(min_w, static_cast<int>(std::round(static_cast<float>(h) * a)));
                if (wp == WMSZ_TOP) r->top = r->bottom - h;
                else r->bottom = r->top + h;
                r->right = r->left + w;
                break;
            default: {
                const float proj_h = (static_cast<float>(w) * a + static_cast<float>(h)) / (a * a + 1.0f);
                h = std::max(min_h, static_cast<int>(std::round(proj_h)));
                w = std::max(min_w, static_cast<int>(std::round(static_cast<float>(h) * a)));
                if (wp == WMSZ_TOPLEFT || wp == WMSZ_BOTTOMLEFT) r->left = r->right - w;
                else r->right = r->left + w;
                if (wp == WMSZ_TOPLEFT || wp == WMSZ_TOPRIGHT) r->top = r->bottom - h;
                else r->bottom = r->top + h;
                break;
            }
            }
            return TRUE;
        }
        break;
    }

    case WM_MOVE:
        update_normal_rect();
        return 0;

    case WM_SIZE:
        width_ = std::max<int>(LOWORD(lp), 1);
        height_ = std::max<int>(HIWORD(lp), 1);
        update_normal_rect();
        if (cb_.on_resize) cb_.on_resize(width_, height_);
        return 0;

    case WM_MOUSEMOVE: {
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
            tracking_mouse_ = true;
        }
        if (cb_.on_mouse_move) {
            cb_.on_mouse_move(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), current_mods());
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        tracking_mouse_ = false;
        if (cb_.on_mouse_leave) cb_.on_mouse_leave();
        return 0;

    case WM_LBUTTONDOWN:
        SetCapture(hwnd_);
        if (cb_.on_lbutton_down) {
            cb_.on_lbutton_down(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), current_mods());
        }
        return 0;

    case WM_LBUTTONUP:
        if (GetCapture() == hwnd_) ReleaseCapture();
        if (cb_.on_lbutton_up) {
            cb_.on_lbutton_up(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), current_mods());
        }
        return 0;

    case WM_LBUTTONDBLCLK:
        if (cb_.on_lbutton_dblclk) {
            cb_.on_lbutton_dblclk(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        }
        return 0;

    case WM_MOUSEWHEEL: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &pt);
        if (cb_.on_mouse_wheel) {
            cb_.on_mouse_wheel(pt.x, pt.y, GET_WHEEL_DELTA_WPARAM(wp), current_mods());
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (cb_.on_key_down) {
            cb_.on_key_down(static_cast<UINT>(wp), current_mods());
        }
        return 0;

    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wp);
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        if (count > 0) {
            UINT len = DragQueryFileW(drop, 0, nullptr, 0);
            std::wstring path(len, L'\0');
            DragQueryFileW(drop, 0, path.data(), len + 1);
            if (cb_.on_file_drop) cb_.on_file_drop(std::filesystem::path(path));
        }
        DragFinish(drop);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        ValidateRect(hwnd_, nullptr);
        if (cb_.on_paint) cb_.on_paint();
        return 0;
    }

    case WM_APP + 1:
        if (cb_.on_async_ready) cb_.on_async_ready();
        return 0;

    case WM_CLOSE:
        update_normal_rect();
        save_window_state();
        DestroyWindow(hwnd_);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace viewexer
