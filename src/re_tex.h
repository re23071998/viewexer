#pragma once

#include "loader.h"

#include <cstdint>
#include <filesystem>

namespace viewexer {

// Returns true if the filename matches an RE Engine texture:
//   *.tex, *.tex.<digits>, or *.tex.<digits>.<platform/locale> (e.g. .x64, .stm, .en, .x64.en)
// Does NOT match normal image extensions like *.tex.png or *.tex.dds.
bool is_re_tex_path(const std::filesystem::path& path);

// Loads an RE Engine .tex / .tex.* file (Legacy, Modern, and GDeflate-compressed).
LoadResult load_re_tex(const std::filesystem::path& path, uint64_t file_size);

} // namespace viewexer
