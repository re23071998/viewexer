#include "color_manager.h"

#include <OpenColorIO/OpenColorIO.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace OCIO = OCIO_NAMESPACE;

namespace viewexer {

namespace {

constexpr const wchar_t* kRegKeyPath = L"Software\\viewexer";
constexpr const wchar_t* kRegOcioValue = L"OcioConfig";

std::filesystem::path get_exe_dir() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
}

std::filesystem::path find_local_default_ocio_config() {
    std::error_code ec;
    const auto exe_dir = get_exe_dir();
    if (!exe_dir.empty()) {
        const auto beside_exe = exe_dir / L"config.ocio";
        if (std::filesystem::is_regular_file(beside_exe, ec)) return beside_exe;
        const auto sub_ocio = exe_dir / L"ocio" / L"config.ocio";
        if (std::filesystem::is_regular_file(sub_ocio, ec)) return sub_ocio;
    }

    wchar_t* appdata = nullptr;
    size_t len = 0;
    if (_wdupenv_s(&appdata, &len, L"APPDATA") == 0 && appdata) {
        std::filesystem::path p(appdata);
        std::free(appdata);
        const auto user_cfg = p / L"viewexer" / L"config.ocio";
        if (std::filesystem::is_regular_file(user_cfg, ec)) return user_cfg;
    }
    return {};
}

std::filesystem::path find_maya_ocio_config() {
    std::error_code ec;
    const std::filesystem::path autodesk(L"C:\\Program Files\\Autodesk");
    if (!std::filesystem::exists(autodesk, ec)) return {};

    std::vector<std::filesystem::path> maya_dirs;
    for (const auto& entry : std::filesystem::directory_iterator(autodesk, ec)) {
        if (!entry.is_directory(ec)) continue;
        const std::wstring name = entry.path().filename().wstring();
        if (name.rfind(L"Maya", 0) == 0) {
            maya_dirs.push_back(entry.path());
        }
    }
    // Prefer newest Maya version (e.g. Maya2026 > Maya2025 > Maya2024).
    std::sort(maya_dirs.begin(), maya_dirs.end(), std::greater<>());

    for (const auto& dir : maya_dirs) {
        const auto cfg_default = dir / L"resources" / L"OCIO-configs" / L"Maya2022-default" / L"config.ocio";
        if (std::filesystem::exists(cfg_default, ec)) return cfg_default;
        const auto cfg_legacy = dir / L"resources" / L"OCIO-configs" / L"Maya-legacy" / L"config.ocio";
        if (std::filesystem::exists(cfg_legacy, ec)) return cfg_legacy;
    }
    return {};
}

std::filesystem::path find_blender_ocio_config() {
    std::error_code ec;
    std::vector<std::filesystem::path> roots;
    roots.emplace_back(L"C:\\Program Files\\Blender Foundation");

    wchar_t* local_app = nullptr;
    size_t len = 0;
    if (_wdupenv_s(&local_app, &len, L"LOCALAPPDATA") == 0 && local_app) {
        roots.push_back(std::filesystem::path(local_app) / L"Programs" / L"Blender Foundation");
        std::free(local_app);
    }

    std::vector<std::filesystem::path> blender_dirs;
    for (const auto& root : roots) {
        if (!std::filesystem::exists(root, ec)) continue;
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            if (!entry.is_directory(ec)) continue;
            const std::wstring name = entry.path().filename().wstring();
            if (name.rfind(L"Blender", 0) == 0) {
                blender_dirs.push_back(entry.path());
            }
        }
    }
    // Prefer newest Blender version (e.g. Blender 4.4 > Blender 4.3 > Blender 4.2).
    std::sort(blender_dirs.begin(), blender_dirs.end(), std::greater<>());

    // Also check Steam Blender install as a lower-priority candidate.
    const std::filesystem::path steam_blender(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Blender");
    if (std::filesystem::exists(steam_blender, ec)) {
        blender_dirs.push_back(steam_blender);
    }

    for (const auto& dir : blender_dirs) {
        std::vector<std::filesystem::path> ver_dirs;
        for (const auto& sub : std::filesystem::directory_iterator(dir, ec)) {
            if (sub.is_directory(ec)) ver_dirs.push_back(sub.path());
        }
        std::sort(ver_dirs.begin(), ver_dirs.end(), std::greater<>());
        for (const auto& vdir : ver_dirs) {
            const auto cfg = vdir / L"datafiles" / L"colormanagement" / L"config.ocio";
            if (std::filesystem::is_regular_file(cfg, ec)) return cfg;
        }
    }
    return {};
}

} // namespace

struct ColorManager::Impl {
    OCIO::ConstConfigRcPtr config;
};

ColorManager::ColorManager() : impl_(std::make_unique<Impl>()) {}
ColorManager::~ColorManager() = default;

void ColorManager::set_custom_config(const std::filesystem::path& path) {
    custom_config_path_ = path;
}

bool ColorManager::save_custom_config_setting(const std::filesystem::path& path, std::wstring& out_message) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(path, ec)) {
        out_message = L"OCIO config file not found:\n" + path.wstring();
        return false;
    }
    const auto abs_path = std::filesystem::weakly_canonical(path, ec);
    const std::wstring val = (ec ? path : abs_path).wstring();

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKeyPath, 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        out_message = L"Failed to open HKCU\\Software\\viewexer registry key.";
        return false;
    }
    const DWORD bytes = static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t));
    const LSTATUS st = RegSetValueExW(key, kRegOcioValue, 0, REG_SZ,
                                      reinterpret_cast<const BYTE*>(val.c_str()), bytes);
    RegCloseKey(key);
    if (st != ERROR_SUCCESS) {
        out_message = L"Failed to save custom OCIO config path.";
        return false;
    }
    out_message = L"Saved custom OCIO config:\n" + val;
    return true;
}

bool ColorManager::clear_custom_config_setting(std::wstring& out_message) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKeyPath, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, kRegOcioValue);
        RegCloseKey(key);
    }
    out_message = L"Cleared custom OCIO config. View-exer will use default OCIO auto-discovery ($OCIO -> Maya -> Blender -> Built-in).";
    return true;
}

std::filesystem::path ColorManager::load_custom_config_setting() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKeyPath, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return {};
    }
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, kRegOcioValue, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        type != REG_SZ || bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return {};
    }
    std::wstring val(bytes / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(key, kRegOcioValue, nullptr, &type,
                         reinterpret_cast<LPBYTE>(val.data()), &bytes) != ERROR_SUCCESS) {
        RegCloseKey(key);
        return {};
    }
    RegCloseKey(key);
    while (!val.empty() && val.back() == L'\0') val.pop_back();
    return val.empty() ? std::filesystem::path{} : std::filesystem::path(val);
}

bool ColorManager::init() {
    ready_ = false;
    color_spaces_.clear();
    displays_.clear();

    auto try_load_file = [&](const std::filesystem::path& cfg_path, const std::string& fallback_name) -> bool {
        if (cfg_path.empty()) return false;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(cfg_path, ec)) return false;
        try {
            impl_->config = OCIO::Config::CreateFromFile(path_to_utf8(cfg_path).c_str());
            config_name_ = impl_->config->getName();
            if (config_name_.empty()) {
                config_name_ = fallback_name.empty() ? path_to_utf8(cfg_path.parent_path().filename()) : fallback_name;
            }
            return true;
        } catch (...) {
            impl_->config.reset();
            return false;
        }
    };

    // 1. CLI --ocio override
    if (!custom_config_path_.empty()) {
        try_load_file(custom_config_path_, {});
    }

    // 2. Saved custom OCIO config (HKCU\Software\viewexer\OcioConfig via --set-ocio)
    if (!impl_->config) {
        const auto saved_cfg = load_custom_config_setting();
        if (!saved_cfg.empty()) {
            try_load_file(saved_cfg, {});
        }
    }

    // 3. Standard recommended OCIO location: $OCIO environment variable
    if (!impl_->config) {
        try {
            char* env_ocio = nullptr;
            size_t env_len = 0;
            if (_dupenv_s(&env_ocio, &env_len, "OCIO") == 0 && env_ocio) {
                std::string ocio_path(env_ocio);
                std::free(env_ocio);
                if (!ocio_path.empty()) {
                    impl_->config = OCIO::Config::CreateFromEnv();
                    config_name_ = impl_->config->getName();
                    if (config_name_.empty()) config_name_ = ocio_path;
                }
            }
        } catch (...) {
            impl_->config.reset();
        }
    }

    // 4. Local default config (<exe_dir>/config.ocio, <exe_dir>/ocio/config.ocio, %APPDATA%/viewexer/config.ocio)
    if (!impl_->config) {
        try_load_file(find_local_default_ocio_config(), {});
    }

    // 5. Fallback to installed Maya OCIO config
    if (!impl_->config) {
        try_load_file(find_maya_ocio_config(), "Maya OCIO");
    }

    // 6. Fallback to installed Blender OCIO config
    if (!impl_->config) {
        try_load_file(find_blender_ocio_config(), "Blender OCIO");
    }

    // 7. Built-in OpenColorIO fallback
    if (!impl_->config) {
        try {
            impl_->config = OCIO::Config::CreateFromFile("ocio://cg-config-latest");
            config_name_ = "Built-in ACES CG";
        } catch (...) {
            try {
                impl_->config = OCIO::Config::CreateFromFile("ocio://default");
                config_name_ = "Built-in Default";
            } catch (...) {
                impl_->config = OCIO::Config::CreateRaw();
                config_name_ = "Raw";
            }
        }
    }

    if (!impl_->config) return false;

    const int n_cs = impl_->config->getNumColorSpaces();
    for (int i = 0; i < n_cs; ++i) {
        const char* name = impl_->config->getColorSpaceNameByIndex(i);
        if (name) color_spaces_.emplace_back(name);
    }

    const int n_disp = impl_->config->getNumDisplays();
    for (int i = 0; i < n_disp; ++i) {
        const char* d = impl_->config->getDisplay(i);
        if (d) displays_.emplace_back(d);
    }

    if (const char* d = impl_->config->getDefaultDisplay(); d && d[0]) {
        default_display_ = d;
    } else if (!displays_.empty()) {
        default_display_ = displays_[0];
    }

    if (!default_display_.empty()) {
        if (const char* v = impl_->config->getDefaultView(default_display_.c_str()); v && v[0]) {
            default_view_ = v;
        }
    }

    auto find_first_valid = [&](std::initializer_list<const char*> candidates) -> std::string {
        for (const char* c : candidates) {
            if (auto cs = impl_->config->getColorSpace(c)) {
                return cs->getName();
            }
        }
        return color_spaces_.empty() ? "" : color_spaces_[0];
    };

    default_linear_space_ = find_first_valid({
        "scene_linear", "ACEScg", "Linear Rec.709 (sRGB)", "lin_srgb", "Linear"
    });
    default_srgb_space_ = find_first_valid({
        "sRGB - Texture", "sRGB Encoded Rec.709 (sRGB)", "texture_paint", "sRGB", "default"
    });

    ready_ = !default_display_.empty() && !default_view_.empty() && !default_linear_space_.empty();
    return ready_;
}

std::vector<std::string> ColorManager::views_for_display(const std::string& display) const {
    std::vector<std::string> out;
    if (!impl_->config || display.empty()) return out;
    const int n = impl_->config->getNumViews(display.c_str());
    for (int i = 0; i < n; ++i) {
        if (const char* v = impl_->config->getView(display.c_str(), i)) {
            out.emplace_back(v);
        }
    }
    return out;
}

std::string ColorManager::resolve_auto_input_space(const ImageData& img) const {
    if (!impl_->config) return {};

    auto try_space = [&](std::initializer_list<const char*> names) -> std::string {
        for (const char* n : names) {
            if (auto cs = impl_->config->getColorSpace(n)) {
                return cs->getName();
            }
        }
        return {};
    };

    // 1. Check explicit VFX filename tokens (e.g. *_lin_srgb*, *_acescg*, *_raw*).
    if (!img.path.empty()) {
        std::string lower = path_to_utf8(img.path.filename());
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        auto has = [&](const char* tok) { return lower.find(tok) != std::string::npos; };

        if (has("_raw") || has(".raw") || has("disp") || has("normal") || has("_nrm") ||
            has("rough") || has("metal") || has("utility") || has("height") || has("bump") || has("mask")) {
            if (auto s = try_space({"Raw", "data"}); !s.empty()) return s;
        }
        if (has("lin_srgb") || has("linear_srgb") || has("lin_rec709") || has("linear_rec709") || has("rec709")) {
            if (auto s = try_space({"scene-linear Rec.709-sRGB", "Linear Rec.709 (sRGB)", "Utility - Linear - sRGB", "lin_srgb"}); !s.empty()) {
                return s;
            }
        }
        if (has("acescg")) {
            if (auto s = try_space({"ACEScg", "ACES - ACEScg"}); !s.empty()) return s;
        }
        if (has("aces2065")) {
            if (auto s = try_space({"ACES2065-1", "ACES - ACES2065-1"}); !s.empty()) return s;
        }
        if (has("_srgb") && !img.is_float) {
            if (auto s = try_space({"sRGB", "sRGB - Texture", "sRGB Encoded Rec.709 (sRGB)"}); !s.empty()) return s;
        }
    }

    // 2. Check EXR chromaticities / ACES header metadata.
    if (!img.detected_colorspace.empty()) {
        if (img.detected_colorspace == "ACEScg") {
            if (auto s = try_space({"ACEScg", "ACES - ACEScg"}); !s.empty()) return s;
        } else if (img.detected_colorspace == "ACES2065-1") {
            if (auto s = try_space({"ACES2065-1", "ACES - ACES2065-1"}); !s.empty()) return s;
        } else if (img.detected_colorspace == "Linear Rec.709") {
            if (auto s = try_space({"scene-linear Rec.709-sRGB", "Linear Rec.709 (sRGB)", "Utility - Linear - sRGB", "lin_srgb"}); !s.empty()) return s;
        } else if (auto cs = impl_->config->getColorSpace(img.detected_colorspace.c_str())) {
            return cs->getName();
        }
    }

    return img.is_float ? default_linear_space_ : default_srgb_space_;
}

OcioGpuShader ColorManager::build_gpu_shader(const std::string& input_space,
                                             const std::string& display,
                                             const std::string& view) const {
    OcioGpuShader out;
    if (!ready_ || !impl_->config || input_space.empty() || display.empty() || view.empty()) {
        return out;
    }

    try {
        auto transform = OCIO::DisplayViewTransform::Create();
        transform->setSrc(input_space.c_str());
        transform->setDisplay(display.c_str());
        transform->setView(view.c_str());

        auto processor = impl_->config->getProcessor(transform);
        auto gpu = processor->getDefaultGPUProcessor();

        auto desc = OCIO::GpuShaderDesc::CreateShaderDesc();
        desc->setLanguage(OCIO::GPU_LANGUAGE_HLSL_DX11);
        desc->setFunctionName("OCIODisplay");
        desc->setResourcePrefix("ocio_");
        gpu->extractGpuShaderInfo(desc);

        out.cache_key = input_space + "|" + display + "|" + view;
        out.hlsl_code = desc->getShaderText();

        // 3D LUT textures (always RGB32F -> pad to RGBA32F for DX11 Texture3D)
        const unsigned n3d = desc->getNum3DTextures();
        for (unsigned i = 0; i < n3d; ++i) {
            const char* tex_name = nullptr;
            const char* sampler_name = nullptr;
            unsigned edgelen = 0;
            OCIO::Interpolation interp = OCIO::INTERP_LINEAR;
            desc->get3DTexture(i, tex_name, sampler_name, edgelen, interp);

            const float* vals = nullptr;
            desc->get3DTextureValues(i, vals);
            if (!vals || edgelen == 0) continue;

            OcioTextureData td;
            td.tex_name = tex_name ? tex_name : "";
            td.sampler_name = sampler_name ? sampler_name : "";
            td.dims = 3;
            td.width = static_cast<int>(edgelen);
            td.height = static_cast<int>(edgelen);
            td.depth = static_cast<int>(edgelen);
            td.is_rgb = true;
            td.linear_interp = (interp != OCIO::INTERP_NEAREST);

            const size_t n_vox = static_cast<size_t>(edgelen) * edgelen * edgelen;
            td.data.resize(n_vox * 4);
            for (size_t v = 0; v < n_vox; ++v) {
                td.data[v * 4 + 0] = vals[v * 3 + 0];
                td.data[v * 4 + 1] = vals[v * 3 + 1];
                td.data[v * 4 + 2] = vals[v * 3 + 2];
                td.data[v * 4 + 3] = 1.0f;
            }
            out.textures.push_back(std::move(td));
        }

        // 1D and 2D LUT textures
        const unsigned n2d = desc->getNumTextures();
        for (unsigned i = 0; i < n2d; ++i) {
            const char* tex_name = nullptr;
            const char* sampler_name = nullptr;
            unsigned width = 0, height = 0;
            OCIO::GpuShaderDesc::TextureType channel = OCIO::GpuShaderDesc::TEXTURE_RGB_CHANNEL;
            OCIO::GpuShaderDesc::TextureDimensions dims = OCIO::GpuShaderDesc::TEXTURE_2D;
            OCIO::Interpolation interp = OCIO::INTERP_LINEAR;
            desc->getTexture(i, tex_name, sampler_name, width, height, channel, dims, interp);

            const float* vals = nullptr;
            desc->getTextureValues(i, vals);
            if (!vals || width == 0) continue;

            OcioTextureData td;
            td.tex_name = tex_name ? tex_name : "";
            td.sampler_name = sampler_name ? sampler_name : "";
            td.dims = (dims == OCIO::GpuShaderDesc::TEXTURE_1D) ? 1 : 2;
            td.width = static_cast<int>(width);
            td.height = std::max(1, static_cast<int>(height));
            td.depth = 1;
            td.is_rgb = (channel == OCIO::GpuShaderDesc::TEXTURE_RGB_CHANNEL);
            td.linear_interp = (interp != OCIO::INTERP_NEAREST);

            const size_t n_px = static_cast<size_t>(td.width) * static_cast<size_t>(td.height);
            if (td.is_rgb) {
                td.data.resize(n_px * 4);
                for (size_t p = 0; p < n_px; ++p) {
                    td.data[p * 4 + 0] = vals[p * 3 + 0];
                    td.data[p * 4 + 1] = vals[p * 3 + 1];
                    td.data[p * 4 + 2] = vals[p * 3 + 2];
                    td.data[p * 4 + 3] = 1.0f;
                }
            } else {
                td.data.assign(vals, vals + n_px);
            }
            out.textures.push_back(std::move(td));
        }
    } catch (...) {
        out = OcioGpuShader{};
    }
    return out;
}

bool ColorManager::transform_pixel_cpu(const std::string& input_space,
                                       const std::string& display,
                                       const std::string& view,
                                       float rgba[4]) const {
    if (!ready_ || !impl_->config) return false;
    try {
        auto transform = OCIO::DisplayViewTransform::Create();
        transform->setSrc(input_space.c_str());
        transform->setDisplay(display.c_str());
        transform->setView(view.c_str());
        auto cpu = impl_->config->getProcessor(transform)->getDefaultCPUProcessor();
        cpu->applyRGBA(rgba);
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace viewexer
