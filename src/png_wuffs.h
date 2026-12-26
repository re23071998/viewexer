#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t* (*WuffsAllocFn)(void* user, size_t bytes);

// Decodes PNG bytes directly into caller-allocated RGBA8 buffer using Wuffs AVX2.
bool decode_png_wuffs(const uint8_t* data,
                      size_t len,
                      WuffsAllocFn alloc_fn,
                      void* alloc_user,
                      int* out_w,
                      int* out_h,
                      int* out_bit_depth,
                      int* out_channels,
                      bool* out_has_alpha);

#ifdef __cplusplus
}
#endif
