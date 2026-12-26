#include "re_tex.h"

#include <DirectXTex.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace viewexer {

namespace {

constexpr uint32_t kTexMagic = 0x00584554u; // "TEX\0"
constexpr uint16_t kGDeflateMagic = 0xFB04u;
constexpr uint32_t kGDeflateTileSize = 0x10000u; // 64 KiB
constexpr uint32_t kMipHeaderSize = 16u;

enum class TexSerializerVersion {
    Legacy,
    Modern,
    GDeflate,
};

struct TexVersionInfo {
    int32_t version;
    TexSerializerVersion serializer;
    const char* label;
};

constexpr TexVersionInfo kKnownVersions[] = {
    {8,         TexSerializerVersion::Legacy,   "RE7"},
    {10,        TexSerializerVersion::Legacy,   "RE2"},
    {11,        TexSerializerVersion::Legacy,   "DMC5"},
    {190820018, TexSerializerVersion::Legacy,   "RE3"},

    {28,        TexSerializerVersion::Modern,   "MHRise"},
    {30,        TexSerializerVersion::Modern,   "RE8"},
    {34,        TexSerializerVersion::Modern,   "RE2/3 RT"},
    {35,        TexSerializerVersion::Modern,   "RE7 RT"},
    {143221013, TexSerializerVersion::Modern,   "RE4/SF6"},
    {760230703, TexSerializerVersion::Modern,   "DD2"},
    {251211553, TexSerializerVersion::Modern,   "DD2"},
    {240606151, TexSerializerVersion::Modern,   "DRDR"},
    {240701001, TexSerializerVersion::Modern,   "ONI2"},

    {241106027, TexSerializerVersion::GDeflate, "MHWilds"},
    {250813143, TexSerializerVersion::GDeflate, "RE9"},
    {251111100, TexSerializerVersion::GDeflate, "Pragmata/MHST3"},
};

TexSerializerVersion get_serializer_version(int32_t version, const char*& out_label) {
    for (const auto& info : kKnownVersions) {
        if (info.version == version) {
            out_label = info.label;
            return info.serializer;
        }
    }
    out_label = "RE";
    // Unknown / newer versions default to GDeflate with uncompressed fallback heuristic.
    return TexSerializerVersion::GDeflate;
}

template <typename T>
bool read_le(const uint8_t* data, size_t size, size_t& offset, T& out) {
    if (offset + sizeof(T) > size) return false;
    std::memcpy(&out, data + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

struct MipHeader {
    int64_t offset = 0;
    int32_t pitch = 0;
    int32_t size = 0;
};

struct CompressedMipHeader {
    int32_t size = 0;
    int32_t offset = 0;
};

// Dynamic loader for libGDeflate.dll (Microsoft DirectStorage GDeflate libdeflate fork).
struct GDeflatePage {
    const void* data;
    size_t nbytes;
};

using FnAllocDecompressor = void* (*)();
using FnDecompress = int (*)(void* decompressor,
                             const GDeflatePage* in_pages,
                             size_t in_npages,
                             void* out,
                             size_t out_nbytes,
                             size_t* actual_out_nbytes);
using FnFreeDecompressor = void (*)(void* decompressor);

struct GDeflateApi {
    HMODULE mod = nullptr;
    FnAllocDecompressor alloc_decompressor = nullptr;
    FnDecompress decompress = nullptr;
    FnFreeDecompressor free_decompressor = nullptr;
    bool loaded = false;

    bool init() {
        static std::once_flag once;
        std::call_once(once, [this]() {
            wchar_t exe_path[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH) > 0) {
                std::filesystem::path dll_path = std::filesystem::path(exe_path).parent_path() / L"libGDeflate.dll";
                mod = LoadLibraryW(dll_path.c_str());
            }
            if (!mod) {
                mod = LoadLibraryW(L"libGDeflate.dll");
            }
            if (!mod) return;

            alloc_decompressor = reinterpret_cast<FnAllocDecompressor>(
                GetProcAddress(mod, "libdeflate_alloc_gdeflate_decompressor"));
            decompress = reinterpret_cast<FnDecompress>(
                GetProcAddress(mod, "libdeflate_gdeflate_decompress"));
            free_decompressor = reinterpret_cast<FnFreeDecompressor>(
                GetProcAddress(mod, "libdeflate_free_gdeflate_decompressor"));
            loaded = (alloc_decompressor && decompress && free_decompressor);
        });
        return loaded;
    }
};

GDeflateApi& gdeflate_api() {
    static GDeflateApi api;
    return api;
}

bool decompress_gdeflate_stream(const uint8_t* src,
                                size_t src_size,
                                std::vector<uint8_t>& dst,
                                std::string& err) {
    if (src_size < 8) {
        err = "Truncated GDeflate tile stream header";
        return false;
    }

    const uint8_t id = src[0];
    const uint8_t magic = src[1];
    if (id != 4u || magic != static_cast<uint8_t>(0xFFu ^ id)) {
        err = "Invalid GDeflate tile stream header";
        return false;
    }

    uint16_t num_tiles = 0;
    uint32_t flags = 0;
    std::memcpy(&num_tiles, src + 2, sizeof(num_tiles));
    std::memcpy(&flags, src + 4, sizeof(flags));
    (void)flags;

    if (num_tiles == 0) {
        err = "GDeflate stream has 0 tiles";
        return false;
    }

    const size_t table_offset = 8;
    const size_t data_start = table_offset + static_cast<size_t>(num_tiles) * sizeof(uint32_t);
    if (data_start > src_size) {
        err = "Truncated GDeflate tile offset table";
        return false;
    }

    std::vector<uint32_t> tile_offsets(num_tiles);
    std::memcpy(tile_offsets.data(), src + table_offset, static_cast<size_t>(num_tiles) * sizeof(uint32_t));

    std::vector<GDeflatePage> pages(num_tiles);
    size_t cur_offset = data_start;
    for (uint16_t i = 0; i < num_tiles; ++i) {
        const uint32_t tile_offset = (i > 0) ? tile_offsets[i] : 0u;
        uint32_t tile_size = 0;
        if (i + 1u < num_tiles) {
            if (tile_offsets[i + 1u] < tile_offset) {
                err = "Invalid GDeflate tile offset ordering";
                return false;
            }
            tile_size = tile_offsets[i + 1u] - tile_offset;
        } else {
            tile_size = tile_offsets[0];
        }

        if (cur_offset + tile_size > src_size) {
            err = "GDeflate tile exceeds compressed buffer";
            return false;
        }
        pages[i] = GDeflatePage{src + cur_offset, tile_size};
        cur_offset += tile_size;
    }

    auto& api = gdeflate_api();
    if (!api.init()) {
        err = "GDeflate-compressed texture requires libGDeflate.dll";
        return false;
    }

    void* dec = api.alloc_decompressor();
    if (!dec) {
        err = "Failed to allocate GDeflate decompressor";
        return false;
    }

    size_t actual_out = 0;
    const int rc = api.decompress(dec, pages.data(), pages.size(), dst.data(), dst.size(), &actual_out);
    api.free_decompressor(dec);
    if (rc != 0) {
        err = "GDeflate decompression failed";
        return false;
    }
    return true;
}

const char* dxgi_format_short_name(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_BC1_UNORM:       return "BC1";
    case DXGI_FORMAT_BC1_UNORM_SRGB:  return "BC1 sRGB";
    case DXGI_FORMAT_BC2_UNORM:       return "BC2";
    case DXGI_FORMAT_BC2_UNORM_SRGB:  return "BC2 sRGB";
    case DXGI_FORMAT_BC3_UNORM:       return "BC3";
    case DXGI_FORMAT_BC3_UNORM_SRGB:  return "BC3 sRGB";
    case DXGI_FORMAT_BC4_UNORM:       return "BC4";
    case DXGI_FORMAT_BC4_SNORM:       return "BC4 SNORM";
    case DXGI_FORMAT_BC5_UNORM:       return "BC5";
    case DXGI_FORMAT_BC5_SNORM:       return "BC5 SNORM";
    case DXGI_FORMAT_BC6H_UF16:       return "BC6H UF16";
    case DXGI_FORMAT_BC6H_SF16:       return "BC6H SF16";
    case DXGI_FORMAT_BC7_UNORM:       return "BC7";
    case DXGI_FORMAT_BC7_UNORM_SRGB:  return "BC7 sRGB";
    case DXGI_FORMAT_R8G8B8A8_UNORM:      return "RGBA8";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "RGBA8 sRGB";
    case DXGI_FORMAT_B8G8R8A8_UNORM:      return "BGRA8";
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "BGRA8 sRGB";
    case DXGI_FORMAT_R16G16B16A16_FLOAT:  return "RGBA16F";
    case DXGI_FORMAT_R32G32B32A32_FLOAT:  return "RGBA32F";
    case DXGI_FORMAT_R11G11B10_FLOAT:     return "R11G11B10F";
    case DXGI_FORMAT_R16G16_FLOAT:        return "RG16F";
    case DXGI_FORMAT_R16_FLOAT:           return "R16F";
    case DXGI_FORMAT_R32_FLOAT:           return "R32F";
    case DXGI_FORMAT_R8_UNORM:            return "R8";
    case DXGI_FORMAT_R8G8_UNORM:          return "RG8";
    case DXGI_FORMAT_A8_UNORM:            return "A8";
    default:                              return "DXGI";
    }
}

bool is_all_digits(std::wstring_view s) {
    if (s.empty()) return false;
    for (wchar_t ch : s) {
        if (ch < L'0' || ch > L'9') return false;
    }
    return true;
}

bool is_valid_trailing_re_suffix(std::wstring_view s) {
    // Allow platform/locale suffixes like .x64, .stm, .en, .ja, .zhcn, .ptbr
    if (s.empty() || s.size() > 6) return false;
    for (wchar_t ch : s) {
        const bool is_alnum = (ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9') || ch == L'_';
        if (!is_alnum) return false;
    }
    return true;
}

} // namespace

bool is_re_tex_path(const std::filesystem::path& path) {
    std::wstring name = path.filename().wstring();
    for (wchar_t& ch : name) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    if (name.size() < 4) return false;

    // Exact ".tex" extension (e.g. "albedo.tex")
    if (name.ends_with(L".tex")) {
        return name.size() > 4;
    }

    // Look for ".tex." followed by version digits (and optional platform/locale suffixes)
    size_t pos = 0;
    while ((pos = name.find(L".tex.", pos)) != std::wstring::npos) {
        const size_t ver_start = pos + 5;
        if (ver_start >= name.size()) break;

        const size_t next_dot = name.find(L'.', ver_start);
        const std::wstring_view ver_part = (next_dot == std::wstring::npos)
            ? std::wstring_view(name).substr(ver_start)
            : std::wstring_view(name).substr(ver_start, next_dot - ver_start);

        if (is_all_digits(ver_part)) {
            if (next_dot == std::wstring::npos) {
                return true;
            }
            // Check up to 2 trailing platform/locale segments (e.g. .x64, .en, .x64.en),
            // rejecting normal image extensions like .tex.10.png or .tex.10.dds.
            std::wstring_view rest = std::wstring_view(name).substr(next_dot + 1);
            const size_t dot2 = rest.find(L'.');
            if (dot2 == std::wstring::npos) {
                std::wstring dotted = L"." + std::wstring(rest);
                if (!is_supported_image_extension(dotted) && is_valid_trailing_re_suffix(rest)) {
                    return true;
                }
            } else {
                const std::wstring_view seg1 = rest.substr(0, dot2);
                const std::wstring_view seg2 = rest.substr(dot2 + 1);
                if (seg2.find(L'.') == std::wstring::npos) {
                    std::wstring dotted2 = L"." + std::wstring(seg2);
                    if (!is_supported_image_extension(dotted2) &&
                        is_valid_trailing_re_suffix(seg1) &&
                        is_valid_trailing_re_suffix(seg2)) {
                        return true;
                    }
                }
            }
        }
        pos += 5;
    }
    return false;
}

LoadResult load_re_tex(const std::filesystem::path& path, uint64_t file_size) {
    LoadResult res;

    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        res.error = "Failed to open RE Engine TEX file";
        return res;
    }
    const auto sz = f.tellg();
    if (sz < 32) {
        res.error = "RE Engine TEX file is too small";
        return res;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(bytes.data()), sz)) {
        res.error = "Failed to read RE Engine TEX file";
        return res;
    }

    size_t pos = 0;
    uint32_t magic = 0;
    int32_t version = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t depth = 0;

    if (!read_le(bytes.data(), bytes.size(), pos, magic) || magic != kTexMagic) {
        res.error = "Not a valid RE Engine TEX file (missing TEX magic)";
        return res;
    }
    if (!read_le(bytes.data(), bytes.size(), pos, version) ||
        !read_le(bytes.data(), bytes.size(), pos, width) ||
        !read_le(bytes.data(), bytes.size(), pos, height) ||
        !read_le(bytes.data(), bytes.size(), pos, depth)) {
        res.error = "Truncated RE Engine TEX header";
        return res;
    }

    if (width == 0 || height == 0) {
        res.error = "Invalid RE Engine TEX dimensions";
        return res;
    }

    const char* version_label = "RE";
    TexSerializerVersion serializer = get_serializer_version(version, version_label);

    uint8_t image_count = 0;
    uint8_t mip_count = 0;
    if (serializer >= TexSerializerVersion::Modern) {
        uint8_t mip_header_size = 0;
        if (!read_le(bytes.data(), bytes.size(), pos, image_count) ||
            !read_le(bytes.data(), bytes.size(), pos, mip_header_size)) {
            res.error = "Truncated RE Engine TEX header";
            return res;
        }
        mip_count = static_cast<uint8_t>(mip_header_size / kMipHeaderSize);
    } else {
        if (!read_le(bytes.data(), bytes.size(), pos, mip_count) ||
            !read_le(bytes.data(), bytes.size(), pos, image_count)) {
            res.error = "Truncated RE Engine TEX header";
            return res;
        }
    }

    uint32_t raw_format = 0;
    int32_t swizzle_control = -1;
    uint32_t cubemap_marker = 0;
    uint32_t flags = 0;
    if (!read_le(bytes.data(), bytes.size(), pos, raw_format) ||
        !read_le(bytes.data(), bytes.size(), pos, swizzle_control) ||
        !read_le(bytes.data(), bytes.size(), pos, cubemap_marker) ||
        !read_le(bytes.data(), bytes.size(), pos, flags)) {
        res.error = "Truncated RE Engine TEX header";
        return res;
    }
    (void)swizzle_control;
    (void)cubemap_marker;
    (void)flags;

    if (serializer >= TexSerializerVersion::Modern) {
        // swizzleHeightDepth (1) + swizzleWidth (1) + null1 (2) + seven (2) + one (2) = 8 bytes
        if (pos + 8 > bytes.size()) {
            res.error = "Truncated Modern RE Engine TEX header";
            return res;
        }
        pos += 8;
    }

    const uint32_t effective_images = std::max<uint32_t>(1u, image_count);
    const uint32_t total_mips = static_cast<uint32_t>(mip_count) * effective_images;
    if (total_mips == 0) {
        res.error = "RE Engine TEX has no mipmaps";
        return res;
    }

    std::vector<MipHeader> mips(total_mips);
    for (uint32_t i = 0; i < total_mips; ++i) {
        if (!read_le(bytes.data(), bytes.size(), pos, mips[i].offset) ||
            !read_le(bytes.data(), bytes.size(), pos, mips[i].pitch) ||
            !read_le(bytes.data(), bytes.size(), pos, mips[i].size)) {
            res.error = "Truncated RE Engine TEX mip header table";
            return res;
        }
    }

    // Determine whether GDeflate compressed headers are present (matches TexFile.cs heuristic).
    bool is_gdeflate = false;
    std::vector<CompressedMipHeader> compressed_headers;
    if (serializer == TexSerializerVersion::GDeflate && mips[0].offset >= 0) {
        size_t cpos = static_cast<size_t>(mips[0].offset);
        if (cpos + static_cast<size_t>(total_mips) * 8 <= bytes.size()) {
            compressed_headers.resize(total_mips);
            bool valid = true;
            const size_t cdata_start = cpos + static_cast<size_t>(total_mips) * 8;
            for (uint32_t i = 0; i < total_mips; ++i) {
                read_le(bytes.data(), bytes.size(), cpos, compressed_headers[i].size);
                read_le(bytes.data(), bytes.size(), cpos, compressed_headers[i].offset);
                const auto& c = compressed_headers[i];
                if (c.size <= 0 || c.offset < 0 ||
                    cdata_start + static_cast<size_t>(c.offset) + static_cast<size_t>(c.size) > bytes.size()) {
                    valid = false;
                    break;
                }
                if (i == 0 && c.offset != 0) {
                    valid = false;
                    break;
                }
                if (i > 0 && c.offset == 0) {
                    valid = false;
                    break;
                }
            }
            is_gdeflate = valid;
        }
    }

    // Extract mip 0 raw pixel/block bytes.
    const MipHeader& mip0 = mips[0];
    if (mip0.offset < 0 || mip0.size <= 0) {
        res.error = "Invalid RE Engine TEX mip 0 header";
        return res;
    }

    std::vector<uint8_t> mip0_owned;
    const uint8_t* mip0_ptr = nullptr;
    size_t mip0_size = 0;

    if (is_gdeflate) {
        const size_t cdata_start = static_cast<size_t>(mip0.offset) + static_cast<size_t>(total_mips) * 8;
        const size_t c_off = cdata_start + static_cast<size_t>(compressed_headers[0].offset);
        const size_t c_size = static_cast<size_t>(compressed_headers[0].size);
        const uint8_t* c_ptr = bytes.data() + c_off;

        if (c_size >= 2 &&
            static_cast<uint16_t>(c_ptr[0] | (static_cast<uint16_t>(c_ptr[1]) << 8)) == kGDeflateMagic) {
            mip0_owned.resize(static_cast<size_t>(mip0.size));
            if (!decompress_gdeflate_stream(c_ptr, c_size, mip0_owned, res.error)) {
                return res;
            }
            mip0_ptr = mip0_owned.data();
            mip0_size = mip0_owned.size();
        } else {
            // Mip 0 stored uncompressed inside GDeflate container.
            mip0_ptr = c_ptr;
            mip0_size = c_size;
        }
    } else {
        if (static_cast<size_t>(mip0.offset) + static_cast<size_t>(mip0.size) > bytes.size()) {
            res.error = "RE Engine TEX mip 0 exceeds file size";
            return res;
        }
        mip0_ptr = bytes.data() + static_cast<size_t>(mip0.offset);
        mip0_size = static_cast<size_t>(mip0.size);
    }

    // Resolve DXGI format (handle typeless formats cleanly).
    DXGI_FORMAT dxgi_fmt = static_cast<DXGI_FORMAT>(raw_format);
    if (!DirectX::IsValid(dxgi_fmt) || dxgi_fmt == DXGI_FORMAT_UNKNOWN) {
        res.error = "Unsupported RE Engine TEX DXGI format (" + std::to_string(raw_format) + ")";
        return res;
    }
    if (DirectX::IsTypeless(dxgi_fmt)) {
        if (dxgi_fmt == DXGI_FORMAT_BC6H_TYPELESS) {
            dxgi_fmt = DXGI_FORMAT_BC6H_UF16;
        } else {
            const DXGI_FORMAT unorm = DirectX::MakeTypelessUNORM(dxgi_fmt);
            dxgi_fmt = (unorm != dxgi_fmt) ? unorm : DirectX::MakeTypelessFLOAT(dxgi_fmt);
        }
    }

    size_t tight_row_pitch = 0;
    size_t tight_slice_pitch = 0;
    HRESULT hr = DirectX::ComputePitch(dxgi_fmt, width, height, tight_row_pitch, tight_slice_pitch);
    if (FAILED(hr) || tight_row_pitch == 0 || tight_slice_pitch == 0) {
        res.error = "Failed to compute pitch for RE Engine TEX format";
        return res;
    }

    const bool is_compressed = DirectX::IsCompressed(dxgi_fmt);
    const size_t row_count = is_compressed ? (static_cast<size_t>(height) + 3u) / 4u : static_cast<size_t>(height);
    const size_t src_pitch = (mip0.pitch > 0 && static_cast<size_t>(mip0.pitch) >= tight_row_pitch)
        ? static_cast<size_t>(mip0.pitch)
        : tight_row_pitch;

    // Unpack padded rows into a tight buffer so DirectXTex never reads past mip0_size.
    std::vector<uint8_t> tight_buf(tight_slice_pitch, 0);
    if (src_pitch == tight_row_pitch && mip0_size >= tight_slice_pitch) {
        std::memcpy(tight_buf.data(), mip0_ptr, tight_slice_pitch);
    } else {
        for (size_t r = 0; r < row_count; ++r) {
            const size_t src_row_off = r * src_pitch;
            if (src_row_off >= mip0_size) break;
            const size_t copy_bytes = std::min(tight_row_pitch, mip0_size - src_row_off);
            std::memcpy(tight_buf.data() + r * tight_row_pitch, mip0_ptr + src_row_off, copy_bytes);
        }
    }

    DirectX::Image src_img{};
    src_img.width = width;
    src_img.height = height;
    src_img.format = dxgi_fmt;
    src_img.rowPitch = tight_row_pitch;
    src_img.slicePitch = tight_slice_pitch;
    src_img.pixels = tight_buf.data();

    const bool src_is_hdr =
        dxgi_fmt == DXGI_FORMAT_BC6H_UF16 || dxgi_fmt == DXGI_FORMAT_BC6H_SF16 ||
        dxgi_fmt == DXGI_FORMAT_R16G16B16A16_FLOAT || dxgi_fmt == DXGI_FORMAT_R32G32B32A32_FLOAT ||
        dxgi_fmt == DXGI_FORMAT_R32G32B32_FLOAT || dxgi_fmt == DXGI_FORMAT_R16_FLOAT ||
        dxgi_fmt == DXGI_FORMAT_R16G16_FLOAT || dxgi_fmt == DXGI_FORMAT_R32_FLOAT ||
        dxgi_fmt == DXGI_FORMAT_R11G11B10_FLOAT;

    const bool src_is_srgb = DirectX::IsSRGB(dxgi_fmt);
    const DXGI_FORMAT target_fmt = src_is_hdr
        ? DXGI_FORMAT_R16G16B16A16_FLOAT
        : (src_is_srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);

    DirectX::ScratchImage processed;
    const DirectX::Image* slice = &src_img;

    if (is_compressed) {
        hr = DirectX::Decompress(src_img, target_fmt, processed);
        if (FAILED(hr)) {
            res.error = "RE Engine TEX block decompression failed";
            return res;
        }
        slice = processed.GetImage(0, 0, 0);
    } else if (dxgi_fmt != target_fmt) {
        hr = DirectX::Convert(src_img, target_fmt, DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, processed);
        if (FAILED(hr)) {
            res.error = "RE Engine TEX format conversion failed";
            return res;
        }
        slice = processed.GetImage(0, 0, 0);
    }

    if (!slice || !slice->pixels) {
        res.error = "RE Engine TEX produced empty image";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = static_cast<int>(slice->width);
    img.height = static_cast<int>(slice->height);
    img.source_channels = 4;
    img.bit_depth = src_is_hdr ? 16 : 8;
    img.is_float = src_is_hdr;
    img.is_hdr = src_is_hdr;
    img.has_alpha = DirectX::HasAlpha(dxgi_fmt);
    img.file_size = file_size;
    img.format_name = std::string("RE TEX (") + version_label + ")";
    img.compression_name = std::string(dxgi_format_short_name(dxgi_fmt)) + (is_gdeflate ? " + GDeflate" : "");

    if (src_is_hdr) {
        ImageLayer layer;
        layer.name = "RGBA";
        layer.is_half = true;
        layer.pixel_channels = 4;
        layer.has_alpha = img.has_alpha;
        layer.half_rgba.resize(static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * 4);
        const size_t row_bytes = static_cast<size_t>(img.width) * 8;
        for (int y = 0; y < img.height; ++y) {
            std::memcpy(layer.half_rgba.data() + static_cast<size_t>(y) * img.width * 4,
                        slice->pixels + static_cast<size_t>(y) * slice->rowPitch, row_bytes);
        }
        img.layers.push_back(std::move(layer));
    } else {
        img.u8_rgba.resize(static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * 4);
        const size_t row_bytes = static_cast<size_t>(img.width) * 4;
        for (int y = 0; y < img.height; ++y) {
            std::memcpy(img.u8_rgba.data() + static_cast<size_t>(y) * img.width * 4,
                        slice->pixels + static_cast<size_t>(y) * slice->rowPitch, row_bytes);
        }
    }

    res.image = std::move(img);
    return res;
}

} // namespace viewexer
