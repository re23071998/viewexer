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

    // Center on primary monitor work area.
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int x = work.left + ((work.right - work.left) - width) / 2;
    const int y = work.top + ((work.bottom - work.top) - height) / 2;

    const DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;
    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        wc.lpszClassName,
        title.c_str(),
        style,
        x, y, width, height,
        nullptr, nullptr, instance, this);
    if (!hwnd_) return false;

    // Native dark frame + crisp Win11 shadow/rounded corners.
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    MARGINS shadow = {0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(hwnd_, &shadow);

    DragAcceptFiles(hwnd_, TRUE);

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    width_ = std::max<int>(rc.right - rc.left, 1);
    height_ = std::max<int>(rc.bottom - rc.top, 1);

    return true;
}

void Window::show() {
    ShowWindow(hwnd_, SW_SHOW);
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
    if (hwnd_) ShowWindow(hwnd_, SW_MINIMIZE);
}

void Window::toggle_maximize() {
    if (!hwnd_) return;
    if (fullscreen_) {
        toggle_fullscreen();
        return;
    }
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
        const DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_VISIBLE;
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

    int target_w = std::max(static_cast<int>(std::round(img_w * scale)), 480);
    int target_h = std::max(static_cast<int>(std::round(img_h * scale)), 320);
    target_w = std::min(target_w, max_w);
    target_h = std::min(target_h, max_h);

    const int x = mi.rcWork.left + (work_w - target_w) / 2;
    const int y = mi.rcWork.top + (work_h - target_h) / 2;
    SetWindowPos(hwnd_, nullptr, x, y, target_w, target_h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::request_redraw() {
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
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

    case WM_SIZE:
        width_ = std::max<int>(LOWORD(lp), 1);
        height_ = std::max<int>(HIWORD(lp), 1);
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

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace viewexer
