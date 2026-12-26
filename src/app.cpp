#include "app.h"
#include "loader.h"
#include "re_tex.h"

#include <commdlg.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <numeric>

namespace viewexer {

namespace {

const char* channel_name(ChannelMode m) {
    switch (m) {
    case ChannelMode::RGB: return "RGB";
    case ChannelMode::R:   return "Red";
    case ChannelMode::G:   return "Green";
    case ChannelMode::B:   return "Blue";
    case ChannelMode::A:   return "Alpha";
    }
    return "RGB";
}

const char* alpha_bg_name(AlphaBgMode m) {
    switch (m) {
    case AlphaBgMode::Checkerboard: return "Checkerboard";
    case AlphaBgMode::Black:        return "Black";
    case AlphaBgMode::MidGray:      return "Mid Gray";
    case AlphaBgMode::White:        return "White";
    }
    return "Checkerboard";
}

bool is_vfx_or_game_texture_path(const std::filesystem::path& path) {
    if (is_re_tex_path(path)) return true;
    std::wstring ext = path.extension().wstring();
    for (wchar_t& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    return ext == L".exr" || ext == L".tx" || ext == L".dds" ||
           ext == L".hdr" || ext == L".tga";
}

bool is_fileshelf_exe_name(const wchar_t* name) {
    if (!name || !*name) return false;
    return _wcsicmp(name, L"fileshelf.exe") == 0 ||
           _wcsicmp(name, L"file-explorer-re.exe") == 0;
}

bool is_process_fileshelf(DWORD pid) {
    if (pid == 0) return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;
    wchar_t path_buf[MAX_PATH * 2]{};
    DWORD len = _countof(path_buf);
    bool match = false;
    if (QueryFullProcessImageNameW(proc, 0, path_buf, &len) && len > 0) {
        const wchar_t* fname = wcsrchr(path_buf, L'\\');
        match = is_fileshelf_exe_name(fname ? (fname + 1) : path_buf);
    }
    CloseHandle(proc);
    return match;
}

bool is_launched_from_fileshelf() {
    const DWORD self_pid = GetCurrentProcessId();
    DWORD parent_pid = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == self_pid) {
                parent_pid = pe.th32ParentProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    if (parent_pid != 0) {
        if (is_process_fileshelf(parent_pid)) {
            CloseHandle(snap);
            return true;
        }
        // Fallback: check szExeFile in snapshot in case OpenProcess was denied.
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == parent_pid) {
                    const bool match = is_fileshelf_exe_name(pe.szExeFile);
                    CloseHandle(snap);
                    return match;
                }
            } while (Process32NextW(snap, &pe));
        }
    }
    CloseHandle(snap);
    return false;
}

bool is_foreground_fileshelf() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return is_process_fileshelf(pid);
}

} // namespace

bool App::init(HINSTANCE instance,
               const std::optional<std::filesystem::path>& initial_file,
               const std::optional<std::filesystem::path>& custom_ocio) {
    if (custom_ocio && !custom_ocio->empty()) {
        color_mgr_.set_custom_config(*custom_ocio);
    }
    WindowCallbacks wcb{};
    wcb.on_resize = [this](int w, int h) { on_resize(w, h); };
    wcb.on_mouse_move = [this](int x, int y, int mods) { on_mouse_move(x, y, mods); };
    wcb.on_mouse_leave = [this]() { on_mouse_leave(); };
    wcb.on_lbutton_down = [this](int x, int y, int mods) { on_lbutton_down(x, y, mods); };
    wcb.on_lbutton_up = [this](int x, int y, int mods) { on_lbutton_up(x, y, mods); };
    wcb.on_lbutton_dblclk = [this](int x, int y) { on_lbutton_dblclk(x, y); };
    wcb.on_mouse_wheel = [this](int x, int y, int delta, int mods) { on_mouse_wheel(x, y, delta, mods); };
    wcb.on_key_down = [this](UINT vk, int mods) { on_key_down(vk, mods); };
    wcb.on_file_drop = [this](const std::filesystem::path& p) {
        open_path(p, true, is_foreground_fileshelf());
    };
    wcb.on_paint = [this]() { render_frame(); };
    wcb.on_async_ready = [this]() { on_async_ready(); };
    wcb.is_point_on_hud = [this](int x, int y) {
        return hud_.is_pointer_over_hud(x, y, window_.width(), window_.height());
    };

    if (!window_.create(instance, L"View-exer", 1280, 720, std::move(wcb))) {
        return false;
    }

    if (!renderer_.init(window_.hwnd(), window_.width(), window_.height())) {
        return false;
    }

    HudCallbacks hcb{};
    hcb.on_minimize = [this]() { window_.minimize(); };
    hcb.on_toggle_maximize = [this]() { window_.toggle_maximize(); };
    hcb.on_close = [this]() { window_.close(); };
    hcb.on_open_file = [this]() { open_file_dialog(); };
    hcb.on_prev_image = [this]() {
        if (folder_.step_prev()) {
            nav_dir_ = -1;
            load_current_folder_image(false);
        }
    };
    hcb.on_next_image = [this]() {
        if (folder_.step_next()) {
            nav_dir_ = 1;
            load_current_folder_image(false);
        }
    };
    hcb.on_toggle_follow_window = [this]() { toggle_follow_image_size(); };
    hcb.on_fit_window = [this]() { fit_window_to_image(); };
    hcb.on_toggle_fullscreen = [this]() {
        window_.toggle_fullscreen();
        window_.request_redraw();
    };
    hcb.on_channel_change = [this](ChannelMode m) { set_channel(m); };
    hcb.on_ocio_toggle = [this]() { toggle_ocio_enabled(); };
    hcb.on_ocio_set_input = [this](const std::string& s) { set_ocio_input_space(s); };
    hcb.on_ocio_set_display = [this](const std::string& d) { set_ocio_display(d); };
    hcb.on_ocio_set_view = [this](const std::string& v) { set_ocio_view(v); };
    hud_.init(std::move(hcb));

    follow_image_size_ = window_.load_bool_setting(L"FollowImageSize", false);

    if (initial_file && !initial_file->empty()) {
        open_path(*initial_file, true, is_launched_from_fileshelf());
    }

    window_.show();
    render_frame();
    return true;
}

int App::run() {
    MSG msg{};
    while (true) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                shutting_down_.store(true);
                if (ocio_warm_thread_.joinable()) ocio_warm_thread_.join();
                preloader_.clear();
                hud_.shutdown();
                renderer_.shutdown();
                return static_cast<int>(msg.wParam);
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (hud_.update_tooltip_timer()) {
            render_frame();
        }

        const int tip_wait = hud_.tooltip_wait_ms();
        const bool anim_running = image_ && image_->is_animated() && !anim_paused_;
        if (anim_running) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= anim_next_tick_) {
                anim_frame_ = (anim_frame_ + 1) % image_->frames.size();
                renderer_.update_anim_frame(*image_, anim_frame_);
                const int delay_ms = std::max(16, image_->frames[anim_frame_].delay_ms);
                anim_next_tick_ = now + std::chrono::milliseconds(delay_ms);
                render_frame();
            }
            const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                anim_next_tick_ - std::chrono::steady_clock::now()).count();
            DWORD wait_ms = static_cast<DWORD>(std::clamp<long long>(rem, 1, 16));
            if (tip_wait >= 0) wait_ms = std::min(wait_ms, static_cast<DWORD>(std::max(1, tip_wait)));
            MsgWaitForMultipleObjects(0, nullptr, FALSE, wait_ms, QS_ALLINPUT);
        } else if (toast_active_) {
            render_frame();
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
        } else if (tip_wait >= 0) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(std::max(1, tip_wait)), QS_ALLINPUT);
        } else {
            WaitMessage();
        }
    }
}

bool App::open_path(const std::filesystem::path& path, bool autofit, bool prefer_fileshelf) {
    folder_.open_file(path, prefer_fileshelf);
    if (folder_.empty()) {
        show_toast("Unsupported or unreadable file");
        return false;
    }
    load_current_folder_image(autofit);
    if (folder_.has_ocio_files()) {
        start_ocio_background_warm();
    }
    return image_ != nullptr || is_showing_preview_ || load_generation_ > 0;
}

void App::open_file_dialog() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> dlg;
    // Uses COM CLSID_FileOpenDialog so fileshelf_dialog.dll intercepts it first when registered,
    // falling back seamlessly to Windows' native file dialog otherwise.
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&dlg))) && dlg) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->GetOptions(&opts))) {
            dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM);
        }
        static constexpr COMDLG_FILTERSPEC kFilters[] = {
            {L"Images & Textures", L"*.exr;*.tx;*.dds;*.tex;*.tex.*;*.avif;*.jxl;*.heic;*.heif;*.svg;*.png;*.jpg;*.jpeg;*.webp;*.tga;*.tif;*.tiff;*.bmp;*.gif;*.hdr;*.psd"},
            {L"RE Engine Textures (*.tex;*.tex.*)", L"*.tex;*.tex.*"},
            {L"OpenEXR / TX (*.exr;*.tx)", L"*.exr;*.tx"},
            {L"All Files", L"*.*"},
        };
        dlg->SetFileTypes(static_cast<UINT>(_countof(kFilters)), kFilters);
        dlg->SetFileTypeIndex(1);
        if (image_ && !image_->path.empty()) {
            const auto dir = image_->path.parent_path();
            ComPtr<IShellItem> folder_item;
            if (!dir.empty() && SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&folder_item))) && folder_item) {
                dlg->SetDefaultFolder(folder_item.Get());
            }
        }
        const HRESULT hr = dlg->Show(window_.hwnd());
        if (SUCCEEDED(hr)) {
            ComPtr<IShellItem> item;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR psz_path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz_path)) && psz_path) {
                    const std::filesystem::path chosen(psz_path);
                    CoTaskMemFree(psz_path);
                    const bool from_fileshelf = (GetModuleHandleW(L"fileshelf_dialog.dll") != nullptr);
                    open_path(chosen, true, from_fileshelf);
                }
            }
        }
        return;
    }

    // Last-resort fallback if COM IFileOpenDialog creation failed.
    wchar_t buf[MAX_PATH * 4]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = window_.hwnd();
    ofn.lpstrFilter =
        L"Images & Textures\0*.exr;*.tx;*.dds;*.tex;*.tex.*;*.avif;*.jxl;*.heic;*.heif;*.svg;*.png;*.jpg;*.jpeg;*.webp;*.tga;*.tif;*.tiff;*.bmp;*.gif;*.hdr;*.psd\0"
        L"RE Engine Textures (*.tex;*.tex.*)\0*.tex;*.tex.*\0"
        L"OpenEXR / TX (*.exr;*.tx)\0*.exr;*.tx\0"
        L"All Files\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = _countof(buf);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        open_path(std::filesystem::path(buf), true, false);
    }
}

int App::viewport_decode_max_dim() const {
    return std::clamp(std::max(window_.width(), window_.height()), 1280, 2560);
}

void App::load_current_folder_image(bool autofit) {
    const auto& path = folder_.current_path();
    if (path.empty()) return;

    const uint64_t gen = ++load_generation_;
    pending_autofit_ = autofit;
    full_res_requested_ = false;
    hud_.set_nav_availability(folder_.has_prev(), folder_.has_next());

    // Fast path: already decoded in preloader cache -> instant 0 ms swap!
    if (auto cached = preloader_.try_get(path)) {
        apply_loaded_image(std::move(cached), autofit, false, false);
        schedule_adjacent_prefetch();
        return;
    }

    // Cache miss: for everyday 8-bit formats, show Windows' existing cached Shell thumbnail
    // immediately (SIIGBF_INCACHEONLY -> 0 disk writes, <2 ms) while full-res decodes off the UI thread.
    // Skip for float/OCIO texture formats (.exr/.tx/.hdr/.tif) so they never flash an 8-bit
    // un-tonemapped thumbnail with OCIO OFF before popping to ACES OCIO ON.
    std::wstring ext_lower = path.extension().wstring();
    for (wchar_t& c : ext_lower) c = static_cast<wchar_t>(std::towlower(c));
    const bool is_ocio_texture =
        (ext_lower == L".exr" || ext_lower == L".tx" || ext_lower == L".hdr" ||
         ext_lower == L".tif" || ext_lower == L".tiff");

    if (!is_ocio_texture) {
        if (auto thumb = load_cached_shell_thumbnail(path, 1024)) {
            auto preview = std::make_shared<ImageData>(std::move(*thumb));
            apply_loaded_image(std::move(preview), false, true, false);
        } else {
            window_.set_title(path.filename().wstring() + L" - View-exer");
        }
    } else {
        window_.set_title(path.filename().wstring() + L" - View-exer");
    }

    // Queue high-priority async decode (viewport-scaled for large PNG/JPEG stills).
    const int max_dim = viewport_decode_max_dim();
    auto immediate = preloader_.request_load(path, gen, max_dim, [this](uint64_t g, CachedImage res) {
        {
            std::lock_guard<std::mutex> lock(async_mtx_);
            if (g >= ready_generation_) {
                ready_generation_ = g;
                ready_result_ = std::move(res);
                ready_preserve_view_ = false;
                has_ready_result_ = true;
            }
        }
        window_.post_async_ready();
    });

    if (immediate) {
        apply_loaded_image(std::move(immediate), autofit, false, false);
    }

    schedule_adjacent_prefetch();
}

void App::maybe_upgrade_full_res() {
    if (!image_ || is_showing_preview_ || !image_->is_downscaled || full_res_requested_) return;
    if (static_cast<float>(image_->orig_width()) * zoom_ <= static_cast<float>(image_->width) * 1.05f) {
        return;
    }

    full_res_requested_ = true;
    const uint64_t gen = load_generation_;
    const auto path = image_->path;
    auto immediate = preloader_.request_load(path, gen, 0, [this](uint64_t g, CachedImage res) {
        {
            std::lock_guard<std::mutex> lock(async_mtx_);
            if (g >= ready_generation_) {
                ready_generation_ = g;
                ready_result_ = std::move(res);
                ready_preserve_view_ = true;
                has_ready_result_ = true;
            }
        }
        window_.post_async_ready();
    });

    if (immediate) {
        apply_loaded_image(std::move(immediate), false, false, true);
    }
}

void App::apply_loaded_image(std::shared_ptr<const ImageData> img, bool autofit,
                             bool is_preview, bool preserve_view) {
    if (!img) return;
    image_ = std::move(img);
    is_showing_preview_ = is_preview;
    if (!is_preview && !image_->is_downscaled) {
        full_res_requested_ = false;
    }
    active_layer_ = 0;
    anim_frame_ = 0;
    anim_paused_ = false;
    if (!is_preview && image_->is_animated()) {
        anim_next_tick_ = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(16, image_->frames[0].delay_ms));
    }
    renderer_.upload_image(*image_, active_layer_);
    if (!is_preview) {
        ignore_alpha_ = is_vfx_or_game_texture_path(image_->path);
        apply_auto_color_routing();
    } else {
        ocio_enabled_ = false;
        renderer_.clear_ocio_shader();
    }

    (void)autofit;
    if (!preserve_view) {
        const int ow = image_->orig_width();
        const int oh = image_->orig_height();
        if (!is_preview && follow_image_size_ && ow > 0 && oh > 0) {
            const float aspect = static_cast<float>(ow) / static_cast<float>(oh);
            window_.set_locked_aspect(aspect);
            const int target_h = std::max(200, window_.height());
            const int target_w = std::max(1, static_cast<int>(std::round(static_cast<float>(target_h) * aspect)));
            window_.fit_to_aspect_size(target_w, target_h, aspect);
        } else if (!is_preview) {
            window_.set_locked_aspect(0.0f);
        }
        fit_to_window();
    }

    hud_.set_nav_availability(folder_.has_prev(), folder_.has_next());
    window_.set_title(image_->path.filename().wstring() + L" - View-exer");
    window_.request_redraw();
}

void App::on_async_ready() {
    uint64_t gen = 0;
    CachedImage res;
    bool preserve_view = false;
    {
        std::lock_guard<std::mutex> lock(async_mtx_);
        if (!has_ready_result_) return;
        gen = ready_generation_;
        res = std::move(ready_result_);
        preserve_view = ready_preserve_view_;
        has_ready_result_ = false;
    }

    // Ignore stale completions if the user already stepped to another image.
    if (gen != load_generation_) return;

    if (!res.image) {
        show_toast("Load failed: " + res.error);
        window_.request_redraw();
        return;
    }

    apply_loaded_image(std::move(res.image), pending_autofit_, false, preserve_view);
}

void App::schedule_adjacent_prefetch() {
    if (folder_.count() <= 1) return;
    if (folder_.has_ocio_files()) {
        const auto& cur = folder_.current_path();
        preloader_.prefetch({}, cur.empty() ? std::vector<std::filesystem::path>{}
                                            : std::vector<std::filesystem::path>{cur}, 0);
        return;
    }
    std::vector<std::filesystem::path> targets;
    std::vector<std::filesystem::path> keep;

    const auto& cur = folder_.current_path();
    if (!cur.empty()) keep.push_back(cur);

    const int d = (nav_dir_ < 0) ? -1 : 1;
    const int offsets[2] = {d, -d};
    for (int off : offsets) {
        auto p = folder_.peek_offset(off);
        if (!p.empty() && std::find(keep.begin(), keep.end(), p) == keep.end()) {
            targets.push_back(p);
            keep.push_back(p);
        }
    }
    preloader_.prefetch(targets, keep, viewport_decode_max_dim());
}

void App::set_active_layer(size_t index) {
    if (!image_ || image_->layer_count() <= 1) return;
    active_layer_ = index % image_->layer_count();
    renderer_.upload_image(*image_, active_layer_);
    apply_auto_color_routing();

    const auto* layer = image_->get_layer(active_layer_);
    if (layer) {
        std::string msg = "Layer: " + layer->name;
        if (layer->is_data) msg += " [DATA]";
        show_toast(msg);
    }
    window_.request_redraw();
}

void App::cycle_layer(int delta) {
    if (!image_ || image_->layer_count() <= 1) return;
    const size_t n = image_->layer_count();
    const size_t next = (active_layer_ + n + static_cast<size_t>(delta % static_cast<int>(n))) % n;
    set_active_layer(next);
}

void App::step_anim_frame(int delta) {
    if (!image_ || !image_->is_animated()) return;
    anim_paused_ = true;
    const size_t n = image_->frames.size();
    const int step = delta % static_cast<int>(n);
    anim_frame_ = (anim_frame_ + n + static_cast<size_t>(step)) % n;
    renderer_.update_anim_frame(*image_, anim_frame_);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Frame %zu / %zu (Paused)", anim_frame_ + 1, n);
    show_toast(buf);
    window_.request_redraw();
}

bool App::ensure_color_manager() {
    std::lock_guard<std::mutex> lock(ocio_init_mtx_);
    if (color_mgr_.is_ready()) return true;
    if (ocio_attempted_init_) return false;
    ocio_attempted_init_ = true;
    if (color_mgr_.init()) {
        ocio_display_ = color_mgr_.default_display();
        ocio_view_ = color_mgr_.default_view();
        ocio_input_space_ = color_mgr_.default_linear_space();
        return true;
    }
    return false;
}

void App::start_ocio_background_warm() {
    bool expected = false;
    if (!ocio_warm_started_.compare_exchange_strong(expected, true)) {
        return;
    }
    ocio_warm_thread_ = std::thread([this]() {
        if (shutting_down_.load()) return;
        if (!ensure_color_manager()) return;

        const std::string disp = color_mgr_.default_display();
        const std::string view = color_mgr_.default_view();
        const std::vector<std::string> common_inputs = {
            color_mgr_.default_linear_space(),
            "scene-linear Rec.709-sRGB",
            "Linear Rec.709 (sRGB)",
            "Raw",
        };
        const auto& available = color_mgr_.color_spaces();
        for (const auto& cs : common_inputs) {
            if (shutting_down_.load()) return;
            if (cs.empty()) continue;
            if (std::find(available.begin(), available.end(), cs) == available.end()) continue;
            auto shader = color_mgr_.build_gpu_shader(cs, disp, view);
            if (shader.valid() && !shutting_down_.load()) {
                renderer_.precompile_ocio_shader(shader);
            }
        }
    });
}

void App::apply_auto_color_routing() {
    if (!image_) {
        ocio_enabled_ = false;
        renderer_.clear_ocio_shader();
        return;
    }

    const bool is_data = image_->is_layer_data(active_layer_);
    // Only load OpenColorIO on demand for float/HDR non-data images (keeps idle & 8-bit RAM low).
    if (!image_->is_float || is_data) {
        ocio_enabled_ = false;
        renderer_.clear_ocio_shader();
        return;
    }

    if (!ensure_color_manager()) {
        ocio_enabled_ = false;
        renderer_.clear_ocio_shader();
        return;
    }

    ocio_input_space_ = color_mgr_.resolve_auto_input_space(*image_);
    ocio_enabled_ = true;
    rebuild_ocio_shader();
}

void App::rebuild_ocio_shader() {
    if (!ocio_enabled_ || !ensure_color_manager()) {
        renderer_.clear_ocio_shader();
        return;
    }
    const std::string key = ocio_input_space_ + "|" + ocio_display_ + "|" + ocio_view_;
    if (renderer_.activate_cached_ocio_shader(key)) {
        return;
    }
    auto shader = color_mgr_.build_gpu_shader(ocio_input_space_, ocio_display_, ocio_view_);
    if (!renderer_.set_ocio_shader(shader)) {
        ocio_enabled_ = false;
        show_toast("OCIO shader compile failed (fallback sRGB)");
    }
}

void App::toggle_ocio_enabled() {
    if (!ensure_color_manager()) return;
    ocio_enabled_ = !ocio_enabled_;
    if (ocio_enabled_) {
        if (ocio_input_space_.empty() && image_) {
            ocio_input_space_ = color_mgr_.resolve_auto_input_space(*image_);
        }
        rebuild_ocio_shader();
        show_toast("OCIO: ON (" + ocio_input_space_ + " -> " + ocio_view_ + ")");
    } else {
        renderer_.clear_ocio_shader();
        show_toast("OCIO: OFF");
    }
    window_.request_redraw();
}

void App::set_ocio_input_space(const std::string& space) {
    if (!ensure_color_manager() || space.empty()) return;
    ocio_input_space_ = space;
    ocio_enabled_ = true;
    rebuild_ocio_shader();
    show_toast("OCIO Input: " + ocio_input_space_);
    window_.request_redraw();
}

void App::set_ocio_display(const std::string& display) {
    if (!ensure_color_manager() || display.empty()) return;
    ocio_display_ = display;
    const auto views = color_mgr_.views_for_display(ocio_display_);
    if (!views.empty() && std::find(views.begin(), views.end(), ocio_view_) == views.end()) {
        ocio_view_ = views.front();
    }
    if (ocio_input_space_.empty() && image_) {
        ocio_input_space_ = color_mgr_.resolve_auto_input_space(*image_);
    }
    ocio_enabled_ = true;
    rebuild_ocio_shader();
    show_toast("OCIO Display: " + ocio_display_ + " / " + ocio_view_);
    window_.request_redraw();
}

void App::set_ocio_view(const std::string& view) {
    if (!ensure_color_manager() || view.empty()) return;
    ocio_view_ = view;
    if (ocio_input_space_.empty() && image_) {
        ocio_input_space_ = color_mgr_.resolve_auto_input_space(*image_);
    }
    ocio_enabled_ = true;
    rebuild_ocio_shader();
    show_toast("OCIO View: " + ocio_display_ + " / " + ocio_view_);
    window_.request_redraw();
}

void App::cycle_ocio_view(int delta) {
    if (!ensure_color_manager()) return;
    if (ocio_input_space_.empty() && image_) {
        ocio_input_space_ = color_mgr_.resolve_auto_input_space(*image_);
    }
    auto views = color_mgr_.views_for_display(ocio_display_);
    if (views.empty()) return;

    size_t idx = 0;
    for (size_t i = 0; i < views.size(); ++i) {
        if (views[i] == ocio_view_) {
            idx = i;
            break;
        }
    }
    idx = (idx + views.size() + static_cast<size_t>(delta % static_cast<int>(views.size()))) % views.size();
    ocio_view_ = views[idx];
    ocio_enabled_ = true;
    rebuild_ocio_shader();
    show_toast("OCIO View: " + ocio_display_ + " / " + ocio_view_);
    window_.request_redraw();
}

void App::cycle_ocio_input_space(int delta) {
    if (!ensure_color_manager()) return;
    const auto& spaces = color_mgr_.color_spaces();
    if (spaces.empty()) return;

    size_t idx = 0;
    for (size_t i = 0; i < spaces.size(); ++i) {
        if (spaces[i] == ocio_input_space_) {
            idx = i;
            break;
        }
    }
    idx = (idx + spaces.size() + static_cast<size_t>(delta % static_cast<int>(spaces.size()))) % spaces.size();
    ocio_input_space_ = spaces[idx];
    ocio_enabled_ = true;
    rebuild_ocio_shader();
    show_toast("OCIO Input: " + ocio_input_space_);
    window_.request_redraw();
}

void App::fit_to_window() {
    if (!image_) return;
    const float sx = static_cast<float>(window_.width()) / static_cast<float>(image_->orig_width());
    const float sy = static_cast<float>(window_.height()) / static_cast<float>(image_->orig_height());
    zoom_ = std::min(sx, sy);
    pan_x_ = 0.0f;
    pan_y_ = 0.0f;
    fitted_ = true;
    maybe_upgrade_full_res();
    window_.request_redraw();
}

void App::set_actual_size() {
    if (!image_) return;
    const int ow = image_->orig_width();
    const int oh = image_->orig_height();
    if (follow_image_size_ && !window_.is_fullscreen() && !window_.is_maximized() &&
        ow > 0 && oh > 0) {
        const float aspect = static_cast<float>(ow) / static_cast<float>(oh);
        fitted_ = false;
        window_.fit_to_aspect_size(ow, oh, aspect);
    }
    zoom_ = 1.0f;
    pan_x_ = 0.0f;
    pan_y_ = 0.0f;
    fitted_ = false;
    maybe_upgrade_full_res();
    window_.request_redraw();
}

void App::fit_window_to_image() {
    if (!image_ || zoom_ <= 0.0f) return;
    const int target_w = static_cast<int>(std::round(image_->orig_width() * zoom_));
    const int target_h = static_cast<int>(std::round(image_->orig_height() * zoom_));
    const float preserved_zoom = zoom_;
    const bool was_fitted = fitted_;
    fitted_ = false;
    window_.fit_to_size(target_w, target_h);
    pan_x_ = 0.0f;
    pan_y_ = 0.0f;
    zoom_ = preserved_zoom;
    fitted_ = was_fitted &&
              std::abs(window_.width() - target_w) <= 1 &&
              std::abs(window_.height() - target_h) <= 1;
    window_.request_redraw();
}

void App::toggle_follow_image_size() {
    follow_image_size_ = !follow_image_size_;
    window_.save_bool_setting(L"FollowImageSize", follow_image_size_);
    const int ow = image_ ? image_->orig_width() : 0;
    const int oh = image_ ? image_->orig_height() : 0;
    if (follow_image_size_ && image_ && ow > 0 && oh > 0 && zoom_ > 0.0f) {
        const float aspect = static_cast<float>(ow) / static_cast<float>(oh);
        window_.set_locked_aspect(aspect);
        const int target_w = static_cast<int>(std::round(ow * zoom_));
        const int target_h = static_cast<int>(std::round(oh * zoom_));
        const float preserved_zoom = zoom_;
        fitted_ = false;
        const bool exact_fit = window_.fit_to_aspect_size(target_w, target_h, aspect);
        zoom_ = preserved_zoom;
        if (exact_fit) {
            pan_x_ = 0.0f;
            pan_y_ = 0.0f;
            fitted_ = true;
        }
    } else {
        window_.set_locked_aspect(0.0f);
    }
    window_.request_redraw();
}

void App::zoom_at(int cursor_x, int cursor_y, float factor) {
    if (!image_) return;
    const float old_zoom = zoom_;
    const float new_zoom = std::clamp(old_zoom * factor, 0.02f, 64.0f);
    const int ow = image_->orig_width();
    const int oh = image_->orig_height();

    if (follow_image_size_ && !window_.is_fullscreen() && !window_.is_maximized() &&
        ow > 0 && oh > 0) {
        const float aspect = static_cast<float>(ow) / static_cast<float>(oh);
        const int target_w = static_cast<int>(std::round(ow * new_zoom));
        const int target_h = static_cast<int>(std::round(oh * new_zoom));
        const bool was_fitted = fitted_;
        fitted_ = false;
        if (window_.fit_to_aspect_size(target_w, target_h, aspect)) {
            zoom_ = new_zoom;
            pan_x_ = 0.0f;
            pan_y_ = 0.0f;
            fitted_ = true;
            maybe_upgrade_full_res();
            window_.request_redraw();
            return;
        }
        const float ratio = new_zoom / old_zoom;
        const float cx = cursor_x - window_.width() * 0.5f;
        const float cy = cursor_y - window_.height() * 0.5f;
        if (was_fitted) {
            pan_x_ = 0.0f;
            pan_y_ = 0.0f;
        }
        pan_x_ = cx - (cx - pan_x_) * ratio;
        pan_y_ = cy - (cy - pan_y_) * ratio;
        zoom_ = new_zoom;
        fitted_ = false;
        maybe_upgrade_full_res();
        window_.request_redraw();
        return;
    }

    const float ratio = new_zoom / old_zoom;
    const float cx = cursor_x - window_.width() * 0.5f;
    const float cy = cursor_y - window_.height() * 0.5f;
    pan_x_ = cx - (cx - pan_x_) * ratio;
    pan_y_ = cy - (cy - pan_y_) * ratio;
    zoom_ = new_zoom;
    fitted_ = false;
    maybe_upgrade_full_res();
    window_.request_redraw();
}

void App::set_channel(ChannelMode mode) {
    channel_ = mode;
    show_toast(std::string("Channel: ") + channel_name(mode));
    window_.request_redraw();
}

void App::set_exposure(float ev) {
    exposure_ = std::clamp(ev, -10.0f, 10.0f);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Exposure: %+.1f EV", exposure_);
    show_toast(buf);
    window_.request_redraw();
}

void App::show_toast(const std::string& text) {
    toast_text_ = text;
    toast_start_ = std::chrono::steady_clock::now();
    toast_active_ = true;
    window_.request_redraw();
}

bool App::screen_to_image(int sx, int sy, int& out_ix, int& out_iy) const {
    if (!image_ || zoom_ <= 0.0f) return false;
    const int ow = image_->orig_width();
    const int oh = image_->orig_height();
    if (ow <= 0 || oh <= 0) return false;
    const float cx = window_.width() * 0.5f + pan_x_;
    const float cy = window_.height() * 0.5f + pan_y_;
    const float img_left = cx - (ow * zoom_) * 0.5f;
    const float img_top = cy - (oh * zoom_) * 0.5f;
    const float fx = (sx - img_left) / (ow * zoom_);
    const float fy = (sy - img_top) / (oh * zoom_);
    if (fx < 0.0f || fy < 0.0f || fx >= 1.0f || fy >= 1.0f) return false;
    out_ix = std::clamp(static_cast<int>(std::floor(fx * image_->width)), 0, image_->width - 1);
    out_iy = std::clamp(static_cast<int>(std::floor(fy * image_->height)), 0, image_->height - 1);
    return true;
}

std::vector<std::string> App::build_stats_lines() const {
    std::vector<std::string> lines;
    if (!image_) return lines;

    char buf[256];
    std::snprintf(buf, sizeof(buf), "File:   %s  [%zu/%zu]",
                  path_to_utf8(image_->path.filename()).c_str(),
                  folder_.count() ? (folder_.current_index() + 1) : 0,
                  folder_.count());
    lines.emplace_back(buf);

    std::snprintf(buf, sizeof(buf), "Image:  %dx%d  %s%s%s  (%d-bit, %d ch)",
                  image_->orig_width(), image_->orig_height(),
                  image_->format_name.c_str(),
                  image_->compression_name.empty() ? "" : " / ",
                  image_->compression_name.c_str(),
                  image_->bit_depth, image_->source_channels);
    lines.emplace_back(buf);

    if (image_->is_float) {
        const auto* layer = image_->get_layer(active_layer_);
        std::snprintf(buf, sizeof(buf), "Layer:  %s (%zu/%zu)%s",
                      layer ? layer->name.c_str() : "RGBA",
                      active_layer_ + 1, image_->layer_count(),
                      (layer && layer->is_data) ? "  [DATA - Raw]" : "");
        lines.emplace_back(buf);
    }

    if (ocio_enabled_ && !image_->is_layer_data(active_layer_)) {
        std::snprintf(buf, sizeof(buf), "OCIO:   ON  |  %s -> %s / %s",
                      ocio_input_space_.c_str(), ocio_display_.c_str(), ocio_view_.c_str());
    } else {
        std::snprintf(buf, sizeof(buf), "OCIO:   OFF (%s)",
                      image_->is_layer_data(active_layer_) ? "Data layer bypass" : "Direct");
    }
    lines.emplace_back(buf);

    std::snprintf(buf, sizeof(buf), "View:   Zoom %.0f%%  |  EV %+.2f  |  Ch: %s  |  Cache: %.1f MiB",
                  zoom_ * 100.0f, exposure_, channel_name(channel_),
                  static_cast<double>(preloader_.cached_bytes()) / (1024.0 * 1024.0));
    lines.emplace_back(buf);

    if (image_->is_animated()) {
        std::snprintf(buf, sizeof(buf), "Anim:   Frame %zu / %zu  (%d ms)%s",
                      anim_frame_ + 1, image_->frames.size(),
                      image_->frames[anim_frame_].delay_ms,
                      anim_paused_ ? "  [Paused]" : "");
        lines.emplace_back(buf);
    }

    int ix = 0, iy = 0;
    float rgba[4]{};
    const size_t sample_idx = image_->is_animated() ? anim_frame_ : active_layer_;
    if (screen_to_image(mouse_x_, mouse_y_, ix, iy) &&
        image_->sample_pixel(ix, iy, sample_idx, rgba)) {
        std::snprintf(buf, sizeof(buf), "Pixel:  (%d, %d)  Raw: R %.4f  G %.4f  B %.4f  A %.4f",
                      ix, iy, rgba[0], rgba[1], rgba[2], rgba[3]);
        lines.emplace_back(buf);

        if (ocio_enabled_ && !image_->is_layer_data(active_layer_)) {
            float disp[4] = {
                rgba[0] * std::exp2(exposure_),
                rgba[1] * std::exp2(exposure_),
                rgba[2] * std::exp2(exposure_),
                rgba[3]
            };
            if (color_mgr_.transform_pixel_cpu(ocio_input_space_, ocio_display_, ocio_view_, disp)) {
                std::snprintf(buf, sizeof(buf), "        Display:  R %.3f  G %.3f  B %.3f",
                              disp[0], disp[1], disp[2]);
                lines.emplace_back(buf);
            }
        }
    }

    return lines;
}

std::vector<HudMetaSection> App::build_info_sections() const {
    std::vector<HudMetaSection> sections;
    if (!image_) return sections;

    auto fmt_bytes = [](uint64_t bytes) -> std::string {
        char b[48];
        if (bytes < 1024ULL) {
            std::snprintf(b, sizeof(b), "%llu B", static_cast<unsigned long long>(bytes));
        } else if (bytes < 1024ULL * 1024ULL) {
            std::snprintf(b, sizeof(b), "%.1f KB", static_cast<double>(bytes) / 1024.0);
        } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
            std::snprintf(b, sizeof(b), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        } else {
            std::snprintf(b, sizeof(b), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
        }
        return b;
    };

    // --- FILE ---
    HudMetaSection file_sec{};
    file_sec.title = "FILE";
    file_sec.rows.push_back({"Name", path_to_utf8(image_->path.filename())});
    if (image_->path.has_parent_path()) {
        file_sec.rows.push_back({"Folder", path_to_utf8(image_->path.parent_path())});
    }
    if (image_->file_size > 0) {
        file_sec.rows.push_back({"Size", fmt_bytes(image_->file_size)});
    }
    if (folder_.count() > 0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%zu / %zu", folder_.current_index() + 1, folder_.count());
        file_sec.rows.push_back({"Index", buf});
    }
    {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(image_->path.c_str(), GetFileExInfoStandard, &fad)) {
            FILETIME local_ft{};
            SYSTEMTIME st{};
            if (FileTimeToLocalFileTime(&fad.ftLastWriteTime, &local_ft) &&
                FileTimeToSystemTime(&local_ft, &st)) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u",
                              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
                file_sec.rows.push_back({"Modified", buf});
            }
        }
    }
    sections.push_back(std::move(file_sec));

    // --- IMAGE ---
    HudMetaSection img_sec{};
    img_sec.title = "IMAGE";
    {
        std::string fmt = image_->format_name;
        if (!image_->compression_name.empty()) {
            fmt += " (" + image_->compression_name + ")";
        }
        img_sec.rows.push_back({"Format", fmt});
    }
    {
        const int ow = image_->orig_width();
        const int oh = image_->orig_height();
        char buf[64];
        const double mp = (static_cast<double>(ow) * oh) / 1'000'000.0;
        if (mp >= 0.1) {
            std::snprintf(buf, sizeof(buf), "%d x %d (%.1f MP)", ow, oh, mp);
        } else {
            std::snprintf(buf, sizeof(buf), "%d x %d", ow, oh);
        }
        img_sec.rows.push_back({"Dimensions", buf});
    }
    if (image_->dpi_x > 0) {
        char buf[32];
        if (image_->dpi_y > 0 && image_->dpi_y != image_->dpi_x) {
            std::snprintf(buf, sizeof(buf), "%d x %d dpi", image_->dpi_x, image_->dpi_y);
        } else {
            std::snprintf(buf, sizeof(buf), "%d dpi", image_->dpi_x);
        }
        img_sec.rows.push_back({"Resolution", buf});
    }
    if (image_->orig_width() > 0 && image_->orig_height() > 0) {
        const int ow = image_->orig_width();
        const int oh = image_->orig_height();
        const int g = std::gcd(ow, oh);
        const int rw = ow / g;
        const int rh = oh / g;
        char buf[32];
        if (rw <= 32 && rh <= 32) {
            std::snprintf(buf, sizeof(buf), "%d:%d", rw, rh);
        } else {
            std::snprintf(buf, sizeof(buf), "%.2f:1",
                          static_cast<double>(ow) / static_cast<double>(oh));
        }
        img_sec.rows.push_back({"Aspect", buf});
    }
    {
        int depth = image_->bit_depth;
        if (const auto* layer = image_->get_layer(active_layer_)) {
            depth = layer->is_half ? 16 : 32;
        }
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%d-bit %s", depth, image_->is_float ? "float" : "int");
        img_sec.rows.push_back({"Bit Depth", buf});
    }
    {
        const int ch = image_->source_channels;
        char buf[32];
        const char* desc = (ch == 4) ? "RGBA" : (ch == 3) ? "RGB" : (ch == 2) ? "Gray+A" : (ch == 1) ? "Gray" : "";
        if (*desc) {
            std::snprintf(buf, sizeof(buf), "%d (%s)", ch, desc);
        } else {
            std::snprintf(buf, sizeof(buf), "%d", ch);
        }
        img_sec.rows.push_back({"Channels", buf});
    }
    {
        const double mib = static_cast<double>(image_->memory_bytes()) / (1024.0 * 1024.0);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.1f MiB", mib);
        img_sec.rows.push_back({"Memory", buf});
    }
    if (image_->is_float && image_->layer_count() > 0) {
        const auto* layer = image_->get_layer(active_layer_);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%s (%zu/%zu)%s",
                      layer ? layer->name.c_str() : "RGBA",
                      active_layer_ + 1, image_->layer_count(),
                      (layer && layer->is_data) ? " [Data]" : "");
        img_sec.rows.push_back({"Layer", buf});
    }
    if (image_->is_animated()) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%zu / %zu (%d ms)%s",
                      anim_frame_ + 1, image_->frames.size(),
                      image_->frames[anim_frame_].delay_ms,
                      anim_paused_ ? " [Paused]" : "");
        img_sec.rows.push_back({"Animation", buf});
    }
    sections.push_back(std::move(img_sec));

    // --- EXIF ---
    if (!image_->exif.empty()) {
        const auto& ex = image_->exif;
        HudMetaSection exif_sec{};
        exif_sec.title = "EXIF";
        auto add_if = [&](const char* lbl, const std::string& val) {
            if (!val.empty()) exif_sec.rows.push_back({lbl, val});
        };
        add_if("Camera", ex.camera);
        add_if("Lens", ex.lens);
        add_if("Taken", ex.date_taken);
        add_if("Focal", ex.focal_length);
        add_if("35mm Focal", ex.focal_length_35mm);
        add_if("Aperture", ex.aperture);
        add_if("Shutter", ex.exposure_time);
        add_if("ISO", ex.iso);
        add_if("Exp. Bias", ex.exposure_bias);
        add_if("Flash", ex.flash);
        add_if("Metering", ex.metering);
        add_if("WB", ex.white_balance);
        add_if("Software", ex.software);
        add_if("Artist", ex.artist);
        add_if("Copyright", ex.copyright);
        if (!exif_sec.rows.empty()) {
            sections.push_back(std::move(exif_sec));
        }
    }

    // --- COLOR & VIEW ---
    HudMetaSection view_sec{};
    view_sec.title = "COLOR & VIEW";
    if (ocio_enabled_ && !image_->is_layer_data(active_layer_)) {
        view_sec.rows.push_back({"Input", ocio_input_space_});
        view_sec.rows.push_back({"View", ocio_display_ + " / " + ocio_view_});
    } else if (image_->is_layer_data(active_layer_)) {
        view_sec.rows.push_back({"Color", "Raw (Data bypass)"});
    } else if (!image_->detected_colorspace.empty()) {
        view_sec.rows.push_back({"Color", image_->detected_colorspace});
    } else {
        view_sec.rows.push_back({"Color", "Direct (sRGB)"});
    }
    view_sec.rows.push_back({"Channel", channel_name(channel_)});
    if (image_->is_float || std::fabs(exposure_) > 1e-4f) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%+.2f EV", exposure_);
        view_sec.rows.push_back({"Exposure", buf});
    }
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.0f%%%s", zoom_ * 100.0f, fitted_ ? " (Fit)" : "");
        view_sec.rows.push_back({"Zoom", buf});
    }
    sections.push_back(std::move(view_sec));

    return sections;
}

const HudHistogram& App::get_or_build_histogram() {
    if (!image_ || !image_->valid()) {
        hist_image_ = nullptr;
        hist_cache_.valid = false;
        return hist_cache_;
    }

    const bool same_key = (hist_image_ == image_.get()) &&
                          (hist_layer_ == active_layer_) &&
                          (hist_frame_ == anim_frame_) &&
                          (!image_->is_float || std::fabs(hist_exposure_ - exposure_) < 1e-4f);
    if (same_key && hist_cache_.valid) {
        return hist_cache_;
    }

    hist_image_ = image_.get();
    hist_layer_ = active_layer_;
    hist_frame_ = anim_frame_;
    hist_exposure_ = exposure_;
    hist_cache_ = {};

    const int w = image_->width;
    const int h = image_->height;
    const uint64_t total_px = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    const int step = std::max(1, static_cast<int>(std::sqrt(static_cast<double>(total_px) / 250000.0)));

    uint32_t cr[256]{}, cg[256]{}, cb[256]{};

    if (!image_->is_float) {
        const auto& px = image_->is_animated()
                             ? image_->frames[anim_frame_ < image_->frames.size() ? anim_frame_ : 0].u8_rgba
                             : image_->u8_rgba;
        if (px.size() >= total_px * 4) {
            for (int y = 0; y < h; y += step) {
                const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
                for (int x = 0; x < w; x += step) {
                    const size_t i = row_off + static_cast<size_t>(x) * 4;
                    ++cr[px[i]];
                    ++cg[px[i + 1]];
                    ++cb[px[i + 2]];
                }
            }
        }
    } else {
        const bool is_data = image_->is_layer_data(active_layer_);
        const float gain = is_data ? 1.0f : std::exp2(exposure_);
        auto to_bin = [&](float v) -> int {
            v = std::clamp(v * gain, 0.0f, 1.0f);
            if (!is_data) v = std::pow(v, 1.0f / 2.2f);
            return std::clamp(static_cast<int>(v * 255.0f + 0.5f), 0, 255);
        };
        float rgba[4]{};
        for (int y = 0; y < h; y += step) {
            for (int x = 0; x < w; x += step) {
                if (image_->sample_pixel(x, y, active_layer_, rgba)) {
                    ++cr[to_bin(rgba[0])];
                    ++cg[to_bin(rgba[1])];
                    ++cb[to_bin(rgba[2])];
                }
            }
        }
    }

    uint32_t peak = 0;
    for (int i = 1; i < 255; ++i) {
        peak = std::max(peak, std::max(cr[i], std::max(cg[i], cb[i])));
    }
    if (peak == 0) {
        peak = std::max({cr[0], cg[0], cb[0], cr[255], cg[255], cb[255]});
    }
    if (peak > 0) {
        const float inv = 1.0f / static_cast<float>(peak);
        for (int i = 0; i < 256; ++i) {
            hist_cache_.r[i] = std::min(1.0f, static_cast<float>(cr[i]) * inv);
            hist_cache_.g[i] = std::min(1.0f, static_cast<float>(cg[i]) * inv);
            hist_cache_.b[i] = std::min(1.0f, static_cast<float>(cb[i]) * inv);
        }
        hist_cache_.valid = true;
    }
    return hist_cache_;
}

void App::on_resize(int w, int h) {
    renderer_.resize(w, h);
    if (fitted_ && image_) {
        fit_to_window();
    } else {
        maybe_upgrade_full_res();
        window_.request_redraw();
    }
}

void App::on_mouse_move(int x, int y, int mods) {
    mouse_x_ = x;
    mouse_y_ = y;

    if (panning_) {
        pan_x_ += static_cast<float>(x - drag_last_x_);
        pan_y_ += static_cast<float>(y - drag_last_y_);
        drag_last_x_ = x;
        drag_last_y_ = y;
        fitted_ = false;
        window_.request_redraw();
        return;
    }

    hud_.on_mouse_move(x, y, window_.width(), window_.height(), mods);
    window_.request_redraw();
}

void App::on_mouse_leave() {
    mouse_x_ = -1;
    mouse_y_ = -1;
    hud_.on_mouse_leave();
    window_.request_redraw();
}

void App::on_lbutton_down(int x, int y, int mods) {
    if (hud_.on_mouse_down(x, y, window_.width(), window_.height(), mods)) {
        window_.request_redraw();
        return;
    }

    if (!image_) {
        window_.begin_drag_move();
        return;
    }

    const bool in_top_drag = (y >= 0 && y < HudOverlay::top_bar_height());
    const bool in_bottom_drag = hud_.is_bottom_bar_visible() &&
                                (y >= window_.height() - HudOverlay::bottom_bar_height());
    const bool follow_fits = follow_image_size_ &&
                             image_->orig_width() * zoom_ <= window_.width() + 1.0f &&
                             image_->orig_height() * zoom_ <= window_.height() + 1.0f;
    if (in_top_drag || in_bottom_drag || follow_fits) {
        window_.begin_drag_move();
        return;
    }

    panning_ = true;
    drag_last_x_ = x;
    drag_last_y_ = y;
}

void App::on_lbutton_up(int x, int y, int mods) {
    if (panning_) {
        panning_ = false;
        return;
    }
    if (hud_.on_mouse_up(x, y, window_.width(), window_.height(), mods)) {
        window_.request_redraw();
    }
}

void App::on_lbutton_dblclk(int x, int y) {
    // Treat rapid repeated clicks on HUD buttons (e.g. Next/Prev) as normal clicks
    // rather than swallowing the second click as a canvas double-click.
    if (hud_.on_mouse_down(x, y, window_.width(), window_.height(), 0)) {
        window_.request_redraw();
        return;
    }
    if (hud_.is_pointer_over_hud(x, y, window_.width(), window_.height())) {
        return;
    }
    if (y >= 0 && y < HudOverlay::top_bar_height()) {
        window_.toggle_maximize();
        return;
    }
    if (!image_) return;
    if (fitted_) {
        set_actual_size();
    } else {
        fit_to_window();
    }
}

void App::on_mouse_wheel(int x, int y, int delta, int mods) {
    if (hud_.on_mouse_wheel(x, y, window_.width(), window_.height(), delta, mods)) {
        window_.request_redraw();
        return;
    }
    const float steps = static_cast<float>(delta) / 120.0f;
    zoom_at(x, y, std::pow(1.15f, steps));
}

void App::on_key_down(UINT vk, int mods) {
    const bool shift = (mods & 1) != 0;
    const bool ctrl = (mods & 2) != 0;

    if (ctrl && vk == 'O') {
        open_file_dialog();
        return;
    }
    if (ctrl && (vk == '0' || vk == VK_NUMPAD0)) {
        fit_to_window();
        show_toast("Fit");
        return;
    }

    switch (vk) {
    case VK_RIGHT:
        if (folder_.step_next()) {
            nav_dir_ = 1;
            load_current_folder_image(false);
        }
        break;
    case VK_LEFT:
        if (folder_.step_prev()) {
            nav_dir_ = -1;
            load_current_folder_image(false);
        }
        break;
    case VK_SPACE:
        if (image_ && image_->is_animated()) {
            anim_paused_ = !anim_paused_;
            if (!anim_paused_) {
                anim_next_tick_ = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(std::max(16, image_->frames[anim_frame_].delay_ms));
            }
            show_toast(anim_paused_ ? "Paused" : "Playing");
        }
        break;
    case VK_OEM_PERIOD: // '.' step forward one animation frame
        step_anim_frame(1);
        break;
    case VK_OEM_COMMA: // ',' step backward one animation frame
        step_anim_frame(-1);
        break;
    case VK_TAB:
        cycle_layer(shift ? -1 : 1);
        break;
    case VK_NEXT: // PageDown
        cycle_layer(1);
        break;
    case VK_PRIOR: // PageUp
        cycle_layer(-1);
        break;
    case 'O':
        if (shift) {
            cycle_ocio_input_space(1);
        } else if (ensure_color_manager()) {
            ocio_enabled_ = !ocio_enabled_;
            if (ocio_enabled_) {
                if (image_) ocio_input_space_ = color_mgr_.resolve_auto_input_space(*image_);
                rebuild_ocio_shader();
                show_toast("OCIO: ON (" + ocio_input_space_ + " -> " + ocio_view_ + ")");
            } else {
                renderer_.clear_ocio_shader();
                show_toast("OCIO: OFF");
            }
            window_.request_redraw();
        }
        break;
    case 'V':
        cycle_ocio_view(shift ? -1 : 1);
        break;
    case 'I':
        hud_.toggle_info();
        window_.request_redraw();
        break;
    case 'H':
        hud_.toggle_histogram();
        window_.request_redraw();
        break;
    case 'F':
        fit_to_window();
        show_toast("Fit");
        break;
    case '1':
        set_actual_size();
        show_toast("100%");
        break;
    case 'R':
        set_channel(channel_ == ChannelMode::R ? ChannelMode::RGB : ChannelMode::R);
        break;
    case 'G':
        set_channel(channel_ == ChannelMode::G ? ChannelMode::RGB : ChannelMode::G);
        break;
    case 'B':
        set_channel(channel_ == ChannelMode::B ? ChannelMode::RGB : ChannelMode::B);
        break;
    case 'A':
        set_channel(channel_ == ChannelMode::A ? ChannelMode::RGB : ChannelMode::A);
        break;
    case 'C':
        set_channel(ChannelMode::RGB);
        break;
    case VK_OEM_4: // '['
        set_exposure(exposure_ - 0.5f);
        break;
    case VK_OEM_6: // ']'
        set_exposure(exposure_ + 0.5f);
        break;
    case '0':
        set_exposure(0.0f);
        break;
    case 'P':
        if (ignore_alpha_) {
            ignore_alpha_ = false;
            premult_alpha_ = false;
            show_toast("Alpha: Straight");
        } else if (!premult_alpha_) {
            premult_alpha_ = true;
            show_toast("Alpha: Premultiplied");
        } else {
            ignore_alpha_ = true;
            premult_alpha_ = false;
            show_toast("Alpha: Ignored (Opaque RGB)");
        }
        window_.request_redraw();
        break;
    case 'T':
        alpha_bg_ = static_cast<AlphaBgMode>((static_cast<int>(alpha_bg_) + 1) % 4);
        show_toast(std::string("Background: ") + alpha_bg_name(alpha_bg_));
        window_.request_redraw();
        break;
    case VK_F11:
        window_.toggle_fullscreen();
        break;
    case VK_ESCAPE:
        if (window_.is_fullscreen()) {
            window_.toggle_fullscreen();
        } else {
            window_.close();
        }
        break;
    default:
        break;
    }
}

void App::render_frame() {
    toast_active_ = false;

    HudViewState hs{};
    hs.has_image = image_ != nullptr;
    hs.is_fullscreen = window_.is_fullscreen();
    hs.is_maximized = window_.is_maximized();
    hs.follow_image_size = follow_image_size_;
    if (image_) {
        hs.filename = path_to_utf8(image_->path.filename());
        hs.format_name = image_->format_name;
        hs.bit_depth = image_->bit_depth;
        hs.is_float = image_->is_float;
        if (const auto* layer = image_->get_layer(active_layer_)) {
            hs.bit_depth = layer->is_half ? 16 : 32;
        }
        hs.img_width = image_->orig_width();
        hs.img_height = image_->orig_height();
        hs.file_size = image_->file_size;
        if (hud_.is_info_open()) {
            hs.info_sections = build_info_sections();
        }
        if (hud_.is_histogram_open()) {
            hs.histogram = get_or_build_histogram();
        }
        if (hud_.is_ocio_open()) {
            if (ensure_color_manager()) {
                if (ocio_input_space_.empty()) {
                    ocio_input_space_ = color_mgr_.resolve_auto_input_space(*image_);
                }
                hs.ocio.available = true;
                hs.ocio.config_name = color_mgr_.config_name();
                hs.ocio.input_space = ocio_input_space_;
                hs.ocio.display = ocio_display_;
                hs.ocio.view = ocio_view_;
                hs.ocio.input_spaces = color_mgr_.color_spaces();
                hs.ocio.displays = color_mgr_.displays();
                hs.ocio.views = color_mgr_.views_for_display(ocio_display_);
            }
        }
    }
    hs.ocio.enabled = ocio_enabled_;
    hs.channel = channel_;

    const bool draw_hud = hud_.has_visible_content(hs);
    if (draw_hud && hud_.render(window_.width(), window_.height(), hs)) {
        std::vector<HudQuadUpload> quads;
        quads.reserve(hud_.layers().size());
        for (const auto& layer : hud_.layers()) {
            quads.push_back(HudQuadUpload{layer.x, layer.y, layer.w, layer.h, layer.pixels.data()});
        }
        renderer_.upload_hud_quads(quads);
    } else if (!draw_hud) {
        hud_.release_unused_buffers();
        renderer_.clear_hud();
    }

    RenderParams rp{};
    rp.win_w = window_.width();
    rp.win_h = window_.height();
    if (image_) {
        rp.img_w = image_->orig_width();
        rp.img_h = image_->orig_height();
        rp.is_float_image = image_->is_float;
        rp.is_data_layer = image_->is_layer_data(active_layer_);
    }
    rp.pan_x = pan_x_;
    rp.pan_y = pan_y_;
    rp.zoom = zoom_;
    rp.exposure = exposure_;
    rp.channel = channel_;
    rp.alpha_bg = alpha_bg_;
    rp.premultiplied_alpha = premult_alpha_;
    rp.ignore_alpha = ignore_alpha_;
    rp.use_ocio = ocio_enabled_ && renderer_.has_active_ocio_shader();
    rp.draw_hud = draw_hud;

    renderer_.render(rp);
}

} // namespace viewexer
