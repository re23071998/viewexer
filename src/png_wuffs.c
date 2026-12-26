#include "png_wuffs.h"

#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif

#define WUFFS_IMPLEMENTATION
#define WUFFS_CONFIG__STATIC_FUNCTIONS
#define WUFFS_CONFIG__MODULES
#define WUFFS_CONFIG__MODULE__BASE
#define WUFFS_CONFIG__MODULE__ADLER32
#define WUFFS_CONFIG__MODULE__CRC32
#define WUFFS_CONFIG__MODULE__DEFLATE
#define WUFFS_CONFIG__MODULE__ZLIB
#define WUFFS_CONFIG__MODULE__PNG
#include "wuffs-v0.4.c"

#ifdef _MSC_VER
#pragma warning(pop)
#endif

bool decode_png_wuffs(const uint8_t* data,
                      size_t len,
                      WuffsAllocFn alloc_fn,
                      void* alloc_user,
                      int* out_w,
                      int* out_h,
                      int* out_bit_depth,
                      int* out_channels,
                      bool* out_has_alpha) {
    if (!data || len < 26 || !alloc_fn) return false;

    // Extract native bit depth & color type from PNG IHDR chunk (offset 24..25) for accurate metadata.
    int bit_depth = 8;
    int channels = 4;
    bool has_alpha = true;
    if (memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0 && memcmp(data + 12, "IHDR", 4) == 0) {
        bit_depth = data[24];
        const uint8_t ct = data[25];
        switch (ct) {
        case 0: channels = 1; has_alpha = false; break; // Grayscale
        case 2: channels = 3; has_alpha = false; break; // Truecolor
        case 3: channels = 3; has_alpha = true;  break; // Indexed (may have tRNS)
        case 4: channels = 2; has_alpha = true;  break; // Grayscale + Alpha
        case 6: channels = 4; has_alpha = true;  break; // Truecolor + Alpha
        default: break;
        }
    }

    wuffs_png__decoder* dec = (wuffs_png__decoder*)malloc(sizeof__wuffs_png__decoder());
    if (!dec) return false;

    wuffs_base__status st = wuffs_png__decoder__initialize(
        dec, sizeof__wuffs_png__decoder(), WUFFS_VERSION,
        WUFFS_INITIALIZE__LEAVE_INTERNAL_BUFFERS_UNINITIALIZED);
    if (!wuffs_base__status__is_ok(&st)) {
        free(dec);
        return false;
    }

    // Skip CRC/Adler32 checks for faster display decoding.
    wuffs_png__decoder__set_quirk(dec, WUFFS_BASE__QUIRK_IGNORE_CHECKSUM, 1);

    wuffs_base__io_buffer src = wuffs_base__ptr_u8__reader((uint8_t*)data, len, true);
    wuffs_base__image_config ic = wuffs_base__null_image_config();
    st = wuffs_png__decoder__decode_image_config(dec, &ic, &src);
    if (!wuffs_base__status__is_ok(&st)) {
        free(dec);
        return false;
    }

    const uint32_t w = wuffs_base__pixel_config__width(&ic.pixcfg);
    const uint32_t h = wuffs_base__pixel_config__height(&ic.pixcfg);
    if (w == 0 || h == 0 || w > 32768 || h > 32768) {
        free(dec);
        return false;
    }

    wuffs_base__pixel_config__set(&ic.pixcfg, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                  WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, w, h);

    const size_t pix_bytes = (size_t)w * (size_t)h * 4;
    uint8_t* pixels = alloc_fn(alloc_user, pix_bytes);
    if (!pixels) {
        free(dec);
        return false;
    }

    wuffs_base__pixel_buffer pb = wuffs_base__null_pixel_buffer();
    st = wuffs_base__pixel_buffer__set_from_slice(
        &pb, &ic.pixcfg, wuffs_base__make_slice_u8(pixels, pix_bytes));
    if (!wuffs_base__status__is_ok(&st)) {
        free(dec);
        return false;
    }

    const wuffs_base__range_ii_u64 work_range = wuffs_png__decoder__workbuf_len(dec);
    // Use min_incl (only ~2 scanlines for non-interlaced PNGs) instead of max_incl (full image),
    // avoiding 50-200 MB transient scratch spikes on 4K/8K 16-bit PNGs.
    const size_t work_len = (size_t)work_range.min_incl;
    uint8_t* workbuf = work_len > 0 ? (uint8_t*)malloc(work_len) : NULL;
    if (work_len > 0 && !workbuf) {
        free(dec);
        return false;
    }

    st = wuffs_png__decoder__decode_frame(
        dec, &pb, &src, WUFFS_BASE__PIXEL_BLEND__SRC,
        wuffs_base__make_slice_u8(workbuf, work_len), NULL);

    free(workbuf);
    free(dec);

    if (!wuffs_base__status__is_ok(&st)) {
        return false;
    }

    if (out_w) *out_w = (int)w;
    if (out_h) *out_h = (int)h;
    if (out_bit_depth) *out_bit_depth = bit_depth;
    if (out_channels) *out_channels = channels;
    if (out_has_alpha) *out_has_alpha = has_alpha;
    return true;
}
