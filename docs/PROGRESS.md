# viewexer — Implementation Progress

## Status Overview

| Milestone | Status | Summary |
|---|---|---|
| **M1 — Core DX11 Viewer + mpv/BUI Shell** | Done | Borderless Win32+DX11 viewer, BUI OSC + mpv hover buttons, standard decoders, folder nav |
| **M2 — EXR & Texture Inspector** | Done | Multithreaded OpenEXR 16F/32F multi-layer loader, native `RGBA16F` GPU path, cursor linear/display pixel inspector, `I` stats HUD |
| **M3 — OpenColorIO GPU Pipeline** | Done | Auto-detected Maya 2026 OCIO config (`Maya_2022_update1_default`), filename/header auto-routing, HLSL DX11 + `D3DReflect` LUT binding & shader cache |
| **M4 — Speed & Polish (Engine)** | Done | Bounded 512 MiB async `idx ± 1` preloader, 8K EXR ~312 ms multithreaded decode |
| **UI Refinement** | In Progress | Floating Info/Histogram/OCIO panels, hover HUD, pure-black canvas, top-bar drag, and window state persistence |

---

## Completed Engine & Viewer Checklist

### Milestone 1 — Core DX11 Shell
- [x] Architecture & plan documented ([PLAN.md](PLAN.md))
- [x] CMake + `CMakePresets.json` + `vcpkg.json` (`stb`, `tiff`, `libwebp`, `openexr`, `opencolorio`)
- [x] Lean `BUI` (`bui::kit`) subproject integrated (`third_party/bui`)
- [x] Borderless Win32 window (`WM_NCHITTEST` resize/drag, `autofit-larger=90%x90%`, drag-and-drop)
- [x] Direct3D 11 renderer (`R8G8B8A8_UNORM`, `R16G16B16A16_FLOAT`, `R32G32B32A32_FLOAT`, mipmaps, auto-nearest at ≥400%, exposure/channel/checkerboard/dither HLSL)

### Milestone 2 — OpenEXR & Texture Inspection
- [x] OpenEXR 3.5.5 multi-part & multi-layer loader (`Imf::MultiPartInputFile`, Unicode `IStream`, multithreaded via `Imf::setGlobalThreadCount`)
- [x] Native 16-bit half-float (`RGBA16F` / `DXGI_FORMAT_R16G16B16A16_FLOAT`) storage & GPU upload (50% RAM/VRAM savings on 8K 16F EXRs)
- [x] Layer switching (`Tab` / `PgUp` / `PgDn`) and automatic data-layer detection (`normal`, `depth`, `roughness`, `cryptomatte`, `disp`, `utility`, etc.)
- [x] `I` stats overlay + cursor raw linear & OCIO display pixel inspector

### Milestone 3 — OpenColorIO GPU Pipeline
- [x] OpenColorIO 2.6.0 integration (`ColorManager`)
- [x] Config priority: `$OCIO` env var → installed Autodesk Maya OCIO config (`Maya2022-default/config.ocio`) → built-in ACES CG fallback
- [x] Smart color-space auto-routing from VFX filename tokens (`_lin_srgb`, `_acescg`, `_raw`, `disp`, `normal`, `utility`, etc.) & EXR chromaticity headers
- [x] Dynamic `GPU_LANGUAGE_HLSL_DX11` shader generation + `D3DReflect` 1D/2D/3D LUT texture binding + pipeline caching
- [x] Hotkeys: `O` (toggle OCIO), `Shift+O` (cycle input space), `V` / `Shift+V` (cycle view)

### Milestone 4 — Async Preloader
- [x] `ImagePreloader`: background worker thread prefetching `idx ± 1` with 512 MiB LRU/keep-set RAM cap

---

## Benchmarks & Verification Log

### 2026-12-25
- Built `openexr@3.5.5` and `opencolorio@2.6.0` via `vcpkg` manifest mode and compiled `viewexer.exe` + `viewexer_engine_test.exe` with zero warnings.
- Verified auto-detection of Maya 2026 OCIO config (`C:\Program Files\Autodesk\Maya2026\resources\OCIO-configs\Maya2022-default\config.ocio` → `Maya_2022_update1_default`, default `sRGB` / `ACES 1.0 SDR-video`).
- Benchmarked read-only on real 8K TexturingXYZ VFace EXRs (`D:\3D\textures\human\face\texturingxyz_vface_31\01_head\maps\8k`):
  - `XYZ_albedo_lin_srgb.1001.exr` (8192×8192 EXR 16F/PIZ, 138 MB): **312.4 ms**, **512 MiB** RAM, auto-routed to `scene-linear Rec.709-sRGB` → `sRGB / ACES 1.0 SDR-video`, OCIO HLSL compiled cleanly.
  - `XYZ_dispCalibrated_mid0_raw.1001.exr` (8192×8192 EXR 16F/PIZ, 132 MB): **320.2 ms**, **512 MiB** RAM, auto-routed to `Raw`.
  - `XYZ_utility_lin_srgb.1001.exr` (4096×4096 EXR 16F/PIZ, 48 MB): **87.8 ms**, **128 MiB** RAM, auto-routed to `Raw`.
- Smoke-tested `viewexer.exe` launching and closing cleanly on the 8K `XYZ_albedo_lin_srgb.1001.exr`.
- Stress-tested read-only on 16K TexturingXYZ VFace EXRs (`D:\3D\textures\human\face\texturingxyz_vface_31\01_head\maps`) and added two major 16K optimizations:
  - Native 1-channel `R32_FLOAT` / `R16_FLOAT` storage & DX11 upload (cutting 16K 1-ch 32F displacement from 4,096 MiB / 2.1s → **1,024 MiB / 900 ms**).
  - Automatic `RGBA16F` GPU upload fallback when 16K `RGBA32F` exceeds DX11's 2 GiB single-resource limit (keeping full `float32` in CPU RAM for exact pixel inspection).
  - `XYZ_albedo_lin_srgb.1001.exr` (16384×16384 EXR 16F/PIZ, 462 MB): **1.09 s**, 2,048 MiB RAM/VRAM, auto-routed to `scene-linear Rec.709-sRGB`.
  - `XYZ_dispCalibrated_mid0_raw.1001.exr` (16384×16384 EXR 32F/PIZ 1-ch, 914 MB): **900 ms**, 1,024 MiB RAM/VRAM (`R32_FLOAT`), auto-routed to `Raw`.
  - `XYZ_dispMultiChannel_mid50_lin_srgb.1001.exr` (16384×16384 EXR 32F/PIZ 3-ch, 1.84 GB): **2.69 s**, 4,096 MiB CPU RAM / 2,048 MiB GPU (`RGBA16F`), GUI smoke-tested cleanly.
  - `XYZ_utility_lin_srgb.1001.exr` (8192×8192 EXR 16F/PIZ, 176 MB): **306 ms**, 512 MiB RAM/VRAM, auto-routed to `Raw`.
- Added lazy `ColorManager` initialization (`App::ensure_color_manager()`) and MSVC `/DELAYLOAD` for `OpenColorIO_2_6.dll`, `OpenEXR-3_5.dll`, `Iex-3_5.dll`, `tiff.dll`, and `libwebp.dll`; verified zero heavy codec/OCIO DLLs are loaded while idle or viewing standard PNG/JPG images.
- Fixed Windows Unicode filename crash (em-dash `—`, fullwidth `｜`, etc.) by replacing `std::filesystem::path::string()` with a UTF-8 `path_to_utf8()` helper across `app`, `loader`, and `color_manager`.
- Tightened `ImagePreloader` to immediately evict entries outside `[prev, current, next]` and capped cache at 256 MiB (Prada folder RAM dropped from ~500 MB → ~158 MB Working Set).
- Added new format decoders (all delay-loaded where DLL-backed):
  - **`.tx`** (Arnold/OIIO tiled EXR/TIFF container — verified on 8K `.exr.tx`)
  - **`.avif`** (`libavif[dav1d]` — verified on 2400×3000 Prada AVIF in **27.3 ms**)
  - **`.dds`** (`DirectXTex` BC1–BC7 + BC6H/float HDR)
  - **`.jxl`** (`libjxl` 8-bit & 32F HDR)
  - **`.heic` / `.heif`** (Windows WIC codec)
  - **Animated `.webp` & `.gif`** (`WebPAnimDecoder` + `stbi_load_gif_from_memory`, in-place DX11 texture frame updates, `Space` play/pause, `.` / `,` frame stepping)
  - **`.svg`** (vector rasterization via bundled `nanosvg`, crisp ≥1024px scaling for small icons, capped at 4096px)
- Precompiled the 3 base HLSL shaders (`src/shaders/quad_vs.hlsl`, `image_ps.hlsl`, `hud_ps.hlsl`) at build time via Windows SDK `fxc` and added `/DELAYLOAD:d3dcompiler_47.dll` so `d3dcompiler_47.dll` only loads when OpenColorIO compiles a dynamic shader.
- Replaced HUD with a clean mpv-style hover bottom overlay (left: Prev/Next buttons + filename; right: Blender viewport-shading style `RGB|R|G|B|A` segmented switch + space + Fullscreen button) alongside the top-right 40×30 hover window buttons; removed previous BUI OSC widgets, toasts, and stats box.

### 2026-12-26
- **HUD & Bottom Bar Overhaul (`src/hud.h`, `src/hud.cpp`)**:
  - Moved Prev/Next navigation to side-edge hover pills (`36×56`) and added progressive brief metadata (`Format | Bit depth | Dimensions | File size`) beside the clickable filename on the bottom bar.
  - Added **Zoom Fit**, **Actual Size (1:1)**, **Histogram**, and **OCIO** buttons on the right side of the bottom bar; aligned `OCIO` and `[RGB|R|G|B|A]` labels vertically via exact glyph ink-bound centering (`BUI_text_prepare` + `BUI_text_run_mask`).
  - Restored the centered **Open Image** button and `Drop an image here or press Ctrl+O` prompt on the empty window.
- **Image Info Panel, EXIF & DPI (`src/image.h`, `src/loader.cpp`, `src/app.cpp`, `src/hud.cpp`)**:
  - Added scrollable left-side **Image Info** panel (`I` or clicking filename) with `FILE`, `IMAGE`, and `EXIF` sections.
  - Added EXIF `Make`/`Model` deduplication, full EXIF `Flash` (`0x9209`) bitmask decoding, DPI extraction (EXIF/TIFF, JPEG JFIF, PNG `pHYs`), and dedicated **35mm Focal** (`0xA405`) row.
- **Right-Side Histogram & OCIO Panels (`src/hud.h`, `src/hud.cpp`, `src/app.h`, `src/app.cpp`)**:
  - Added cached RGB histogram (`App::get_or_build_histogram()`) in a dedicated bottom-right **Histogram** panel (`H` or bottom-bar icon) with zero inner padding and rounded-corner clipping.
  - Added bottom-right **OCIO** panel (stacking above Histogram when both are open) with `ON`/`OFF` toggle and floating scrollable popup menus for **Input**, **Display**, and **View** that don't resize the panel.
- **Canvas, Controls & Window Persistence (`src/renderer.cpp`, `src/app.cpp`, `src/window.h`, `src/window.cpp`)**:
  - Set canvas clear background to pure black (`#000000`).
  - Restricted window dragging to the top `30 px` strip matching the window button height (`kBtnH`), enabled unrestricted image panning at any zoom level, and mapped canvas double-click to toggle between **Actual Size (1:1)** and **Fit** (top-strip double-click toggles maximize).
  - Added Registry-backed window size, position, and maximized-state persistence (`HKCU\Software\viewexer`) with monitor work-area clamping, and stopped `autofit_to_image` from overriding saved window geometry.
- **Window Follow Image Size, Native Animations & Tooltips (`src/hud.h`, `src/hud.cpp`, `src/app.h`, `src/app.cpp`, `src/window.h`, `src/window.cpp`)**:
  - Replaced bottom-bar `Zoom Fit` / `Actual Size` buttons with **Fit Window to Image** (one-shot snap to `image × zoom`) and **Window Follow Image Size** toggle (persisted as `FollowImageSize` in `HKCU\Software\viewexer`), positioned right-side beside Fullscreen (`[OCIO] [Histogram] [RGB|R|G|B|A] [Fit Window] [Follow Window] [Fullscreen]`), with `OCIO` text always bold (`BUI_FONT_BOLD`).
  - Added `WM_SIZING` aspect-ratio locking, zoom-coupled window resizing (clamped to `[200 px short edge, monitor work area]`), and height-preserving image switching when **Follow Image Size** is enabled.
  - Expanded borderless window dragging to empty bottom-bar space, the entire window when no image is loaded, and the full canvas when **Follow Image Size** is on and the image fits within the window.
  - Switched borderless window style from `WS_POPUP` to `WS_OVERLAPPEDWINDOW` (`WM_NCCALCSIZE` = 0, `WM_NCACTIVATE` = TRUE, `DWMWA_TRANSITIONS_FORCEDISABLED` = FALSE) with `ReleaseCapture()` + `ShowWindow()` for native Windows open/close/minimize/maximize animations, and added an overlapping double-square **Restore** icon when maximized or fullscreen.
  - Added hover tooltips for every interactive HUD element (clean dark pill, auto-clamped inside window bounds) with a rest-based `≥600 ms` (`max(600, GetDoubleClickTime())`) initial delay, `App::run()` timer wake-up, and post-click suppression until the cursor leaves the control.
  - Updated `draw_centered_text()` to center vertically on cap-height (`"H"`) ink bounds for balanced vertical padding on mixed-case buttons (e.g., `Open Image`) and tooltips.
- **Navigation Bounds, Details Panel Polish & Fileshelf/Explorer Ordering (`CMakeLists.txt`, `src/main.cpp`, `src/app.h`, `src/app.cpp`, `src/folder.h`, `src/folder.cpp`, `src/hud.h`, `src/hud.cpp`)**:
  - Stopped `FolderNavigator` at the start and end of each folder (no wrap-around) and hid the left **Previous** / right **Next** edge pills at folder boundaries.
  - Renamed the **Image Info** panel and tooltips to **Details**, reordered `COLOR & VIEW` rows (`Color` / `Input` & `View` → `Channel` → `Exposure` → `Zoom`), and fixed odd-width pixel parity on the OCIO `ON`/`OFF` toggle pill (`kTogW = 39`) with horizontal ink-bound centering in `draw_centered_text()`.
  - Initialized STA COM in `wWinMain` and switched `App::open_file_dialog()` from legacy `GetOpenFileNameW` to COM `IFileOpenDialog` (`CLSID_FileOpenDialog`) so `fileshelf_dialog.dll` intercepts **Open Image** (`Ctrl+O`) automatically with seamless fallback to Windows' native file dialog.
  - Added standalone **Fileshelf** sort & group awareness in `FolderNavigator`: detects files opened from `fileshelf` (parent process, drag-and-drop foreground window, or `fileshelf_dialog.dll`), reads `%APPDATA%\fileshelf\folder_views.json` (`FE_CONFIG_DIR` / `fileshelf` / `fileshelf-dev`), and mirrors `fileshelf`'s `sort_field`, `sort_order`, `group_by` buckets, `group_order`, and hidden/dotfile filters.
  - Added live **Windows File Explorer** fallback via `IShellWindows` + `IFolderView2::Items(SVGIO_ALLVIEW | SVGIO_FLAG_VIEWORDER)` when files aren't opened from `fileshelf` (falling back to `StrCmpLogicalW` if no matching Explorer tab is open).
- **Rapid Next/Prev Click Fix (`src/app.cpp`)**:
  - Routed `WM_LBUTTONDBLCLK` over HUD controls to `hud_.on_mouse_down()` instead of swallowing it, so rapid clicking on the Previous/Next buttons never drops every second click. Also synced `hud_.set_nav_availability()` on image load failure.
- **Non-Blocking Async Navigation, Fast PNG/JPEG & Zero-Write Cached Preview (`src/preloader.*`, `src/loader.*`, `src/window.*`, `src/app.*`, `src/folder.*`)**:
  - Upgraded `ImagePreloader` to a multi-thread (2–3 worker) async pool with high-priority current-image requests, in-flight deduplication (no duplicate decoding when clicking while prefetch is mid-decode), generation-ID cancellation for rapid skipping, and directional prefetching (`idx + dir`, `idx + 2*dir`, `idx - dir`).
  - Added fast SIMD decoders: **Windows WIC** from memory for `.png` (preserving 16-bit detection & `pHYs`/EXIF metadata, zero extra disk reads) and **`libjpeg-turbo`** (`JCS_EXT_RGBA`, delay-loaded `jpeg62.dll`) for `.jpg`/`.jpeg` (with automatic `stb_image` fallback for exotic/CMYK files).
  - Added instant **zero-write** blurry-first preview on cache misses via `IShellItemImageFactory::GetImage(..., SIIGBF_INCACHEONLY | SIIGBF_THUMBNAILONLY)` so Windows only returns already-cached thumbnails (never generates/writes to disk), swapping seamlessly to full resolution via `WM_APP + 1` as soon as the worker finishes.
- **Wuffs AVX2 PNG Decoder & COM Lifetime Fix (`src/png_wuffs.h`, `src/png_wuffs.c`, `src/loader.cpp`, `CMakeLists.txt`)**:
  - Replaced `libspng` with zero-copy **Wuffs** (`wuffs-v0.4.c` compiled with `/arch:AVX2`, zero extra DLLs) for `.png` (keeping WIC and `stb_image` as fallbacks) and fixed a COM `CoUninitialize` lifetime bug in `load_wic`/`load_wic_memory` using RAII `ComScope`.
  - 8K PNG benchmark (`XYZ_albedo_lin_srgb.1001.png`, 8192×8192, 42.7 MB): `libspng + zlib 1.4` **726.8 ms** → Windows WIC **636.3 ms** → **Wuffs AVX2 551.2 ms**.
  - Eliminated 500 MB transient decode spikes on 4K 16-bit PNGs (`D:\Desktop`): switched Wuffs scratch buffer from `workbuf_len().max_incl` (50 MB/frame) to `min_incl` (<1 MB), changed `ImagePreloader` to a single sequential worker with `[+1, -1]` prefetch, and upgraded zero-write cached previews to `1024px` (`SIIGBF_INCACHEONLY | SIIGBF_BIGGERSIZEOK`). Peak Private WS dropped from **~500 MB → 205 MB** (steady **174 MB**).
- **Folder-Aware Background OCIO Pre-Warming & Zero-Cost Cache Hit (`src/folder.*`, `src/renderer.*`, `src/app.*`)**:
  - `FolderNavigator::has_ocio_files()` detects `.exr`, `.tx`, `.hdr`, `.tif`/`.tiff`, or `.dds` in the active folder.
  - When present, `App::start_ocio_background_warm()` initializes `ColorManager` and pre-compiles common OCIO HLSL DX11 shaders (`ACEScg`, `scene-linear Rec.709-sRGB`, `Raw` → default Display/View) on a background thread via thread-safe `Renderer::precompile_ocio_shader()`.
  - Added `Renderer::activate_cached_ocio_shader(key)` checked first in `App::rebuild_ocio_shader()`, skipping `OCIO::getProcessor()` and `extractGpuShaderInfo()` completely when the shader is already warm/cached.
  - Verified: everyday folders (`Screenshots`) load **neither** `OpenColorIO_2_6.dll` nor `d3dcompiler_47.dll`, while opening a PNG in `8k` warms both automatically in the background with zero UI-thread stall.
  - Skipped 8-bit Shell thumbnail preview for float/OCIO formats (`.exr`, `.tx`, `.hdr`, `.tif`/`.tiff`) so EXR transitions swap atomically with their exact OCIO transform instead of flashing an un-tonemapped 8-bit thumbnail with OCIO OFF first.
- **Viewport-Scaled Streaming WIC Decode & On-Demand Full-Res Upgrade (`src/image.h`, `src/loader.*`, `src/preloader.*`, `src/app.*`)**:
  - Adopted the Windows Photos memory architecture for large everyday `.png` and `.jpg`/`.jpeg` stills: streams directly from file via `IWICImagingFactory::CreateDecoderFromFilename` + `IWICBitmapScaler` (`WICBitmapInterpolationModeFant`) into a viewport-sized `RGBA8` buffer (no full-file `std::vector` read, no full-resolution decode allocation), while preserving true `source_width`/`source_height`, `bit_depth`, DPI, and EXIF metadata (read from the first 256 KB header).
  - Transparently upgrades to the full-resolution decode in the background via `App::maybe_upgrade_full_res()` whenever zooming in or resizing past the decoded dimensions, swapping the GPU texture in-place while preserving zoom and pan.
  - Verified Task Manager `WorkingSetPrivate` benchmarks:
    - `D:\Desktop` (5 × 3840×2160 16-bit PNGs, stepping through all 5 in Fit mode): **68.0–85.7 MB steady / 85.7 MB peak** (down from **173.8 MB steady / 205.4 MB peak** in `e51c0f4`, and well below Windows Photos' **~128 MB**), upgrading smoothly to full 4K on `1` (100% zoom, `117.3 MB`).
    - `8k\XYZ_albedo_lin_srgb.1001.png` (8192×8192 PNG): **63.0 MB steady / 69.2 MB peak** (down from **1.2 GB** originally and **~170 MB** in Windows Photos).
- **Full SVG 1.1/2.0 Rendering via Delay-Loaded `resvg` (`CMakeLists.txt`, `src/loader.cpp`, `.gitignore`)**:
  - Replaced `nanosvg` with `linebender/resvg` C-API (`resvg.dll` v0.51.0, `/DELAYLOAD:resvg.dll`), adding full support for `<clipPath>`, `<mask>`, `<filter>` (`feGaussianBlur`, `feOffset`, `feComponentTransfer`, `feMerge`), gradients with `stop-opacity`, and lazy system font loading for `<text>`/`<tspan>`.
  - Unpremultiplied `resvg_render` output to straight `RGBA8` for clean anti-aliased edges and drop shadows against the checkerboard/solid alpha backdrop.
  - Verified on `D:\Desktop\test.svg` (clipped lens zoom + drop shadows render cleanly) and confirmed `resvg.dll` is **not** loaded when opening non-SVG images.
  - Defaulted transparency backdrop to the solid canvas background (no checkerboard) for all transparent formats (SVG, PNG, WebP, EXR, etc.); press `T` anytime to cycle to MidGray, White, or Checkerboard.
- **Streaming `image-rs/image-png` Decoder for All PNG & APNG Files (`crates/png_capi/`, `CMakeLists.txt`, `src/loader.cpp`, `.gitignore`)**:
  - Added a lean Rust C-ABI crate (`crates/png_capi`, `png v0.18.1` + `fdeflate`, delay-loaded `viewexer_png.dll`) handling all `.png` and `.apng` files via `BufReader<File>` streaming (zero full-file `std::vector` copy) with Wuffs AVX2 → WIC → `stb_image` fallback.
  - Added streaming row-by-row area-average downscaling (`png::Reader::next_row()`) when `max_dim > 0`, keeping Fit-mode memory flat (`69.0 MB steady / 69.0 MB peak` on 8K PNG; `93.7 MB steady` on 4K `D:\Desktop` navigation) while decoding full-res 8K PNGs ~7.6% faster than Wuffs AVX2 (`509 ms` vs `551 ms`) and adding full APNG frame compositing.
- **Localized Strip-Based HUD Rendering (`src/hud.h`, `src/hud.cpp`, `src/renderer.h`, `src/renderer.cpp`, `src/app.cpp`)**:
  - Replaced the single full-window `BuiRaster` (`2.25 × win_w × win_h × 4` CPU RAM) + full-window `hud_tex_` DX11 texture with small localized HUD strips (empty prompt, top-right window buttons, bottom bar, side Prev/Next pills, tooltips) rendered via a single reusable small `strip_raster_` and uploaded as individual GPU quads.
  - Full-window `full_raster_` is now allocated only while a popup panel (`Details`, `Histogram`, or `OCIO`) is open and freed immediately upon closing or hiding the HUD.
  - Verified idle RAM (no image open): **12.3 MB normal / 12.4 MB maximized** (down from **68–80 MB** maximized).
- **Opaque RGB Default for VFX & Game Textures (`src/shaders/image_ps.hlsl`, `src/renderer.*`, `src/app.*`)**:
  - Added an `ignore_alpha` shader flag (`flags & 4`) enabled automatically for VFX and game texture formats (`.exr`, `.tx`, `.dds`, `.hdr`, `.tga`) so packed roughness/metallic/AO/mask data in the alpha channel is not composited as transparency in RGB view, while keeping Alpha channel inspection (`A`) intact.
  - Updated `P` to cycle `Ignored (Opaque RGB)` → `Straight` → `Premultiplied` for on-the-fly override on any image.
- **RE Engine `.tex` / `.tex.*` Texture Support (`src/re_tex.*`, `src/loader.*`, `src/folder.cpp`, `src/app.cpp`, `CMakeLists.txt`)**:
  - Added native RE Engine `TEX\0` decoder supporting Legacy (RE7, RE2, DMC5, RE3), Modern (MHRise, RE8, RE2/3/7 RT, RE4/SF6, DD2, DRDR, ONI2), and GDeflate-compressed (MHWilds, RE9, Pragmata/MHST3 via dynamically loaded `libGDeflate.dll`, with uncompressed fallback heuristic) textures across DXGI BC1–BC7, RGBA8/BGRA8, sRGB, typeless, and HDR float/BC6H formats.
  - Added compound extension detection (`*.tex`, `*.tex.<version>`, `*.tex.<version>.<platform/locale>`) across folder navigation, file open dialogs, and opaque RGB alpha defaults.
- **Per-User Windows File Association (`src/file_assoc.h`, `src/file_assoc.cpp`, `src/main.cpp`, `CMakeLists.txt`)**:
  - Added `--register`, `--unregister`, `--default-apps`, and `--silent` CLI flags registering `viewexer` per-user in `HKCU\Software\Classes` (`viewexer.image`, `Applications\viewexer.exe`, `<ext>\OpenWithProgids`) and `HKCU\Software\RegisteredApplications` (`Software\viewexer\Capabilities\FileAssociations`) for all 24 standard formats plus `.tex` and 16 RE Engine versioned extensions (`.8`, `.10`, `.11`, `.28`, `.30`, `.34`, `.35`, `.190820018`, `.143221013`, `.760230703`, `.251211553`, `.240606151`, `.240701001`, `.241106027`, `.250813143`, `.251111100`) without requiring admin elevation.
