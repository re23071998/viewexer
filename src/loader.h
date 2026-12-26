#pragma once

#include "image.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace viewexer {

bool is_supported_image_extension(std::wstring_view ext);
bool is_supported_image_path(const std::filesystem::path& path);

struct LoadResult {
    std::optional<ImageData> image;
    std::string error;
};

// Loads an image file. If `max_dim > 0` for large everyday PNG/JPEG stills, streams and
// downscales via WIC directly to fit within `max_dim` (setting `is_downscaled = true` and
// preserving original `source_width`/`source_height`) for low RAM and fast browsing.
LoadResult load_image_file(const std::filesystem::path& path, int max_dim = 0);

// Reads an existing Windows Shell cached thumbnail (SIIGBF_INCACHEONLY — zero disk writes).
// Returns std::nullopt immediately if no cached thumbnail exists.
std::optional<ImageData> load_cached_shell_thumbnail(const std::filesystem::path& path, int max_dim = 512);

} // namespace viewexer
