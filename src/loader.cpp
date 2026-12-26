#include "loader.h"

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <tiffio.h>
#include <webp/decode.h>
#include <webp/demux.h>
#include <avif/avif.h>
#include <DirectXTex.h>
#include <jxl/decode.h>
#include <jxl/decode_cxx.h>
#include <jxl/thread_parallel_runner_cxx.h>
#include <nanosvg.h>
#include <nanosvgrast.h>
#include <wincodec.h>
#include <wrl/client.h>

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

LoadResult load_wic(const std::filesystem::path& path, uint64_t file_size, const char* fmt_label) {
    LoadResult res;
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool did_co_init = SUCCEEDED(co_hr);

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        if (did_co_init) CoUninitialize();
        res.error = "WIC factory unavailable";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr)) {
        if (did_co_init) CoUninitialize();
        res.error = "HEIC/WIC codec not installed or unreadable";
        return res;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        if (did_co_init) CoUninitialize();
        res.error = "WIC frame convert failed";
        return res;
    }

    UINT w = 0, h = 0;
    converter->GetSize(&w, &h);
    if (w == 0 || h == 0) {
        if (did_co_init) CoUninitialize();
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
    if (did_co_init) CoUninitialize();
    if (FAILED(hr)) {
        res.error = "WIC CopyPixels failed";
        return res;
    }
    res.image = std::move(img);
    return res;
}

LoadResult load_svg(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    LoadResult res;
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

} // namespace

bool is_supported_image_extension(std::wstring_view ext) {
    const std::wstring lower = to_lower_w(ext);
    return lower == L".exr" || lower == L".tx" || lower == L".dds" || lower == L".avif" ||
           lower == L".jxl" || lower == L".heic" || lower == L".heif" || lower == L".svg" ||
           lower == L".png" || lower == L".jpg" || lower == L".jpeg" ||
           lower == L".jfif" || lower == L".webp" || lower == L".tga" ||
           lower == L".tif" || lower == L".tiff" || lower == L".bmp" ||
           lower == L".gif" || lower == L".hdr" || lower == L".psd" ||
           lower == L".ppm" || lower == L".pgm" || lower == L".pnm";
}

LoadResult load_image_file(const std::filesystem::path& path) {
    LoadResult res;
    std::error_code ec;
    const auto file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        res.error = "File not found";
        return res;
    }

    const std::wstring ext = to_lower_w(path.extension().wstring());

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
    if (ext == L".heic" || ext == L".heif") {
        return load_wic(path, file_size, "HEIC");
    }
    if (ext == L".tif" || ext == L".tiff") {
        return load_tiff(path, file_size);
    }

    std::vector<uint8_t> bytes;
    if (!read_all_bytes(path, bytes, res.error)) {
        return res;
    }

    if (ext == L".avif") {
        return load_avif(path, bytes);
    }
    if (ext == L".jxl") {
        return load_jxl(path, bytes);
    }
    if (ext == L".webp") {
        return load_webp(path, bytes);
    }
    if (ext == L".gif") {
        return load_gif(path, bytes);
    }
    if (ext == L".svg") {
        return load_svg(path, bytes);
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

    res.image = std::move(img);
    return res;
}

} // namespace viewexer
