#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace viewexer {

enum class ChannelMode : int {
    RGB = 0,
    R = 1,
    G = 2,
    B = 3,
    A = 4,
};

enum class AlphaBgMode : int {
    Checkerboard = 0,
    Black = 1,
    MidGray = 2,
    White = 3,
};

struct ImageLayer {
    std::string name;                       // e.g. "RGBA", "diffuse", "normal", "depth"
    std::vector<std::string> channel_names; // Original channel names in this layer
    bool is_data = false;                   // True for normal/depth/roughness/id/crypto/etc.
    bool has_alpha = false;
    bool is_half = false;                   // True -> half_data (16F), false -> float_data (32F)
    int pixel_channels = 4;                 // 1 (R16F/R32F) or 4 (RGBA16F/RGBA32F)
    std::vector<uint16_t> half_rgba;        // Interleaved binary16 (width * height * pixel_channels)
    std::vector<float> float_rgba;          // Interleaved float32 (width * height * pixel_channels)

    bool valid() const { return is_half ? !half_rgba.empty() : !float_rgba.empty(); }
};

struct ImageData {
    std::filesystem::path path;
    int width = 0;
    int height = 0;
    int source_channels = 0;
    int bit_depth = 8;
    bool is_float = false;
    bool is_hdr = false;
    bool has_alpha = false;
    uint64_t file_size = 0;
    std::string format_name;
    std::string compression_name;
    std::string detected_colorspace; // e.g. "ACEScg", "ACES2065-1", "Linear Rec.709", ""

    // Standard 8-bit stills use u8_rgba (4 bytes/px).
    std::vector<uint8_t> u8_rgba;

    // Float / HDR / multi-layer EXR images populate `layers` (1+ layers of RGBA32F).
    std::vector<ImageLayer> layers;

    bool valid() const {
        if (width <= 0 || height <= 0) return false;
        if (is_float) return !layers.empty() && layers[0].valid();
        return !u8_rgba.empty();
    }

    size_t layer_count() const {
        return is_float ? layers.size() : 1;
    }

    const ImageLayer* get_layer(size_t index) const {
        if (!is_float || layers.empty()) return nullptr;
        return &layers[index < layers.size() ? index : 0];
    }

    bool is_layer_data(size_t index) const {
        const auto* l = get_layer(index);
        return l ? l->is_data : false;
    }

    size_t memory_bytes() const;

    // Reads raw pixel value at (x, y) for the given layer (linear float for float images, 0..1 for u8).
    bool sample_pixel(int x, int y, size_t layer_index, float out_rgba[4]) const;
};

// Heuristic check for non-color data layers (normal, depth, roughness, cryptomatte, etc.).
bool is_data_layer_name(const std::string& name);

} // namespace viewexer
