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

struct AnimFrame {
    std::vector<uint8_t> u8_rgba;           // Interleaved RGBA8 (width * height * 4)
    int delay_ms = 100;                     // Frame duration in milliseconds
};

struct ExifData {
    std::string camera;         // Make + Model (deduplicated)
    std::string lens;           // LensModel
    std::string date_taken;     // YYYY-MM-DD HH:MM:SS
    std::string exposure_time;  // e.g. "1/250 s"
    std::string aperture;       // e.g. "f/2.8"
    std::string iso;               // e.g. "ISO 400"
    std::string focal_length;      // e.g. "35 mm"
    std::string focal_length_35mm; // e.g. "52 mm"
    std::string exposure_bias;     // e.g. "-0.3 EV"
    std::string flash;          // e.g. "Fired" / "Did not fire"
    std::string metering;       // e.g. "Pattern"
    std::string white_balance;  // e.g. "Auto"
    std::string software;
    std::string artist;
    std::string copyright;

    bool empty() const {
        return camera.empty() && lens.empty() && date_taken.empty() &&
               exposure_time.empty() && aperture.empty() && iso.empty() &&
               focal_length.empty() && focal_length_35mm.empty() &&
               exposure_bias.empty() && flash.empty() &&
               metering.empty() && white_balance.empty() && software.empty() &&
               artist.empty() && copyright.empty();
    }
};

struct ImageData {
    std::filesystem::path path;
    int width = 0;          // Decoded pixel buffer width
    int height = 0;         // Decoded pixel buffer height
    int source_width = 0;   // Original width (equals width unless downscaled)
    int source_height = 0;  // Original height (equals height unless downscaled)
    bool is_downscaled = false;
    int dpi_x = 0;
    int dpi_y = 0;
    int source_channels = 0;
    int bit_depth = 8;
    bool is_float = false;
    bool is_hdr = false;
    bool has_alpha = false;
    uint64_t file_size = 0;
    std::string format_name;
    std::string compression_name;
    std::string detected_colorspace; // e.g. "ACEScg", "ACES2065-1", "Linear Rec.709", ""
    ExifData exif;

    // Standard 8-bit stills use u8_rgba (4 bytes/px).
    std::vector<uint8_t> u8_rgba;

    // Animated 8-bit images (GIF, animated WebP) populate `frames` (2+ frames).
    std::vector<AnimFrame> frames;

    // Float / HDR / multi-layer EXR images populate `layers` (1+ layers of RGBA16F/32F).
    std::vector<ImageLayer> layers;

    int orig_width() const { return source_width > 0 ? source_width : width; }
    int orig_height() const { return source_height > 0 ? source_height : height; }

    bool is_animated() const { return frames.size() > 1; }
    size_t frame_count() const { return is_animated() ? frames.size() : 1; }

    bool valid() const {
        if (width <= 0 || height <= 0) return false;
        if (is_float) return !layers.empty() && layers[0].valid();
        if (is_animated()) return !frames[0].u8_rgba.empty();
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

// Safe UTF-8 conversion for Windows filesystem paths (never throws on em-dash/CJK/etc.).
std::string path_to_utf8(const std::filesystem::path& path);

} // namespace viewexer
