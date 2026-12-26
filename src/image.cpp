#include "image.h"

#include <Imath/half.h>
#include <windows.h>

#include <algorithm>
#include <cctype>

namespace viewexer {

size_t ImageData::memory_bytes() const {
    size_t total = u8_rgba.size();
    for (const auto& f : frames) {
        total += f.u8_rgba.size();
    }
    for (const auto& l : layers) {
        total += l.half_rgba.size() * sizeof(uint16_t);
        total += l.float_rgba.size() * sizeof(float);
    }
    return total;
}

bool ImageData::sample_pixel(int x, int y, size_t layer_index, float out_rgba[4]) const {
    if (!valid() || x < 0 || y < 0 || x >= width || y >= height) {
        return false;
    }
    const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width) +
                        static_cast<size_t>(x)) * 4;
    if (is_float) {
        const auto* layer = get_layer(layer_index);
        if (!layer) return false;
        const size_t px_idx = static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
        if (layer->pixel_channels == 1) {
            float v = 0.0f;
            if (layer->is_half) {
                if (px_idx >= layer->half_rgba.size()) return false;
                Imath::half h;
                h.setBits(layer->half_rgba[px_idx]);
                v = static_cast<float>(h);
            } else {
                if (px_idx >= layer->float_rgba.size()) return false;
                v = layer->float_rgba[px_idx];
            }
            out_rgba[0] = v;
            out_rgba[1] = v;
            out_rgba[2] = v;
            out_rgba[3] = 1.0f;
        } else if (layer->is_half) {
            if (idx + 3 >= layer->half_rgba.size()) return false;
            for (int c = 0; c < 4; ++c) {
                Imath::half h;
                h.setBits(layer->half_rgba[idx + c]);
                out_rgba[c] = static_cast<float>(h);
            }
        } else {
            if (idx + 3 >= layer->float_rgba.size()) return false;
            out_rgba[0] = layer->float_rgba[idx + 0];
            out_rgba[1] = layer->float_rgba[idx + 1];
            out_rgba[2] = layer->float_rgba[idx + 2];
            out_rgba[3] = layer->float_rgba[idx + 3];
        }
    } else {
        const auto& src = is_animated()
            ? frames[layer_index < frames.size() ? layer_index : 0].u8_rgba
            : u8_rgba;
        if (idx + 3 >= src.size()) return false;
        out_rgba[0] = static_cast<float>(src[idx + 0]) / 255.0f;
        out_rgba[1] = static_cast<float>(src[idx + 1]) / 255.0f;
        out_rgba[2] = static_cast<float>(src[idx + 2]) / 255.0f;
        out_rgba[3] = static_cast<float>(src[idx + 3]) / 255.0f;
    }
    return true;
}

bool is_data_layer_name(const std::string& name) {
    if (name.empty() || name == "RGBA" || name == "RGB") return false;
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    static constexpr const char* kExact[] = {"z", "n", "p", "uv", "st", "id", "ao", "depth", "normal", "alpha"};
    for (const char* k : kExact) {
        if (lower == k) return true;
    }

    static constexpr const char* kSubstrings[] = {
        "normal", "nrm", "depth", "zdepth", "rough", "metal", "gloss",
        "crypto", "cryptomatte", "objectid", "materialid", "mask", "matte",
        "position", "worldpos", "motion", "velocity", "vector", "uv",
        "bump", "height", "disp", "displace", "occlusion", "cavity", "curvature",
        "opacity", "translucency", "sss", "ior"
    };
    for (const char* sub : kSubstrings) {
        if (lower.find(sub) != std::string::npos) return true;
    }
    return false;
}

std::string path_to_utf8(const std::filesystem::path& path) {
    const std::wstring& w = path.native();
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace viewexer
