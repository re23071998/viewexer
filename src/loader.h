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

} // namespace viewexer
