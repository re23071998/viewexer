#include "color_manager.h"

#include <OpenColorIO/OpenColorIO.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace OCIO = OCIO_NAMESPACE;

namespace viewexer {

namespace {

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

} // namespace

struct ColorManager::Impl {
    OCIO::ConstConfigRcPtr config;
};

ColorManager::ColorManager() : impl_(std::make_unique<Impl>()) {}
ColorManager::~ColorManager() = default;

bool ColorManager::init() {
    ready_ = false;
    color_spaces_.clear();
    displays_.clear();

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

    if (!impl_->config) {
        const auto maya_cfg = find_maya_ocio_config();
        if (!maya_cfg.empty()) {
            try {
                impl_->config = OCIO::Config::CreateFromFile(maya_cfg.string().c_str());
                config_name_ = impl_->config->getName();
                if (config_name_.empty()) {
                    config_name_ = maya_cfg.parent_path().filename().string();
                }
            } catch (...) {
                impl_->config.reset();
            }
        }
    }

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
        OCIO::ROLE_SCENE_LINEAR, "ACEScg", "Linear Rec.709 (sRGB)", "lin_srgb", "Linear"
    });
    default_srgb_space_ = find_first_valid({
        "sRGB - Texture", "sRGB Encoded Rec.709 (sRGB)", OCIO::ROLE_TEXTURE_PAINT, "sRGB", OCIO::ROLE_DEFAULT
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
        std::string lower = img.path.filename().string();
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        auto has = [&](const char* tok) { return lower.find(tok) != std::string::npos; };

        if (has("_raw") || has(".raw") || has("disp") || has("normal") || has("_nrm") ||
            has("rough") || has("metal") || has("utility") || has("height") || has("bump") || has("mask")) {
            if (auto s = try_space({"Raw", OCIO::ROLE_DATA}); !s.empty()) return s;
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
