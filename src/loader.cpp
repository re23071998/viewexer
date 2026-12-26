#include "loader.h"
#include "re_tex.h"

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "png_wuffs.h"
#ifdef VIEWEXER_HAS_IMAGE_PNG
#include <viewexer_png.h>
#endif
#include <tiffio.h>
#include <jpeglib.h>
#include <webp/decode.h>
#include <webp/demux.h>
#include <avif/avif.h>
#include <DirectXTex.h>
#include <jxl/decode.h>
#include <jxl/decode_cxx.h>
#include <jxl/thread_parallel_runner_cxx.h>
#ifdef VIEWEXER_HAS_RESVG
#include <resvg.h>
#else
#include <nanosvg.h>
#include <nanosvgrast.h>
#endif
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <csetjmp>

#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfChromaticitiesAttribute.h>
#include <OpenEXR/ImfCompressionAttribute.h>
#include <OpenEXR/ImfFrameBuffer.h>
#include <OpenEXR/ImfHeader.h>
#include <OpenEXR/ImfIO.h>
#include <OpenEXR/ImfInputPart.h>
#include <OpenEXR/ImfMultiPartInputFile.h>
#include <OpenEXR/ImfStandardAttributes.h>
#include <OpenEXR/ImfThreading.h>
#include <Imath/half.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace viewexer {

namespace {

std::wstring to_lower_w(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        out.push_back(static_cast<wchar_t>(std::towlower(ch)));
    }
    return out;
}

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool read_all_bytes(const std::filesystem::path& path, std::vector<uint8_t>& out, std::string& err) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        err = "Failed to open file";
        return false;
    }
    const auto size = f.tellg();
    if (size <= 0) {
        err = "File is empty";
        return false;
    }
    out.resize(static_cast<size_t>(size));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(out.data()), size)) {
        err = "Failed to read file bytes";
        return false;
    }
    return true;
}

// Unicode-safe OpenEXR IStream backed by std::ifstream(std::filesystem::path).
class FileIStream final : public Imf::IStream {
public:
    FileIStream(const std::filesystem::path& path, const char* utf8_name)
        : Imf::IStream(utf8_name), stream_(path, std::ios::binary) {
        if (!stream_) {
            throw std::runtime_error("Cannot open EXR file");
        }
    }

    bool read(char c[], int n) override {
        stream_.read(c, n);
        if (stream_.gcount() != n) {
            throw std::runtime_error("Unexpected EOF in EXR file");
        }
        return !stream_.eof();
    }

    uint64_t tellg() override {
        return static_cast<uint64_t>(stream_.tellg());
    }

    void seekg(uint64_t pos) override {
        stream_.clear();
        stream_.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
    }

    void clear() override {
        stream_.clear();
    }

private:
    std::ifstream stream_;
};

const char* exr_compression_name(Imf::Compression c) {
    switch (c) {
    case Imf::NO_COMPRESSION: return "None";
    case Imf::RLE_COMPRESSION: return "RLE";
    case Imf::ZIPS_COMPRESSION: return "ZIPS";
    case Imf::ZIP_COMPRESSION: return "ZIP";
    case Imf::PIZ_COMPRESSION: return "PIZ";
    case Imf::PXR24_COMPRESSION: return "PXR24";
    case Imf::B44_COMPRESSION: return "B44";
    case Imf::B44A_COMPRESSION: return "B44A";
    case Imf::DWAA_COMPRESSION: return "DWAA";
    case Imf::DWAB_COMPRESSION: return "DWAB";
    default: return "EXR";
    }
}

std::string detect_exr_colorspace(const Imf::Header& header) {
    if (const auto* aces = header.findTypedAttribute<Imf::IntAttribute>("acesImageContainerFlag")) {
        if (aces->value() != 0) return "ACES2065-1";
    }
    if (Imf::hasChromaticities(header)) {
        const Imf::Chromaticities& c = Imf::chromaticities(header);
        auto near_pt = [](const Imath::V2f& a, float x, float y) {
            return std::fabs(a.x - x) < 0.015f && std::fabs(a.y - y) < 0.015f;
        };
        // ACEScg (AP1)
        if (near_pt(c.red, 0.713f, 0.293f) && near_pt(c.green, 0.165f, 0.830f) && near_pt(c.blue, 0.128f, 0.044f)) {
            return "ACEScg";
        }
        // ACES2065-1 (AP0)
        if (near_pt(c.red, 0.7347f, 0.2653f) && near_pt(c.green, 0.0f, 1.0f) && near_pt(c.blue, 0.0001f, -0.077f)) {
            return "ACES2065-1";
        }
        // Rec.709 / sRGB primaries
        if (near_pt(c.red, 0.64f, 0.33f) && near_pt(c.green, 0.30f, 0.60f) && near_pt(c.blue, 0.15f, 0.06f)) {
            return "Linear Rec.709";
        }
    }
    return {};
}

// Maps a channel suffix ("R", "G", "B", "A", "X", "Y", "Z", etc.) to RGBA slot 0..3, or -1.
int channel_suffix_to_slot(const std::string& suffix) {
    const std::string s = to_lower_ascii(suffix);
    if (s == "r" || s == "red" || s == "x" || s == "u") return 0;
    if (s == "g" || s == "green" || s == "y" || s == "v") return 1;
    if (s == "b" || s == "blue" || s == "z" || s == "w") return 2;
    if (s == "a" || s == "alpha") return 3;
    return -1;
}

LoadResult load_exr(const std::filesystem::path& path, uint64_t file_size) {
    static std::once_flag exr_threads_once;
    std::call_once(exr_threads_once, []() {
        const unsigned n = std::thread::hardware_concurrency();
        if (n > 1) Imf::setGlobalThreadCount(static_cast<int>(n));
    });

    LoadResult res;
    try {
        const std::string utf8_name = path_to_utf8(path.filename());
        FileIStream stream(path, utf8_name.c_str());
        Imf::MultiPartInputFile file(stream);

        const int num_parts = file.parts();
        if (num_parts <= 0) {
            res.error = "EXR has no parts";
            return res;
        }

        const Imf::Header& h0 = file.header(0);
        const Imath::Box2i dw0 = h0.dataWindow();
        const int width = dw0.max.x - dw0.min.x + 1;
        const int height = dw0.max.y - dw0.min.y + 1;
        if (width <= 0 || height <= 0) {
            res.error = "Invalid EXR dataWindow";
            return res;
        }

        ImageData img;
        img.path = path;
        img.width = width;
        img.height = height;
        img.is_float = true;
        img.is_hdr = true;
        img.file_size = file_size;
        img.compression_name = exr_compression_name(h0.compression());
        img.detected_colorspace = detect_exr_colorspace(h0);

        bool any_half = false;
        bool any_float = false;
        int total_channels = 0;

        for (int p = 0; p < num_parts; ++p) {
            const Imf::Header& hdr = file.header(p);
            const Imath::Box2i dw = hdr.dataWindow();
            const int pw = dw.max.x - dw.min.x + 1;
            const int ph = dw.max.y - dw.min.y + 1;
            if (pw != width || ph != height) {
                continue;
            }

            std::string part_prefix;
            if (num_parts > 1 && hdr.hasName()) {
                part_prefix = hdr.name();
            }

            struct ChannelEntry {
                std::string full_name;
                std::string suffix;
                Imf::PixelType type;
            };
            std::map<std::string, std::vector<ChannelEntry>> grouped;

            const Imf::ChannelList& cl = hdr.channels();
            for (auto it = cl.begin(); it != cl.end(); ++it) {
                ++total_channels;
                if (it.channel().type == Imf::HALF) any_half = true;
                if (it.channel().type == Imf::FLOAT) any_float = true;

                const std::string full_name = it.name();
                const auto dot = full_name.rfind('.');
                std::string layer_name;
                std::string suffix;
                if (dot == std::string::npos) {
                    layer_name = part_prefix.empty() ? "RGBA" : part_prefix;
                    suffix = full_name;
                } else {
                    layer_name = full_name.substr(0, dot);
                    if (!part_prefix.empty() && layer_name != part_prefix) {
                        layer_name = part_prefix + "." + layer_name;
                    }
                    suffix = full_name.substr(dot + 1);
                }
                grouped[layer_name].push_back({full_name, suffix, it.channel().type});
            }

            if (grouped.empty()) continue;

            const size_t base_layer_idx = img.layers.size();
            Imf::FrameBuffer fb;
            std::vector<bool> layer_is_single_scalar;
            const uint16_t half_one = Imath::half(1.0f).bits();

            for (const auto& [layer_name, chans] : grouped) {
                bool layer_all_half = true;
                for (const auto& ce : chans) {
                    if (ce.type != Imf::HALF) {
                        layer_all_half = false;
                        break;
                    }
                }

                ImageLayer layer;
                layer.name = layer_name;
                layer.is_data = is_data_layer_name(layer_name);
                layer.is_half = layer_all_half;
                layer.pixel_channels = (chans.size() == 1) ? 1 : 4;
                const size_t n_elems = static_cast<size_t>(width) * static_cast<size_t>(height) *
                                       static_cast<size_t>(layer.pixel_channels);
                if (layer.is_half) {
                    layer.half_rgba.resize(n_elems, 0);
                    if (layer.pixel_channels == 4) {
                        for (size_t i = 3; i < n_elems; i += 4) layer.half_rgba[i] = half_one;
                    }
                } else {
                    layer.float_rgba.resize(n_elems, 0.0f);
                    if (layer.pixel_channels == 4) {
                        for (size_t i = 3; i < n_elems; i += 4) layer.float_rgba[i] = 1.0f;
                    }
                }
                for (const auto& ce : chans) {
                    layer.channel_names.push_back(ce.full_name);
                }
                layer_is_single_scalar.push_back(chans.size() == 1);
                img.layers.push_back(std::move(layer));
            }

            size_t li = 0;
            for (const auto& [layer_name, chans] : grouped) {
                ImageLayer& layer = img.layers[base_layer_idx + li];
                bool slot_used[4] = {false, false, false, false};

                for (const auto& ce : chans) {
                    int slot = (layer.pixel_channels == 1) ? 0 : channel_suffix_to_slot(ce.suffix);
                    if (slot < 0) {
                        for (int s = 0; s < 4; ++s) {
                            if (!slot_used[s]) {
                                slot = s;
                                break;
                            }
                        }
                    }
                    if (slot < 0 || slot >= layer.pixel_channels) continue;
                    slot_used[slot] = true;
                    if (slot == 3) layer.has_alpha = true;

                    const size_t stride_ch = static_cast<size_t>(layer.pixel_channels);
                    if (layer.is_half) {
                        const size_t x_stride = sizeof(uint16_t) * stride_ch;
                        const size_t y_stride = x_stride * static_cast<size_t>(width);
                        char* origin = reinterpret_cast<char*>(layer.half_rgba.data() + slot)
                                       - static_cast<ptrdiff_t>(dw.min.x) * static_cast<ptrdiff_t>(x_stride)
                                       - static_cast<ptrdiff_t>(dw.min.y) * static_cast<ptrdiff_t>(y_stride);
                        fb.insert(ce.full_name, Imf::Slice(Imf::HALF, origin, x_stride, y_stride, 1, 1, slot == 3 ? 1.0 : 0.0));
                    } else {
                        const size_t x_stride = sizeof(float) * stride_ch;
                        const size_t y_stride = x_stride * static_cast<size_t>(width);
                        char* origin = reinterpret_cast<char*>(layer.float_rgba.data() + slot)
                                       - static_cast<ptrdiff_t>(dw.min.x) * static_cast<ptrdiff_t>(x_stride)
                                       - static_cast<ptrdiff_t>(dw.min.y) * static_cast<ptrdiff_t>(y_stride);
                        fb.insert(ce.full_name, Imf::Slice(Imf::FLOAT, origin, x_stride, y_stride, 1, 1, slot == 3 ? 1.0 : 0.0));
                    }
                }
                ++li;
            }

            Imf::InputPart part(file, p);
            part.setFrameBuffer(fb);
            part.readPixels(dw.min.y, dw.max.y);
            (void)layer_is_single_scalar;
        }

        if (img.layers.empty()) {
            res.error = "No readable layers in EXR";
            return res;
        }

        auto it = std::find_if(img.layers.begin(), img.layers.end(),
                               [](const ImageLayer& l) { return l.name == "RGBA"; });
        if (it != img.layers.end() && it != img.layers.begin()) {
            std::rotate(img.layers.begin(), it, it + 1);
        }

        img.source_channels = total_channels;
        img.bit_depth = any_float ? 32 : 16;
        img.has_alpha = img.layers[0].has_alpha;
        img.format_name = any_float ? (any_half ? "EXR 16/32F" : "EXR 32F") : "EXR 16F";

        res.image = std::move(img);
        return res;
    } catch (const std::exception& e) {
        res.error = std::string("EXR error: ") + e.what();
        return res;
    }
}

LoadResult load_webp(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    LoadResult res;
    WebPBitstreamFeatures features{};
    if (WebPGetFeatures(bytes.data(), bytes.size(), &features) != VP8_STATUS_OK) {
        res.error = "Invalid WebP header";
        return res;
    }

    if (features.has_animation) {
        WebPData wdata{bytes.data(), bytes.size()};
        WebPAnimDecoderOptions opts;
        WebPAnimDecoderOptionsInit(&opts);
        opts.color_mode = MODE_RGBA;

        WebPAnimDecoder* dec = WebPAnimDecoderNew(&wdata, &opts);
        if (!dec) {
            res.error = "WebPAnimDecoderNew failed";
            return res;
        }

        WebPAnimInfo info{};
        if (!WebPAnimDecoderGetInfo(dec, &info) || info.canvas_width == 0 || info.canvas_height == 0) {
            WebPAnimDecoderDelete(dec);
            res.error = "WebPAnimDecoderGetInfo failed";
            return res;
        }

        ImageData img;
        img.path = path;
        img.width = static_cast<int>(info.canvas_width);
        img.height = static_cast<int>(info.canvas_height);
        img.source_channels = features.has_alpha ? 4 : 3;
        img.bit_depth = 8;
        img.has_alpha = features.has_alpha != 0;
        img.file_size = bytes.size();
        img.format_name = (info.frame_count > 1) ? "WebP (Anim)" : "WebP";

        const size_t frame_bytes = static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * 4;
        int prev_ts = 0;
        while (WebPAnimDecoderHasMoreFrames(dec)) {
            uint8_t* buf = nullptr;
            int ts = 0;
            if (!WebPAnimDecoderGetNext(dec, &buf, &ts)) break;
            int delay = ts - prev_ts;
            prev_ts = ts;
            if (delay < 16) delay = 100;

            AnimFrame f;
            f.u8_rgba.assign(buf, buf + frame_bytes);
            f.delay_ms = delay;
            img.frames.push_back(std::move(f));
        }
        WebPAnimDecoderDelete(dec);

        if (img.frames.size() == 1) {
            img.u8_rgba = std::move(img.frames[0].u8_rgba);
            img.frames.clear();
            img.format_name = "WebP";
        }
        if (!img.valid()) {
            res.error = "Animated WebP produced no frames";
            return res;
        }
        res.image = std::move(img);
        return res;
    }

    int w = 0, h = 0;
    uint8_t* decoded = WebPDecodeRGBA(bytes.data(), bytes.size(), &w, &h);
    if (!decoded || w <= 0 || h <= 0) {
        res.error = "WebP decode failed";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = w;
    img.height = h;
    img.source_channels = features.has_alpha ? 4 : 3;
    img.bit_depth = 8;
    img.is_float = false;
    img.is_hdr = false;
    img.has_alpha = features.has_alpha != 0;
    img.file_size = bytes.size();
    img.format_name = "WebP";
    img.u8_rgba.assign(decoded, decoded + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    WebPFree(decoded);

    res.image = std::move(img);
    return res;
}

LoadResult load_gif(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    LoadResult res;
    int* delays = nullptr;
    int w = 0, h = 0, frames = 0, comp = 0;
    uint8_t* pixels = stbi_load_gif_from_memory(
        bytes.data(), static_cast<int>(bytes.size()), &delays, &w, &h, &frames, &comp, 4);
    if (!pixels || w <= 0 || h <= 0 || frames <= 0) {
        if (delays) stbi_image_free(delays);
        res.error = stbi_failure_reason() ? stbi_failure_reason() : "GIF decode failed";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = w;
    img.height = h;
    img.source_channels = comp;
    img.bit_depth = 8;
    img.has_alpha = true;
    img.file_size = bytes.size();
    img.format_name = (frames > 1) ? "GIF (Anim)" : "GIF";

    const size_t frame_bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    if (frames == 1) {
        img.u8_rgba.assign(pixels, pixels + frame_bytes);
    } else {
        img.frames.reserve(static_cast<size_t>(frames));
        for (int i = 0; i < frames; ++i) {
            AnimFrame f;
            const uint8_t* src = pixels + static_cast<size_t>(i) * frame_bytes;
            f.u8_rgba.assign(src, src + frame_bytes);
            int d = delays ? delays[i] : 100;
            if (d < 16) d = 100;
            f.delay_ms = d;
            img.frames.push_back(std::move(f));
        }
    }

    stbi_image_free(pixels);
    if (delays) stbi_image_free(delays);
    res.image = std::move(img);
    return res;
}

LoadResult load_avif(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    LoadResult res;
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) {
        res.error = "avifDecoderCreate failed";
        return res;
    }
    dec->maxThreads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));

    avifResult r = avifDecoderSetIOMemory(dec, bytes.data(), bytes.size());
    if (r == AVIF_RESULT_OK) r = avifDecoderParse(dec);
    if (r == AVIF_RESULT_OK) r = avifDecoderNextImage(dec);
    if (r != AVIF_RESULT_OK || !dec->image) {
        res.error = std::string("AVIF decode failed: ") + avifResultToString(r);
        avifDecoderDestroy(dec);
        return res;
    }

    avifRGBImage rgb{};
    avifRGBImageSetDefaults(&rgb, dec->image);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = 8;
    rgb.rowBytes = static_cast<uint32_t>(dec->image->width) * 4u;

    ImageData img;
    img.path = path;
    img.width = static_cast<int>(dec->image->width);
    img.height = static_cast<int>(dec->image->height);
    img.source_channels = dec->alphaPresent ? 4 : 3;
    img.bit_depth = static_cast<int>(dec->image->depth);
    img.is_float = false;
    img.is_hdr = false;
    img.has_alpha = dec->alphaPresent != 0;
    img.file_size = bytes.size();
    img.format_name = "AVIF";
    img.u8_rgba.resize(static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * 4);
    rgb.pixels = img.u8_rgba.data();

    r = avifImageYUVToRGB(dec->image, &rgb);
    avifDecoderDestroy(dec);
    if (r != AVIF_RESULT_OK) {
        res.error = std::string("AVIF YUV->RGB failed: ") + avifResultToString(r);
        return res;
    }

    res.image = std::move(img);
    return res;
}

LoadResult load_dds(const std::filesystem::path& path, uint64_t file_size) {
    LoadResult res;
    DirectX::TexMetadata meta{};
    DirectX::ScratchImage scratch;
    HRESULT hr = DirectX::LoadFromDDSFile(path.c_str(), DirectX::DDS_FLAGS_NONE, &meta, scratch);
    if (FAILED(hr)) {
        res.error = "Failed to load DDS";
        return res;
    }

    const bool src_is_hdr =
        meta.format == DXGI_FORMAT_BC6H_UF16 || meta.format == DXGI_FORMAT_BC6H_SF16 ||
        meta.format == DXGI_FORMAT_BC6H_TYPELESS ||
        meta.format == DXGI_FORMAT_R16G16B16A16_FLOAT || meta.format == DXGI_FORMAT_R32G32B32A32_FLOAT ||
        meta.format == DXGI_FORMAT_R32G32B32_FLOAT || meta.format == DXGI_FORMAT_R16_FLOAT ||
        meta.format == DXGI_FORMAT_R32_FLOAT || meta.format == DXGI_FORMAT_R11G11B10_FLOAT;

    const DXGI_FORMAT target_fmt = src_is_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;

    DirectX::ScratchImage processed;
    const DirectX::Image* slice = scratch.GetImage(0, 0, 0);
    if (!slice) {
        res.error = "Empty DDS";
        return res;
    }

    if (DirectX::IsCompressed(meta.format)) {
        hr = DirectX::Decompress(*slice, target_fmt, processed);
        if (FAILED(hr)) {
            res.error = "DDS decompression failed";
            return res;
        }
        slice = processed.GetImage(0, 0, 0);
    } else if (meta.format != target_fmt) {
        hr = DirectX::Convert(*slice, target_fmt, DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, processed);
        if (FAILED(hr)) {
            res.error = "DDS format conversion failed";
            return res;
        }
        slice = processed.GetImage(0, 0, 0);
    }

    ImageData img;
    img.path = path;
    img.width = static_cast<int>(slice->width);
    img.height = static_cast<int>(slice->height);
    img.source_channels = 4;
    img.bit_depth = src_is_hdr ? 16 : 8;
    img.is_float = src_is_hdr;
    img.is_hdr = src_is_hdr;
    img.has_alpha = DirectX::HasAlpha(meta.format);
    img.file_size = file_size;
    img.format_name = src_is_hdr ? "DDS 16F" : "DDS";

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

LoadResult load_jxl(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    LoadResult res;
    auto runner = JxlThreadParallelRunnerMake(nullptr, JxlThreadParallelRunnerDefaultNumWorkerThreads());
    auto dec = JxlDecoderMake(nullptr);
    if (!dec || !runner) {
        res.error = "JxlDecoderMake failed";
        return res;
    }
    if (JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetParallelRunner(dec.get(), JxlThreadParallelRunner, runner.get()) != JXL_DEC_SUCCESS) {
        res.error = "JXL decoder setup failed";
        return res;
    }

    JxlDecoderSetInput(dec.get(), bytes.data(), bytes.size());
    JxlDecoderCloseInput(dec.get());

    JxlBasicInfo info{};
    ImageData img;
    bool got_info = false;
    bool got_image = false;

    while (true) {
        JxlDecoderStatus st = JxlDecoderProcessInput(dec.get());
        if (st == JXL_DEC_BASIC_INFO) {
            if (JxlDecoderGetBasicInfo(dec.get(), &info) != JXL_DEC_SUCCESS) {
                res.error = "JXL GetBasicInfo failed";
                return res;
            }
            got_info = true;
            img.path = path;
            img.width = static_cast<int>(info.xsize);
            img.height = static_cast<int>(info.ysize);
            img.source_channels = static_cast<int>(info.num_color_channels + (info.alpha_bits > 0 ? 1 : 0));
            img.bit_depth = static_cast<int>(info.bits_per_sample);
            img.has_alpha = info.alpha_bits > 0;
            img.is_float = info.bits_per_sample > 8;
            img.is_hdr = info.exponent_bits_per_sample > 0;
            img.file_size = bytes.size();
            img.format_name = img.is_float ? "JXL 32F" : "JXL";
        } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER && got_info) {
            JxlPixelFormat fmt{4, img.is_float ? JXL_TYPE_FLOAT : JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
            if (img.is_float) {
                ImageLayer layer;
                layer.name = "RGBA";
                layer.has_alpha = img.has_alpha;
                layer.float_rgba.resize(static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * 4);
                img.layers.push_back(std::move(layer));
                if (JxlDecoderSetImageOutBuffer(dec.get(), &fmt, img.layers[0].float_rgba.data(),
                                                img.layers[0].float_rgba.size() * sizeof(float)) != JXL_DEC_SUCCESS) {
                    res.error = "JXL SetImageOutBuffer failed";
                    return res;
                }
            } else {
                img.u8_rgba.resize(static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * 4);
                if (JxlDecoderSetImageOutBuffer(dec.get(), &fmt, img.u8_rgba.data(),
                                                img.u8_rgba.size()) != JXL_DEC_SUCCESS) {
                    res.error = "JXL SetImageOutBuffer failed";
                    return res;
                }
            }
        } else if (st == JXL_DEC_FULL_IMAGE) {
            got_image = true;
            break;
        } else if (st == JXL_DEC_SUCCESS) {
            break;
        } else {
            res.error = "JXL decode error";
            return res;
        }
    }

    if (!got_image || !img.valid()) {
        res.error = "JXL produced no image";
        return res;
    }
    res.image = std::move(img);
    return res;
}

struct ComScope {
    bool active = false;
    explicit ComScope(DWORD flags = COINIT_MULTITHREADED) {
        active = SUCCEEDED(CoInitializeEx(nullptr, flags));
    }
    ~ComScope() {
        if (active) CoUninitialize();
    }
};

LoadResult load_wic(const std::filesystem::path& path, uint64_t file_size, const char* fmt_label) {
    LoadResult res;
    ComScope com(COINIT_MULTITHREADED);

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        res.error = "WIC factory unavailable";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr)) {
        res.error = "HEIC/WIC codec not installed or unreadable";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        res.error = "WIC frame convert failed";
        return res;
    }

    UINT w = 0, h = 0;
    converter->GetSize(&w, &h);
    if (w == 0 || h == 0) {
        res.error = "Invalid WIC dimensions";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = static_cast<int>(w);
    img.height = static_cast<int>(h);
    img.source_channels = 4;
    img.bit_depth = 8;
    img.has_alpha = true;
    img.file_size = file_size;
    img.format_name = fmt_label;
    img.u8_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    hr = converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(img.u8_rgba.size()), img.u8_rgba.data());
    if (FAILED(hr)) {
        res.error = "WIC CopyPixels failed";
        return res;
    }
    res.image = std::move(img);
    return res;
}

struct JpegErrMgr {
    jpeg_error_mgr pub;
    jmp_buf env;
};

void jpeg_error_exit_fn(j_common_ptr cinfo) {
    auto* err = reinterpret_cast<JpegErrMgr*>(cinfo->err);
    longjmp(err->env, 1);
}

LoadResult load_jpeg_turbo(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    LoadResult res;
    jpeg_decompress_struct cinfo{};
    JpegErrMgr jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpeg_error_exit_fn;

    if (setjmp(jerr.env)) {
        jpeg_destroy_decompress(&cinfo);
        res.error = "libjpeg-turbo decode failed";
        return res;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, bytes.data(), static_cast<unsigned long>(bytes.size()));
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        res.error = "Invalid JPEG header";
        return res;
    }

    // Let stb_image handle rare CMYK/YCCK JPEGs cleanly; libjpeg-turbo handles all standard RGB/Gray.
    if (cinfo.jpeg_color_space == JCS_CMYK || cinfo.jpeg_color_space == JCS_YCCK) {
        jpeg_destroy_decompress(&cinfo);
        res.error = "CMYK JPEG fallback";
        return res;
    }

    cinfo.out_color_space = JCS_EXT_RGBA;
    jpeg_start_decompress(&cinfo);

    const int w = static_cast<int>(cinfo.output_width);
    const int h = static_cast<int>(cinfo.output_height);
    if (w <= 0 || h <= 0) {
        jpeg_destroy_decompress(&cinfo);
        res.error = "Invalid JPEG dimensions";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = w;
    img.height = h;
    img.source_channels = cinfo.num_components;
    img.bit_depth = 8;
    img.has_alpha = false;
    img.file_size = bytes.size();
    img.format_name = "JPEG";
    img.u8_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);

    const size_t stride = static_cast<size_t>(w) * 4;
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = img.u8_rgba.data() + static_cast<size_t>(cinfo.output_scanline) * stride;
        jpeg_read_scanlines(&cinfo, &row, 1);
    }

    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);

    res.image = std::move(img);
    return res;
}

#ifdef VIEWEXER_HAS_IMAGE_PNG
LoadResult load_png_rs(const std::filesystem::path& path, uint64_t file_size, int max_dim) {
    LoadResult res;
    struct AllocCtx {
        ImageData* img = nullptr;
        std::vector<AnimFrame> frames;
    };
    ImageData img;
    AllocCtx ctx{&img, {}};

    auto alloc_cb = [](void* user, uint32_t frame_idx, int32_t delay_ms, size_t byte_len) -> uint8_t* {
        auto* c = static_cast<AllocCtx*>(user);
        if (frame_idx == 0 && delay_ms == 0 && c->frames.empty()) {
            c->img->u8_rgba.resize(byte_len);
            return c->img->u8_rgba.data();
        }
        // Promote frame 0 into frames[] if APNG has multiple frames.
        if (c->frames.empty() && !c->img->u8_rgba.empty()) {
            AnimFrame f0;
            f0.u8_rgba = std::move(c->img->u8_rgba);
            f0.delay_ms = 100;
            c->frames.push_back(std::move(f0));
        }
        AnimFrame f;
        f.u8_rgba.resize(byte_len);
        f.delay_ms = delay_ms > 0 ? delay_ms : 100;
        c->frames.push_back(std::move(f));
        return c->frames.back().u8_rgba.data();
    };

    const std::wstring wpath = path.wstring();
    ViewexerPngInfo info{};
    const int32_t ok = viewexer_png_decode_file_w(
        reinterpret_cast<const uint16_t*>(wpath.data()), wpath.size(),
        max_dim, alloc_cb, &ctx, &info);
    if (!ok || info.width <= 0 || info.height <= 0) {
        res.error = "image-png decode failed";
        return res;
    }

    img.path = path;
    img.width = info.width;
    img.height = info.height;
    img.source_width = info.source_width;
    img.source_height = info.source_height;
    img.is_downscaled = (info.is_downscaled != 0);
    img.source_channels = info.source_channels;
    img.bit_depth = info.bit_depth;
    img.has_alpha = (info.has_alpha != 0);
    img.dpi_x = info.dpi_x;
    img.dpi_y = info.dpi_y;
    img.file_size = file_size;
    if (ctx.frames.size() > 1) {
        img.format_name = "APNG";
        img.frames = std::move(ctx.frames);
        img.u8_rgba.clear();
    } else {
        img.format_name = "PNG";
        if (img.u8_rgba.empty() && !ctx.frames.empty()) {
            img.u8_rgba = std::move(ctx.frames[0].u8_rgba);
        }
    }

    res.image = std::move(img);
    return res;
}
#endif

LoadResult load_png_wuffs(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    LoadResult res;
    ImageData img;
    int w = 0, h = 0, bit_depth = 8, channels = 4;
    bool has_alpha = true;
    auto alloc_cb = [](void* user, size_t n) -> uint8_t* {
        auto* vec = static_cast<std::vector<uint8_t>*>(user);
        vec->resize(n);
        return vec->data();
    };
    if (!decode_png_wuffs(bytes.data(), bytes.size(), alloc_cb, &img.u8_rgba,
                          &w, &h, &bit_depth, &channels, &has_alpha)) {
        res.error = "Wuffs PNG decode failed";
        return res;
    }

    img.path = path;
    img.width = w;
    img.height = h;
    img.source_channels = channels;
    img.bit_depth = bit_depth;
    img.has_alpha = has_alpha;
    img.file_size = bytes.size();
    img.format_name = "PNG";

    res.image = std::move(img);
    return res;
}

LoadResult load_wic_scaled_file(const std::filesystem::path& path, uint64_t file_size,
                                int max_dim, const char* fmt_label) {
    LoadResult res;
    ComScope com(COINIT_MULTITHREADED);

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        res.error = "WIC factory unavailable";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr)) {
        res.error = "WIC file decode failed";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        res.error = "WIC GetFrame failed";
        return res;
    }

    UINT src_w = 0, src_h = 0;
    frame->GetSize(&src_w, &src_h);
    if (src_w == 0 || src_h == 0) {
        res.error = "Invalid WIC dimensions";
        return res;
    }

    UINT dst_w = src_w;
    UINT dst_h = src_h;
    bool downscaled = false;
    if (max_dim > 0 && static_cast<int>(std::max(src_w, src_h)) > max_dim) {
        const double scale = static_cast<double>(max_dim) / static_cast<double>(std::max(src_w, src_h));
        dst_w = std::max(1u, static_cast<UINT>(std::llround(src_w * scale)));
        dst_h = std::max(1u, static_cast<UINT>(std::llround(src_h * scale)));
        downscaled = (dst_w < src_w || dst_h < src_h);
    }

    WICPixelFormatGUID src_pf{};
    int bit_depth = 8;
    int src_ch = 4;
    bool has_alpha = true;
    if (SUCCEEDED(frame->GetPixelFormat(&src_pf))) {
        if (src_pf == GUID_WICPixelFormat48bppRGB || src_pf == GUID_WICPixelFormat64bppRGBA ||
            src_pf == GUID_WICPixelFormat64bppBGRA || src_pf == GUID_WICPixelFormat16bppGray) {
            bit_depth = 16;
        }
        if (src_pf == GUID_WICPixelFormat24bppRGB || src_pf == GUID_WICPixelFormat24bppBGR ||
            src_pf == GUID_WICPixelFormat48bppRGB) {
            src_ch = 3;
            has_alpha = false;
        } else if (src_pf == GUID_WICPixelFormat8bppGray || src_pf == GUID_WICPixelFormat16bppGray) {
            src_ch = 1;
            has_alpha = false;
        }
    }

    Microsoft::WRL::ComPtr<IWICBitmapSource> source = frame;
    Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
    if (downscaled) {
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(), dst_w, dst_h, WICBitmapInterpolationModeFant))) {
            res.error = "WIC scaler failed";
            return res;
        }
        source = scaler;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        res.error = "WIC format convert failed";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = static_cast<int>(dst_w);
    img.height = static_cast<int>(dst_h);
    img.source_width = static_cast<int>(src_w);
    img.source_height = static_cast<int>(src_h);
    img.is_downscaled = downscaled;
    img.source_channels = src_ch;
    img.bit_depth = bit_depth;
    img.has_alpha = has_alpha;
    img.file_size = file_size;
    img.format_name = fmt_label;
    img.u8_rgba.resize(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 4);
    hr = converter->CopyPixels(nullptr, dst_w * 4, static_cast<UINT>(img.u8_rgba.size()), img.u8_rgba.data());
    if (FAILED(hr)) {
        res.error = "WIC CopyPixels failed";
        return res;
    }
    res.image = std::move(img);
    return res;
}

LoadResult load_wic_memory(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, const char* fmt_label) {
    LoadResult res;
    ComScope com(COINIT_MULTITHREADED);

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        res.error = "WIC factory unavailable";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICStream> stream;
    hr = factory->CreateStream(&stream);
    if (FAILED(hr) || FAILED(stream->InitializeFromMemory(
                          const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())))) {
        res.error = "WIC stream init failed";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr)) {
        res.error = "WIC decode failed";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        res.error = "WIC frame convert failed";
        return res;
    }

    UINT w = 0, h = 0;
    converter->GetSize(&w, &h);
    if (w == 0 || h == 0) {
        res.error = "Invalid WIC dimensions";
        return res;
    }

    // Detect PNG native bit depth (16-bit vs 8-bit) and alpha from source WIC pixel format.
    WICPixelFormatGUID src_pf{};
    int bit_depth = 8;
    int src_ch = 4;
    bool has_alpha = true;
    if (SUCCEEDED(frame->GetPixelFormat(&src_pf))) {
        if (src_pf == GUID_WICPixelFormat48bppRGB || src_pf == GUID_WICPixelFormat64bppRGBA ||
            src_pf == GUID_WICPixelFormat64bppBGRA || src_pf == GUID_WICPixelFormat16bppGray) {
            bit_depth = 16;
        }
        if (src_pf == GUID_WICPixelFormat24bppRGB || src_pf == GUID_WICPixelFormat24bppBGR ||
            src_pf == GUID_WICPixelFormat48bppRGB) {
            src_ch = 3;
            has_alpha = false;
        } else if (src_pf == GUID_WICPixelFormat8bppGray || src_pf == GUID_WICPixelFormat16bppGray) {
            src_ch = 1;
            has_alpha = false;
        }
    }

    ImageData img;
    img.path = path;
    img.width = static_cast<int>(w);
    img.height = static_cast<int>(h);
    img.source_channels = src_ch;
    img.bit_depth = bit_depth;
    img.has_alpha = has_alpha;
    img.file_size = bytes.size();
    img.format_name = fmt_label;
    img.u8_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    hr = converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(img.u8_rgba.size()), img.u8_rgba.data());
    if (FAILED(hr)) {
        res.error = "WIC CopyPixels failed";
        return res;
    }
    res.image = std::move(img);
    return res;
}

LoadResult load_svg(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    LoadResult res;
#ifdef VIEWEXER_HAS_RESVG
    // Check if the SVG contains text elements; only scan system fonts if needed.
    const std::string_view sv(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const bool has_text = (sv.find("<text") != std::string_view::npos ||
                           sv.find("<tspan") != std::string_view::npos);

    resvg_options* opt = resvg_options_create();
    if (!opt) {
        res.error = "resvg_options_create failed";
        return res;
    }
    resvg_options_set_dpi(opt, 96.0f);
    if (path.has_parent_path()) {
        const std::string dir_utf8 = path_to_utf8(path.parent_path());
        if (!dir_utf8.empty()) {
            resvg_options_set_resources_dir(opt, dir_utf8.c_str());
        }
    }
    if (has_text) {
        resvg_options_load_system_fonts(opt);
    }

    resvg_render_tree* tree = nullptr;
    const int32_t err = resvg_parse_tree_from_data(
        reinterpret_cast<const char*>(bytes.data()), bytes.size(), opt, &tree);
    resvg_options_destroy(opt);

    if (err != RESVG_OK || !tree) {
        if (tree) resvg_tree_destroy(tree);
        res.error = "Invalid or unsupported SVG";
        return res;
    }

    const resvg_size sz = resvg_get_image_size(tree);
    if (sz.width <= 0.0f || sz.height <= 0.0f) {
        resvg_tree_destroy(tree);
        res.error = "Invalid SVG dimensions";
        return res;
    }

    // Rasterize small icons crisply (min longest edge 1024px) while capping huge viewBoxes at 4096px.
    const float max_dim = std::max(sz.width, sz.height);
    float scale = 1.0f;
    if (max_dim < 1024.0f) {
        scale = 1024.0f / max_dim;
    } else if (max_dim > 4096.0f) {
        scale = 4096.0f / max_dim;
    }

    const int w = std::max(1, static_cast<int>(std::round(sz.width * scale)));
    const int h = std::max(1, static_cast<int>(std::round(sz.height * scale)));

    ImageData img;
    img.path = path;
    img.width = w;
    img.height = h;
    img.source_channels = 4;
    img.bit_depth = 8;
    img.has_alpha = true;
    img.file_size = bytes.size();
    img.format_name = "SVG";
    img.u8_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);

    const resvg_transform xform{scale, 0.0f, 0.0f, scale, 0.0f, 0.0f};
    resvg_render(tree, xform, static_cast<uint32_t>(w), static_cast<uint32_t>(h),
                 reinterpret_cast<char*>(img.u8_rgba.data()));
    resvg_tree_destroy(tree);

    // resvg outputs premultiplied RGBA8; convert to straight RGBA8 for our default shader pipeline.
    uint8_t* p = img.u8_rgba.data();
    const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
    for (size_t i = 0; i < total; ++i, p += 4) {
        const uint8_t a = p[3];
        if (a > 0 && a < 255) {
            const uint32_t half = a / 2;
            p[0] = static_cast<uint8_t>(std::min<uint32_t>(255, (static_cast<uint32_t>(p[0]) * 255u + half) / a));
            p[1] = static_cast<uint8_t>(std::min<uint32_t>(255, (static_cast<uint32_t>(p[1]) * 255u + half) / a));
            p[2] = static_cast<uint8_t>(std::min<uint32_t>(255, (static_cast<uint32_t>(p[2]) * 255u + half) / a));
        }
    }

    res.image = std::move(img);
    return res;
#else
    std::string xml(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    NSVGimage* svg = nsvgParse(xml.data(), "px", 96.0f);
    if (!svg || svg->width <= 0.0f || svg->height <= 0.0f) {
        if (svg) nsvgDelete(svg);
        res.error = "Invalid or empty SVG";
        return res;
    }

    // Rasterize small icons crisply (min longest edge 1024px) while capping huge viewBoxes at 4096px.
    const float max_dim = std::max(svg->width, svg->height);
    float scale = 1.0f;
    if (max_dim < 1024.0f) {
        scale = 1024.0f / max_dim;
    } else if (max_dim > 4096.0f) {
        scale = 4096.0f / max_dim;
    }

    const int w = std::max(1, static_cast<int>(std::round(svg->width * scale)));
    const int h = std::max(1, static_cast<int>(std::round(svg->height * scale)));

    NSVGrasterizer* rast = nsvgCreateRasterizer();
    if (!rast) {
        nsvgDelete(svg);
        res.error = "nsvgCreateRasterizer failed";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = w;
    img.height = h;
    img.source_channels = 4;
    img.bit_depth = 8;
    img.has_alpha = true;
    img.file_size = bytes.size();
    img.format_name = "SVG";
    img.u8_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);

    nsvgRasterize(rast, svg, 0.0f, 0.0f, scale, img.u8_rgba.data(), w, h, w * 4);
    nsvgDeleteRasterizer(rast);
    nsvgDelete(svg);

    res.image = std::move(img);
    return res;
#endif
}

LoadResult load_tiff(const std::filesystem::path& path, uint64_t file_size) {
    LoadResult res;
    TIFFSetWarningHandler(nullptr);
    TIFFSetErrorHandler(nullptr);

    TIFF* tif = TIFFOpenW(path.c_str(), "r");
    if (!tif) {
        res.error = "Failed to open TIFF";
        return res;
    }

    uint32_t w = 0, h = 0;
    uint16_t bps = 8, spp = 3, sample_fmt = SAMPLEFORMAT_UINT, planar_cfg = PLANARCONFIG_CONTIG;
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLEFORMAT, &sample_fmt);
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planar_cfg);

    if (w == 0 || h == 0) {
        TIFFClose(tif);
        res.error = "Invalid TIFF dimensions";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = static_cast<int>(w);
    img.height = static_cast<int>(h);
    img.source_channels = static_cast<int>(spp);
    img.bit_depth = static_cast<int>(bps);
    img.has_alpha = (spp >= 4);
    img.file_size = file_size;

    if (planar_cfg == PLANARCONFIG_CONTIG && !TIFFIsTiled(tif) &&
        ((bps == 32 && sample_fmt == SAMPLEFORMAT_IEEEFP) ||
         (bps == 16 && sample_fmt == SAMPLEFORMAT_UINT))) {
        const tmsize_t scanline_bytes = TIFFScanlineSize(tif);
        std::vector<uint8_t> row(static_cast<size_t>(scanline_bytes));
        img.is_float = true;
        img.is_hdr = (bps == 32 && sample_fmt == SAMPLEFORMAT_IEEEFP);
        img.format_name = img.is_hdr ? "TIFF 32F" : "TIFF 16";

        ImageLayer layer;
        layer.name = "RGBA";
        layer.has_alpha = (spp >= 4);
        layer.float_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);

        bool ok = true;
        for (uint32_t y = 0; y < h; ++y) {
            if (TIFFReadScanline(tif, row.data(), y, 0) < 0) {
                ok = false;
                break;
            }
            float* dst = layer.float_rgba.data() + static_cast<size_t>(y) * w * 4;
            if (bps == 32) {
                const float* src = reinterpret_cast<const float*>(row.data());
                for (uint32_t x = 0; x < w; ++x) {
                    const float* p = src + static_cast<size_t>(x) * spp;
                    if (spp == 1) {
                        dst[x * 4 + 0] = p[0];
                        dst[x * 4 + 1] = p[0];
                        dst[x * 4 + 2] = p[0];
                        dst[x * 4 + 3] = 1.0f;
                    } else if (spp == 2) {
                        dst[x * 4 + 0] = p[0];
                        dst[x * 4 + 1] = p[0];
                        dst[x * 4 + 2] = p[0];
                        dst[x * 4 + 3] = p[1];
                    } else {
                        dst[x * 4 + 0] = p[0];
                        dst[x * 4 + 1] = p[1];
                        dst[x * 4 + 2] = p[2];
                        dst[x * 4 + 3] = (spp >= 4) ? p[3] : 1.0f;
                    }
                }
            } else {
                const uint16_t* src = reinterpret_cast<const uint16_t*>(row.data());
                constexpr float inv65535 = 1.0f / 65535.0f;
                for (uint32_t x = 0; x < w; ++x) {
                    const uint16_t* p = src + static_cast<size_t>(x) * spp;
                    if (spp == 1) {
                        float v = p[0] * inv65535;
                        dst[x * 4 + 0] = v;
                        dst[x * 4 + 1] = v;
                        dst[x * 4 + 2] = v;
                        dst[x * 4 + 3] = 1.0f;
                    } else if (spp == 2) {
                        float v = p[0] * inv65535;
                        dst[x * 4 + 0] = v;
                        dst[x * 4 + 1] = v;
                        dst[x * 4 + 2] = v;
                        dst[x * 4 + 3] = p[1] * inv65535;
                    } else {
                        dst[x * 4 + 0] = p[0] * inv65535;
                        dst[x * 4 + 1] = p[1] * inv65535;
                        dst[x * 4 + 2] = p[2] * inv65535;
                        dst[x * 4 + 3] = (spp >= 4) ? p[3] * inv65535 : 1.0f;
                    }
                }
            }
        }
        TIFFClose(tif);
        if (ok) {
            img.layers.push_back(std::move(layer));
            res.image = std::move(img);
            return res;
        }
        res.error = "Failed reading TIFF scanlines";
        return res;
    }

    std::vector<uint32_t> abgr(static_cast<size_t>(w) * static_cast<size_t>(h));
    if (!TIFFReadRGBAImageOriented(tif, w, h, abgr.data(), ORIENTATION_TOPLEFT, 0)) {
        TIFFClose(tif);
        res.error = "TIFFReadRGBAImageOriented failed";
        return res;
    }
    TIFFClose(tif);

    img.is_float = false;
    img.is_hdr = false;
    img.format_name = "TIFF";
    img.u8_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    for (size_t i = 0; i < abgr.size(); ++i) {
        const uint32_t px = abgr[i];
        img.u8_rgba[i * 4 + 0] = static_cast<uint8_t>(TIFFGetR(px));
        img.u8_rgba[i * 4 + 1] = static_cast<uint8_t>(TIFFGetG(px));
        img.u8_rgba[i * 4 + 2] = static_cast<uint8_t>(TIFFGetB(px));
        img.u8_rgba[i * 4 + 3] = static_cast<uint8_t>(TIFFGetA(px));
    }

    res.image = std::move(img);
    return res;
}

std::string format_label_from_ext(const std::wstring& ext) {
    if (ext == L".png") return "PNG";
    if (ext == L".jpg" || ext == L".jpeg" || ext == L".jfif") return "JPEG";
    if (ext == L".tga") return "TGA";
    if (ext == L".bmp") return "BMP";
    if (ext == L".gif") return "GIF";
    if (ext == L".psd") return "PSD";
    if (ext == L".hdr") return "HDR";
    if (ext == L".ppm" || ext == L".pgm" || ext == L".pnm") return "PNM";
    return "IMAGE";
}

std::string trim_exif_str(std::string s) {
    while (!s.empty() && (s.back() == '\0' || s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
    if (start > 0) s.erase(0, start);
    return s;
}

bool starts_with_icase(const std::string& str, const std::string& prefix) {
    if (prefix.empty() || str.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(str[i]);
        const unsigned char b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) return false;
    }
    return true;
}

void parse_tiff_exif(const uint8_t* tiff, size_t len, ExifData& out, int& dpi_x, int& dpi_y) {
    if (!tiff || len < 8) return;
    bool le = false;
    if (tiff[0] == 'I' && tiff[1] == 'I') le = true;
    else if (tiff[0] == 'M' && tiff[1] == 'M') le = false;
    else return;

    auto r16 = [&](size_t off) -> uint16_t {
        if (off + 2 > len) return 0;
        return le ? static_cast<uint16_t>(tiff[off] | (tiff[off + 1] << 8))
                  : static_cast<uint16_t>((tiff[off] << 8) | tiff[off + 1]);
    };
    auto r32 = [&](size_t off) -> uint32_t {
        if (off + 4 > len) return 0;
        return le ? (static_cast<uint32_t>(tiff[off]) |
                     (static_cast<uint32_t>(tiff[off + 1]) << 8) |
                     (static_cast<uint32_t>(tiff[off + 2]) << 16) |
                     (static_cast<uint32_t>(tiff[off + 3]) << 24))
                  : ((static_cast<uint32_t>(tiff[off]) << 24) |
                     (static_cast<uint32_t>(tiff[off + 1]) << 16) |
                     (static_cast<uint32_t>(tiff[off + 2]) << 8) |
                     static_cast<uint32_t>(tiff[off + 3]));
    };

    if (r16(2) != 42) return;

    std::string make, model, date_fallback;
    double focal_mm = 0.0;
    uint32_t focal_35 = 0;
    uint32_t exif_ifd_off = 0;
    double x_res = 0.0, y_res = 0.0;
    uint32_t res_unit = 2;

    auto read_ascii = [&](uint32_t count, size_t val_field_off) -> std::string {
        if (count == 0 || count > 4096) return {};
        size_t data_off = (count <= 4) ? val_field_off : static_cast<size_t>(r32(val_field_off));
        if (data_off + count > len) return {};
        const char* p = reinterpret_cast<const char*>(tiff + data_off);
        size_t n = 0;
        while (n < count && p[n] != '\0') ++n;
        return trim_exif_str(std::string(p, n));
    };

    auto read_u32_val = [&](uint16_t type, size_t val_field_off, uint32_t& v) -> bool {
        if (type == 3) { v = r16(val_field_off); return true; }
        if (type == 4) { v = r32(val_field_off); return true; }
        return false;
    };

    auto read_rational = [&](uint16_t type, size_t val_field_off, double& v, uint32_t& num_out, uint32_t& den_out) -> bool {
        if (type != 5) return false;
        const size_t off = static_cast<size_t>(r32(val_field_off));
        if (off + 8 > len) return false;
        const uint32_t num = r32(off);
        const uint32_t den = r32(off + 4);
        if (den == 0) return false;
        num_out = num;
        den_out = den;
        v = static_cast<double>(num) / static_cast<double>(den);
        return true;
    };

    auto read_srational = [&](uint16_t type, size_t val_field_off, double& v) -> bool {
        if (type != 10) return false;
        const size_t off = static_cast<size_t>(r32(val_field_off));
        if (off + 8 > len) return false;
        const int32_t num = static_cast<int32_t>(r32(off));
        const int32_t den = static_cast<int32_t>(r32(off + 4));
        if (den == 0) return false;
        v = static_cast<double>(num) / static_cast<double>(den);
        return true;
    };

    auto fmt_exif_date = [](std::string s) -> std::string {
        if (s.size() >= 10 && s[4] == ':' && s[7] == ':') {
            s[4] = '-';
            s[7] = '-';
        }
        return s;
    };

    auto parse_ifd = [&](size_t ifd_off, bool is_exif) {
        if (ifd_off == 0 || ifd_off + 2 > len) return;
        const uint16_t entries = r16(ifd_off);
        if (entries > 512) return;
        for (uint16_t i = 0; i < entries; ++i) {
            const size_t e = ifd_off + 2 + static_cast<size_t>(i) * 12;
            if (e + 12 > len) break;
            const uint16_t tag = r16(e);
            const uint16_t type = r16(e + 2);
            const uint32_t count = r32(e + 4);
            const size_t voff = e + 8;

            if (!is_exif) {
                if (tag == 0x010F && type == 2) make = read_ascii(count, voff);
                else if (tag == 0x0110 && type == 2) model = read_ascii(count, voff);
                else if (tag == 0x011A) { uint32_t n = 0, d = 0; read_rational(type, voff, x_res, n, d); }
                else if (tag == 0x011B) { uint32_t n = 0, d = 0; read_rational(type, voff, y_res, n, d); }
                else if (tag == 0x0128) read_u32_val(type, voff, res_unit);
                else if (tag == 0x0131 && type == 2) out.software = read_ascii(count, voff);
                else if (tag == 0x0132 && type == 2) date_fallback = fmt_exif_date(read_ascii(count, voff));
                else if (tag == 0x013B && type == 2) out.artist = read_ascii(count, voff);
                else if (tag == 0x8298 && type == 2) out.copyright = read_ascii(count, voff);
                else if (tag == 0x8769) read_u32_val(type, voff, exif_ifd_off);
            } else {
                if (tag == 0x829A) {
                    double v = 0.0; uint32_t num = 0, den = 0;
                    if (read_rational(type, voff, v, num, den) && v > 0.0) {
                        char buf[32];
                        if (v < 0.995) {
                            const int inv = std::max(1, static_cast<int>(std::llround(1.0 / v)));
                            std::snprintf(buf, sizeof(buf), "1/%d s", inv);
                        } else if (std::fabs(v - std::round(v)) < 0.05) {
                            std::snprintf(buf, sizeof(buf), "%.0f s", std::round(v));
                        } else {
                            std::snprintf(buf, sizeof(buf), "%.1f s", v);
                        }
                        out.exposure_time = buf;
                    }
                } else if (tag == 0x829D) {
                    double v = 0.0; uint32_t num = 0, den = 0;
                    if (read_rational(type, voff, v, num, den) && v > 0.0) {
                        char buf[32];
                        if (std::fabs(v - std::round(v)) < 0.05 && v >= 8.0) {
                            std::snprintf(buf, sizeof(buf), "f/%.0f", std::round(v));
                        } else {
                            std::snprintf(buf, sizeof(buf), "f/%.1f", v);
                        }
                        out.aperture = buf;
                    }
                } else if ((tag == 0x8827 || tag == 0x8832) && out.iso.empty()) {
                    uint32_t v = 0;
                    if (read_u32_val(type, voff, v) && v > 0) {
                        char buf[32];
                        std::snprintf(buf, sizeof(buf), "ISO %u", v);
                        out.iso = buf;
                    }
                } else if (tag == 0x9003 && type == 2) {
                    out.date_taken = fmt_exif_date(read_ascii(count, voff));
                } else if (tag == 0x9004 && type == 2 && out.date_taken.empty()) {
                    out.date_taken = fmt_exif_date(read_ascii(count, voff));
                } else if (tag == 0x9204) {
                    double v = 0.0;
                    if (read_srational(type, voff, v)) {
                        char buf[32];
                        if (std::fabs(v) < 0.05) {
                            std::snprintf(buf, sizeof(buf), "0 EV");
                        } else {
                            std::snprintf(buf, sizeof(buf), "%+.1f EV", v);
                        }
                        out.exposure_bias = buf;
                    }
                } else if (tag == 0x9207) {
                    uint32_t v = 0;
                    if (read_u32_val(type, voff, v)) {
                        switch (v) {
                        case 1: out.metering = "Average"; break;
                        case 2: out.metering = "Center-weighted"; break;
                        case 3: out.metering = "Spot"; break;
                        case 4: out.metering = "Multi-spot"; break;
                        case 5: out.metering = "Pattern"; break;
                        case 6: out.metering = "Partial"; break;
                        default: break;
                        }
                    }
                } else if (tag == 0x9209) {
                    uint32_t v = 0;
                    if (read_u32_val(type, voff, v)) {
                        if (v & 0x20u) {
                            out.flash = "No flash function";
                        } else {
                            std::string s = (v & 1u) ? "Fired" : "Did not fire";
                            const uint32_t mode = (v >> 3) & 3u;
                            if (mode == 1) s += ", compulsory";
                            else if (mode == 2) s += ", suppressed";
                            else if (mode == 3) s += ", auto";
                            const uint32_t ret = (v >> 1) & 3u;
                            if (ret == 2) s += ", no return";
                            else if (ret == 3) s += ", strobe return";
                            if (v & 0x40u) s += ", red-eye";
                            out.flash = std::move(s);
                        }
                    }
                } else if (tag == 0x920A) {
                    double v = 0.0; uint32_t num = 0, den = 0;
                    if (read_rational(type, voff, v, num, den) && v > 0.0) {
                        focal_mm = v;
                    }
                } else if (tag == 0xA403) {
                    uint32_t v = 0;
                    if (read_u32_val(type, voff, v)) {
                        if (v == 0) out.white_balance = "Auto";
                        else if (v == 1) out.white_balance = "Manual";
                    }
                } else if (tag == 0xA405) {
                    uint32_t v = 0;
                    if (read_u32_val(type, voff, v) && v > 0) focal_35 = v;
                } else if (tag == 0xA434 && type == 2) {
                    out.lens = read_ascii(count, voff);
                }
            }
        }
    };

    const uint32_t ifd0_off = r32(4);
    parse_ifd(ifd0_off, false);
    if (exif_ifd_off != 0) {
        parse_ifd(exif_ifd_off, true);
    }

    if (res_unit == 2 || res_unit == 3) {
        const double scale = (res_unit == 3) ? 2.54 : 1.0;
        if (x_res > 0.0) dpi_x = std::max(1, static_cast<int>(std::llround(x_res * scale)));
        if (y_res > 0.0) dpi_y = std::max(1, static_cast<int>(std::llround(y_res * scale)));
    }

    if (!model.empty()) {
        std::string make_first = make;
        const size_t sp = make_first.find(' ');
        if (sp != std::string::npos) make_first.resize(sp);
        const bool model_has_make = !make.empty() &&
            (starts_with_icase(model, make) ||
             (make_first.size() >= 3 && starts_with_icase(model, make_first)));
        out.camera = (!make.empty() && !model_has_make) ? (make + " " + model) : model;
    } else if (!make.empty()) {
        out.camera = make;
    }
    if (out.date_taken.empty() && !date_fallback.empty()) {
        out.date_taken = date_fallback;
    }
    if (focal_mm > 0.0) {
        char buf[32];
        const bool is_int = std::fabs(focal_mm - std::round(focal_mm)) < 0.05;
        if (is_int) std::snprintf(buf, sizeof(buf), "%.0f mm", std::round(focal_mm));
        else std::snprintf(buf, sizeof(buf), "%.1f mm", focal_mm);
        out.focal_length = buf;
    }
    if (focal_35 > 0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%u mm", focal_35);
        out.focal_length_35mm = buf;
    }
}

void extract_exif_from_bytes(const uint8_t* data, size_t len, ExifData& out, int& dpi_x, int& dpi_y) {
    if (!data || len < 12) return;

    // Direct TIFF (II*\0 or MM\0*)
    if ((data[0] == 'I' && data[1] == 'I' && data[2] == 42 && data[3] == 0) ||
        (data[0] == 'M' && data[1] == 'M' && data[2] == 0 && data[3] == 42)) {
        parse_tiff_exif(data, len, out, dpi_x, dpi_y);
        return;
    }

    // JPEG: scan APP0 (JFIF DPI) and APP1 (Exif\0\0) markers before SOS
    if (data[0] == 0xFF && data[1] == 0xD8) {
        int jfif_dx = 0, jfif_dy = 0;
        bool parsed_exif = false;
        size_t pos = 2;
        while (pos + 4 <= len) {
            while (pos < len && data[pos] == 0xFF) ++pos;
            if (pos >= len) break;
            const uint8_t marker = data[pos++];
            if (marker == 0xDA || marker == 0xD9) break; // SOS / EOI
            if (marker >= 0xD0 && marker <= 0xD7) continue;
            if (pos + 2 > len) break;
            const uint16_t seg_len = static_cast<uint16_t>((data[pos] << 8) | data[pos + 1]);
            if (seg_len < 2 || pos + seg_len > len) break;
            if (marker == 0xE0 && seg_len >= 16 && std::memcmp(data + pos + 2, "JFIF\0", 5) == 0) {
                const uint8_t units = data[pos + 9];
                const uint16_t xd = static_cast<uint16_t>((data[pos + 10] << 8) | data[pos + 11]);
                const uint16_t yd = static_cast<uint16_t>((data[pos + 12] << 8) | data[pos + 13]);
                if ((units == 1 || units == 2) && xd > 0 && yd > 0) {
                    const double scale = (units == 2) ? 2.54 : 1.0;
                    jfif_dx = std::max(1, static_cast<int>(std::llround(xd * scale)));
                    jfif_dy = std::max(1, static_cast<int>(std::llround(yd * scale)));
                }
            } else if (!parsed_exif && marker == 0xE1 && seg_len > 8 && std::memcmp(data + pos + 2, "Exif\0\0", 6) == 0) {
                parse_tiff_exif(data + pos + 8, seg_len - 8, out, dpi_x, dpi_y);
                parsed_exif = true;
            }
            pos += seg_len;
        }
        if (dpi_x == 0 && jfif_dx > 0) { dpi_x = jfif_dx; dpi_y = jfif_dy; }
        return;
    }

    // PNG: scan chunks for pHYs (DPI) and eXIf
    static constexpr uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(data, kPngSig, 8) == 0) {
        int phys_dx = 0, phys_dy = 0;
        bool parsed_exif = false;
        size_t pos = 8;
        while (pos + 12 <= len) {
            const uint32_t clen = (static_cast<uint32_t>(data[pos]) << 24) |
                                  (static_cast<uint32_t>(data[pos + 1]) << 16) |
                                  (static_cast<uint32_t>(data[pos + 2]) << 8) |
                                  static_cast<uint32_t>(data[pos + 3]);
            const uint8_t* ctype = data + pos + 4;
            if (pos + 12ULL + clen > len) break;
            if (std::memcmp(ctype, "pHYs", 4) == 0 && clen == 9) {
                const uint8_t* p = data + pos + 8;
                const uint32_t px = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                                    (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
                const uint32_t py = (static_cast<uint32_t>(p[4]) << 24) | (static_cast<uint32_t>(p[5]) << 16) |
                                    (static_cast<uint32_t>(p[6]) << 8) | static_cast<uint32_t>(p[7]);
                if (p[8] == 1 && px > 0 && py > 0) {
                    phys_dx = std::max(1, static_cast<int>(std::llround(px * 0.0254)));
                    phys_dy = std::max(1, static_cast<int>(std::llround(py * 0.0254)));
                }
            } else if (!parsed_exif && std::memcmp(ctype, "eXIf", 4) == 0 && clen >= 8) {
                const uint8_t* p = data + pos + 8;
                size_t plen = clen;
                if (plen > 6 && std::memcmp(p, "Exif\0\0", 6) == 0) { p += 6; plen -= 6; }
                parse_tiff_exif(p, plen, out, dpi_x, dpi_y);
                parsed_exif = true;
            }
            if (std::memcmp(ctype, "IEND", 4) == 0) break;
            pos += 12ULL + clen;
        }
        if (dpi_x == 0 && phys_dx > 0) { dpi_x = phys_dx; dpi_y = phys_dy; }
        return;
    }

    // WebP: RIFF....WEBP -> EXIF chunk
    if (std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) {
        size_t pos = 12;
        while (pos + 8 <= len) {
            const uint8_t* ctype = data + pos;
            const uint32_t clen = static_cast<uint32_t>(data[pos + 4]) |
                                  (static_cast<uint32_t>(data[pos + 5]) << 8) |
                                  (static_cast<uint32_t>(data[pos + 6]) << 16) |
                                  (static_cast<uint32_t>(data[pos + 7]) << 24);
            if (pos + 8ULL + clen > len) break;
            if (std::memcmp(ctype, "EXIF", 4) == 0 && clen >= 8) {
                const uint8_t* p = data + pos + 8;
                size_t plen = clen;
                if (plen > 6 && std::memcmp(p, "Exif\0\0", 6) == 0) { p += 6; plen -= 6; }
                parse_tiff_exif(p, plen, out, dpi_x, dpi_y);
                return;
            }
            pos += 8ULL + clen + (clen & 1u);
        }
        return;
    }

    // ISO BMFF (AVIF / HEIC / HEIF): scan header/metadata for Exif\0\0 + TIFF header
    if (len >= 16 && std::memcmp(data + 4, "ftyp", 4) == 0) {
        const size_t scan_limit = std::min(len, static_cast<size_t>(512 * 1024));
        for (size_t i = 12; i + 14 <= scan_limit; ++i) {
            if (data[i] == 'E' && data[i + 1] == 'x' && data[i + 2] == 'i' && data[i + 3] == 'f' &&
                data[i + 4] == 0 && data[i + 5] == 0) {
                const uint8_t* t = data + i + 6;
                if ((t[0] == 'I' && t[1] == 'I' && t[2] == 42 && t[3] == 0) ||
                    (t[0] == 'M' && t[1] == 'M' && t[2] == 0 && t[3] == 42)) {
                    parse_tiff_exif(t, len - (i + 6), out, dpi_x, dpi_y);
                    return;
                }
            }
        }
    }
}

void extract_exif_from_file(const std::filesystem::path& path, ExifData& out, int& dpi_x, int& dpi_y) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return;
    std::vector<uint8_t> buf(256 * 1024);
    f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    const size_t got = static_cast<size_t>(f.gcount());
    if (got >= 12) {
        extract_exif_from_bytes(buf.data(), got, out, dpi_x, dpi_y);
    }
}

} // namespace

bool is_supported_image_extension(std::wstring_view ext) {
    const std::wstring lower = to_lower_w(ext);
    return lower == L".exr" || lower == L".tx" || lower == L".dds" || lower == L".avif" ||
           lower == L".jxl" || lower == L".heic" || lower == L".heif" || lower == L".svg" ||
           lower == L".png" || lower == L".apng" || lower == L".jpg" || lower == L".jpeg" ||
           lower == L".jfif" || lower == L".webp" || lower == L".tga" ||
           lower == L".tif" || lower == L".tiff" || lower == L".bmp" ||
           lower == L".gif" || lower == L".hdr" || lower == L".psd" ||
           lower == L".ppm" || lower == L".pgm" || lower == L".pnm";
}

bool is_supported_image_path(const std::filesystem::path& path) {
    return is_supported_image_extension(path.extension().wstring()) || is_re_tex_path(path);
}

LoadResult load_image_file(const std::filesystem::path& path, int max_dim) {
    LoadResult res;
    std::error_code ec;
    const auto file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        res.error = "File not found";
        return res;
    }

    const std::wstring ext = to_lower_w(path.extension().wstring());

#ifdef VIEWEXER_HAS_IMAGE_PNG
    // Stream all PNG / APNG files through image-rs/image-png (with row-by-row downscaling when max_dim > 0).
    if (ext == L".png" || ext == L".apng") {
        res = load_png_rs(path, file_size, max_dim);
        if (res.image) {
            int ex_dx = 0, ex_dy = 0;
            extract_exif_from_file(path, res.image->exif, ex_dx, ex_dy);
            if (res.image->dpi_x == 0 && ex_dx > 0) {
                res.image->dpi_x = ex_dx;
                res.image->dpi_y = ex_dy;
            }
            return res;
        }
    }
#endif

    // Windows Photos-style streaming viewport-scaled decode for everyday JPEG stills (and PNG fallback):
    // avoids allocating full file buffers and 33+ MB 4K pixel buffers until zoomed in.
    if (max_dim > 0 && (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".jfif")) {
        const char* label = (ext == L".png") ? "PNG" : "JPEG";
        res = load_wic_scaled_file(path, file_size, max_dim, label);
        if (res.image) {
            extract_exif_from_file(path, res.image->exif, res.image->dpi_x, res.image->dpi_y);
            return res;
        }
    }

    if (ext == L".exr") {
        return load_exr(path, file_size);
    }
    if (ext == L".tx") {
        // Arnold/OIIO .tx files are tiled MIP-mapped OpenEXR or TIFF containers.
        uint8_t magic[4]{};
        std::ifstream mf(path, std::ios::binary);
        if (mf.read(reinterpret_cast<char*>(magic), 4)) {
            if (magic[0] == 0x76 && magic[1] == 0x2F && magic[2] == 0x31 && magic[3] == 0x01) {
                return load_exr(path, file_size);
            }
        }
        return load_tiff(path, file_size);
    }
    if (ext == L".dds") {
        return load_dds(path, file_size);
    }
    if (is_re_tex_path(path)) {
        return load_re_tex(path, file_size);
    }
    if (ext == L".heic" || ext == L".heif") {
        res = load_wic(path, file_size, "HEIC");
        if (res.image) extract_exif_from_file(path, res.image->exif, res.image->dpi_x, res.image->dpi_y);
        return res;
    }
    if (ext == L".tif" || ext == L".tiff") {
        res = load_tiff(path, file_size);
        if (res.image) extract_exif_from_file(path, res.image->exif, res.image->dpi_x, res.image->dpi_y);
        return res;
    }

    std::vector<uint8_t> bytes;
    if (!read_all_bytes(path, bytes, res.error)) {
        return res;
    }

    if (ext == L".avif") {
        res = load_avif(path, bytes);
        if (res.image) extract_exif_from_bytes(bytes.data(), bytes.size(), res.image->exif, res.image->dpi_x, res.image->dpi_y);
        return res;
    }
    if (ext == L".jxl") {
        return load_jxl(path, bytes);
    }
    if (ext == L".webp") {
        res = load_webp(path, bytes);
        if (res.image) extract_exif_from_bytes(bytes.data(), bytes.size(), res.image->exif, res.image->dpi_x, res.image->dpi_y);
        return res;
    }
    if (ext == L".gif") {
        return load_gif(path, bytes);
    }
    if (ext == L".svg") {
        return load_svg(path, bytes);
    }
    if (ext == L".jpg" || ext == L".jpeg" || ext == L".jfif") {
        res = load_jpeg_turbo(path, bytes);
        if (res.image) {
            extract_exif_from_bytes(bytes.data(), bytes.size(), res.image->exif, res.image->dpi_x, res.image->dpi_y);
            return res;
        }
        // Fallback to stb_image for CMYK / exotic JPEGs.
    }
    if (ext == L".png") {
        res = load_png_wuffs(path, bytes);
        if (!res.image) {
            res = load_wic_memory(path, bytes, "PNG");
        }
        if (res.image) {
            extract_exif_from_bytes(bytes.data(), bytes.size(), res.image->exif, res.image->dpi_x, res.image->dpi_y);
            return res;
        }
        // Fallback to stb_image if both fail.
    }

    if (ext == L".hdr" || stbi_is_hdr_from_memory(bytes.data(), static_cast<int>(bytes.size()))) {
        int w = 0, h = 0, ch = 0;
        float* pixels = stbi_loadf_from_memory(
            bytes.data(), static_cast<int>(bytes.size()), &w, &h, &ch, 4);
        if (!pixels) {
            res.error = stbi_failure_reason() ? stbi_failure_reason() : "HDR decode failed";
            return res;
        }
        ImageData img;
        img.path = path;
        img.width = w;
        img.height = h;
        img.source_channels = ch;
        img.bit_depth = 32;
        img.is_float = true;
        img.is_hdr = true;
        img.has_alpha = (ch == 4);
        img.file_size = bytes.size();
        img.format_name = "HDR 32F";

        ImageLayer layer;
        layer.name = "RGBA";
        layer.has_alpha = (ch == 4);
        layer.float_rgba.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        stbi_image_free(pixels);
        img.layers.push_back(std::move(layer));

        res.image = std::move(img);
        return res;
    }

    int w = 0, h = 0, ch = 0;
    uint8_t* pixels = stbi_load_from_memory(
        bytes.data(), static_cast<int>(bytes.size()), &w, &h, &ch, 4);
    if (!pixels) {
        res.error = stbi_failure_reason() ? stbi_failure_reason() : "Image decode failed";
        return res;
    }

    ImageData img;
    img.path = path;
    img.width = w;
    img.height = h;
    img.source_channels = ch;
    img.bit_depth = 8;
    img.is_float = false;
    img.is_hdr = false;
    img.has_alpha = (ch == 2 || ch == 4);
    img.file_size = bytes.size();
    img.format_name = format_label_from_ext(ext);
    img.u8_rgba.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(pixels);
    extract_exif_from_bytes(bytes.data(), bytes.size(), img.exif, img.dpi_x, img.dpi_y);

    res.image = std::move(img);
    return res;
}

std::optional<ImageData> load_cached_shell_thumbnail(const std::filesystem::path& path, int max_dim) {
    Microsoft::WRL::ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory))) || !factory) {
        return std::nullopt;
    }

    SIZE sz{max_dim, max_dim};
    HBITMAP hbmp = nullptr;
    // SIIGBF_INCACHEONLY guarantees ZERO disk writes and instant (<2 ms) lookup;
    // SIIGBF_BIGGERSIZEOK lets Windows return its sharpest cached bucket (e.g. 1024px) instead of 256px.
    const HRESULT hr = factory->GetImage(sz, SIIGBF_INCACHEONLY | SIIGBF_BIGGERSIZEOK, &hbmp);
    if (FAILED(hr) || !hbmp) {
        return std::nullopt;
    }

    BITMAP bm{};
    if (!GetObjectW(hbmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        DeleteObject(hbmp);
        return std::nullopt;
    }

    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    ImageData img;
    img.path = path;
    img.width = w;
    img.height = h;
    img.source_channels = 4;
    img.bit_depth = 8;
    img.has_alpha = false;
    img.format_name = "Preview";
    img.u8_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);

    HDC hdc = GetDC(nullptr);
    const int got = GetDIBits(hdc, hbmp, 0, static_cast<UINT>(h), img.u8_rgba.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);
    DeleteObject(hbmp);

    if (got == 0) {
        return std::nullopt;
    }

    // Convert BGRA -> RGBA and force opaque alpha for crisp preview.
    for (size_t i = 0; i < img.u8_rgba.size(); i += 4) {
        std::swap(img.u8_rgba[i], img.u8_rgba[i + 2]);
        img.u8_rgba[i + 3] = 255;
    }
    return img;
}

} // namespace viewexer
