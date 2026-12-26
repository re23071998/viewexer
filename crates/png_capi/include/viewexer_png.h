#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ViewexerPngInfo {
    int32_t width;
    int32_t height;
    int32_t source_width;
    int32_t source_height;
    int32_t is_downscaled;
    int32_t bit_depth;
    int32_t source_channels;
    int32_t has_alpha;
    int32_t dpi_x;
    int32_t dpi_y;
    int32_t frame_count;
} ViewexerPngInfo;

// Allocates a buffer of `byte_len` bytes for frame `frame_index` (delay in ms) and returns it.
// Returning NULL aborts decoding.
typedef uint8_t* (*ViewexerPngFrameAllocFn)(void* user, uint32_t frame_index, int32_t delay_ms, size_t byte_len);

// Streams and decodes a PNG or APNG file from a UTF-16 Windows path into RGBA8 frame(s).
// If max_dim > 0 and max(width, height) > max_dim (static PNG), streams row-by-row with
// area-average downscaling directly into a viewport-sized buffer without allocating full-res pixels.
// Returns 1 on success, 0 on failure.
int32_t viewexer_png_decode_file_w(
    const uint16_t* path_utf16,
    size_t path_len,
    int32_t max_dim,
    ViewexerPngFrameAllocFn alloc_fn,
    void* alloc_user,
    ViewexerPngInfo* out_info);

#ifdef __cplusplus
}
#endif
