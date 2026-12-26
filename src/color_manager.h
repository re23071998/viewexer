#pragma once

#include "image.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace viewexer {

struct OcioTextureData {
    std::string tex_name;
    std::string sampler_name;
    int dims = 2;             // 1, 2, or 3
    int width = 0;
    int height = 1;
    int depth = 1;
    bool is_rgb = true;       // true -> RGBA32F (padded from RGB32F), false -> R32F
    bool linear_interp = true;
    std::vector<float> data;
};

struct OcioGpuShader {
    std::string cache_key;
    std::string hlsl_code;    // Defines float4 OCIODisplay(float4 inPixel)
    std::vector<OcioTextureData> textures;
    bool valid() const { return !hlsl_code.empty(); }
};

class ColorManager {
public:
    ColorManager();
    ~ColorManager();

    // Optional per-run override (e.g. from --ocio <path>) taking precedence over saved/env/fallback configs.
    void set_custom_config(const std::filesystem::path& path);

    // Persists or clears the user's default custom OCIO config in HKCU\Software\viewexer\OcioConfig.
    static bool save_custom_config_setting(const std::filesystem::path& path, std::wstring& out_message);
    static bool clear_custom_config_setting(std::wstring& out_message);
    static std::filesystem::path load_custom_config_setting();

    // Discovery order: CLI --ocio -> saved custom -> $OCIO / local default -> Maya -> Blender -> built-in.
    bool init();
    bool is_ready() const { return ready_; }

    const std::string& config_name() const { return config_name_; }
    const std::vector<std::string>& color_spaces() const { return color_spaces_; }
    const std::vector<std::string>& displays() const { return displays_; }
    std::vector<std::string> views_for_display(const std::string& display) const;

    const std::string& default_linear_space() const { return default_linear_space_; }
    const std::string& default_srgb_space() const { return default_srgb_space_; }
    const std::string& default_display() const { return default_display_; }
    const std::string& default_view() const { return default_view_; }

    // Picks the best matching OCIO input space for an image based on bit depth & header metadata.
    std::string resolve_auto_input_space(const ImageData& img) const;

    // Builds HLSL DX11 shader code + LUT textures for (input_space -> display/view).
    OcioGpuShader build_gpu_shader(const std::string& input_space,
                                   const std::string& display,
                                   const std::string& view) const;

    // Evaluates a single linear pixel through the CPU processor (for cursor pixel inspector).
    bool transform_pixel_cpu(const std::string& input_space,
                             const std::string& display,
                             const std::string& view,
                             float rgba[4]) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    bool ready_ = false;
    std::filesystem::path custom_config_path_;
    std::string config_name_;
    std::vector<std::string> color_spaces_;
    std::vector<std::string> displays_;
    std::string default_linear_space_;
    std::string default_srgb_space_;
    std::string default_display_;
    std::string default_view_;
};

} // namespace viewexer
