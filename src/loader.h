#pragma once

#include "image.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace viewexer {

bool is_supported_image_extension(std::wstring_view ext);

struct LoadResult {
    std::optional<ImageData> image;
    std::string error;
};

LoadResult load_image_file(const std::filesystem::path& path);

// Reads an existing Windows Shell cached thumbnail (SIIGBF_INCACHEONLY — zero disk writes).
// Returns std::nullopt immediately if no cached thumbnail exists.
std::optional<ImageData> load_cached_shell_thumbnail(const std::filesystem::path& path, int max_dim = 512);

} // namespace viewexer
