<div align="center">
<!-- <img src="src/viewexer.svg" alt="View-exer" width="200"/> -->

# View-exer

An image and texture viewer.

<!--
<br />

<p align="center">
  <img src="docs/images/preview.png" alt="View-exer" width="900" style="border-radius: 8px; box-shadow: 0 8px 30px rgba(0,0,0,0.3);" />
</p>
-->

</div>

---

> [!NOTE]
> **Under Active Development**

---

## Features

- **Standard & VFX/game formats**: `.exr` (multi-part/multi-layer), `.tx`, `.dds` (BC1–BC7 & BC6H), `.tif`/`.tiff` (8/16/32F), `.hdr`, `.tga`, `.psd`, `.png`/`.apng`, `.jpg`/`.jpeg`, `.webp` (static & animated), `.gif`, `.avif`, `.jxl`, `.heic`/`.heif`, `.svg`, `.bmp`, and `.pnm`.
- **Native 32-bit float HDR**: decodes VFX and HDR textures (`.exr`, `.tx`, `.tif`/`.tiff`, `.dds`, `.hdr`, `.tga`, `.psd`) at 100% native resolution and precision (`R16F`, `R32F`, `RGBA16F`, `RGBA32F`) with multi-layer/AOV cycling and automatic data-layer detection.
- **OpenColorIO color management**: auto-routes color spaces by bit depth, chromaticities, and texture naming conventions (`ACEScg`, `scene-linear Rec.709-sRGB`, `Raw` data bypass) compiled directly to Direct3D 11 HLSL pixel shaders, supporting custom configs (`--ocio`, `--set-ocio`, `$OCIO`, local `config.ocio`), auto-detected **Maya** and **Blender** OCIO configs, and built-in `ocio://cg-config-latest`.
- **Channel isolation**: instant `RGB / R / G / B / A` channel switching, live RGB histogram, pixel inspector, premultiplied vs. straight alpha toggle, and backdrop cycling.
- **Minimal HUD UI powered by Blender's UI**: borderless canvas-first window that hides all chrome until you hover near the edges, with a translucent bottom bar, side Prev/Next navigation pills, Details (EXIF/DPI) drawer, Histogram, and OCIO popups.

<details>
<summary>Expand feature details</summary>

### 1. Hybrid Standard + VFX/Game Texture Pipeline
View-exer starts from a 32-bit float HDR GPU pipeline and layers fast image-viewer ergonomics on top:
- **VFX & HDR formats** (`.exr`, `.tx`, `.tif`/`.tiff`, `.dds`, `.hdr`, `.tga`, `.psd`) always decode at **100% native resolution and precision** (`R16F`, `R32F`, `RGBA16F`, `RGBA32F`), with multi-layer/AOV cycling (`Tab`, `PageUp`/`PageDown`) and automatic data-layer detection (normals, roughness, depth, displacement, ID/Cryptomatte bypass OCIO and exposure).
- **Standard stills & animations** (`.png`, `.apng`, `.jpg`, `.webp`, `.gif`, `.avif`, `.jxl`, `.heic`, `.svg`) open directly in sRGB with OCIO bypassed by default (and one-key `O` toggle if you want to inspect 8-bit albedo textures under OCIO).
- **Full SVG 1.1/2.0 rendering** via delay-loaded `resvg`, supporting `<clipPath>`, `<mask>`, `<filter>` (`feGaussianBlur`, `feOffset`, `feComponentTransfer`, `feMerge`), gradients, and lazy system font loading for `<text>`.

### 2. OpenColorIO Color Management
- **Discovery order**: `--ocio <path>` CLI override → saved custom config (`--set-ocio <path>`) → `$OCIO` environment variable → local default (`<exe_dir>\config.ocio`, `<exe_dir>\ocio\config.ocio`, `%APPDATA%\viewexer\config.ocio`) → installed **Maya** OCIO → installed **Blender** OCIO → built-in `ocio://cg-config-latest`.
- **CLI options**:
  - `viewexer.exe --ocio <path\to\config.ocio> [image]` — use a custom OCIO config for this session.
  - `viewexer.exe --set-ocio <path\to\config.ocio>` — save a persistent default custom OCIO config (per-user `HKCU`).
  - `viewexer.exe --clear-ocio` — clear the saved custom config and return to auto-discovery.
- Automatically detects folders containing OCIO formats (`.exr`, `.tx`, `.hdr`, `.tif`, `.dds`) and pre-warms the OCIO config and common HLSL shaders on a background thread—zero DLL load and zero overhead in standard image folders.
- Interactive OCIO popup (`O` button or `O` / `Shift+O` / `V` hotkeys) to toggle OCIO and switch Input Space, Display, and View transforms live.

### 3. Windows File Associations (No Admin Required)
- **Per-User File Associations**:
  - `viewexer.exe --register` — registers **View-exer** under `HKCU` for Windows "Open with" and Settings → Default apps.
  - `viewexer.exe --default-apps` — registers and opens Windows Default Apps settings.
  - `viewexer.exe --unregister` — cleanly removes all per-user registry entries.

</details>

<details>
<summary>Expand technical details</summary>

### Direct3D 11 Pipeline & Precompiled Shaders
View-exer renders directly with Win32 + Direct3D 11 (`DXGI_SWAP_EFFECT_FLIP_DISCARD`, zero third-party windowing framework). Base HLSL shaders (`src/shaders/*.hlsl`) are precompiled at build time with Windows SDK `fxc` into C headers so `d3dcompiler_47.dll` is never loaded unless an OCIO shader is compiled. Heavy format DLLs (`OpenColorIO_2_6.dll`, `OpenEXR-3_5.dll`, `Iex-3_5.dll`, `tiff.dll`, `jpeg62.dll`, `libwebp.dll`, `avif.dll`, `jxl.dll`, `jxl_threads.dll`, `resvg.dll`, `viewexer_png.dll`, `d3dcompiler_47.dll`) are all `/DELAYLOAD`ed on demand.

### Native Float Precision & 16K GPU Safety
- Single-channel EXR/TIFF layers upload as native `DXGI_FORMAT_R16_FLOAT` / `R32_FLOAT` (4× smaller VRAM than expanding to RGBA).
- 16-bit half EXRs upload directly as `DXGI_FORMAT_R16G16B16A16_FLOAT` without CPU float32 promotion.
- Oversized 16K `RGBA32F` textures exceeding DX11's single-resource safety threshold (>1.5 GiB) downconvert on the fly to `RGBA16F` for GPU upload while retaining full `float32` in CPU RAM for exact pixel sampling.

### Streaming Viewport-Scaled Decode & On-Demand Full-Res Upgrade
To keep 4K/8K image browsing fast and low-memory without sacrificing inspection accuracy:
- **PNG & APNG (`crates/png_capi` → `viewexer_png.dll`)**: Wraps `image-rs/image-png` (`fdeflate` + SIMD unfiltering) streaming directly from `BufReader<File>` (zero full-file buffer copy). When `max_dim > 0` in Fit mode, streams row-by-row via `png::Reader::next_row()` with area-average downscaling directly into a viewport-sized `RGBA8` buffer.
- **JPEG (`load_wic_scaled_file` / `libjpeg-turbo`)**: Streams viewport-scaled via Windows WIC (`IWICBitmapScaler` Fant filter) in Fit mode, and decodes full-res via `libjpeg-turbo` (`JCS_EXT_RGBA`) when zoomed in.
- **Automatic Full-Res Upgrade**: As soon as zooming or resizing causes `orig_width * zoom > decoded_width * 1.05`, `App::maybe_upgrade_full_res()` decodes full native resolution on the background worker and swaps the GPU texture in-place without resetting zoom or pan.
- **Zero-Write Cached Preview**: On cache misses for standard image formats, queries `IShellItemImageFactory::GetImage(..., SIIGBF_INCACHEONLY | SIIGBF_BIGGERSIZEOK)` to display Windows' already-cached thumbnail in <2 ms with zero disk writes (skipped for float/OCIO formats to prevent un-tonemapped flashes).

### Localized Strip-Based HUD Rendering
The HUD uses a lean vendored build of `bui::kit` software rasterization (`BuiRaster`). Instead of allocating a full-window `2.25 × win_w × win_h × 4` CPU framebuffer and full-window DX11 texture, `HudOverlay::render()` rasterizes only the active localized strips (empty prompt, top-right window buttons, bottom bar, side navigation pills, tooltips) through a tiny reusable `strip_raster_` and uploads them as individual GPU quads. A full-window `full_raster_` is allocated only while a popup panel (`Details`, `Histogram`, or `OCIO`) is open and freed immediately upon closing—keeping maximized idle RAM at **~12.4 MB**.

</details>

## `mod` Branch

The [`mod`](https://github.com/re23071998/viewexer/tree/mod) branch extends `main` for game modding workflows with:
- **RE Engine `.tex` / `.tex.*` textures (`src/re_tex.{h,cpp}`)**: native `TEX\0` decoder supporting Legacy (RE7, RE2, DMC5, RE3), Modern (MHRise, RE8, RE2/3/7 RT, RE4/SF6, DD2, DRDR, ONI2), and GDeflate-compressed (MHWilds, RE9, Pragmata/MHST3 via dynamically loaded `libGDeflate.dll`) textures across DXGI BC1–BC7, RGBA8/BGRA8, sRGB, typeless, and HDR float/BC6H formats.

## Keyboard Shortcuts & Controls

<details>
<summary>Expand keyboard shortcuts</summary>

| Input | Action |
| --- | --- |
| `Mouse Wheel` | Zoom centered on cursor |
| `Left-Drag` | Pan image (or drag window when fitted / on top & bottom bars) |
| `Double-Click` | Toggle Fit ↔ 100% actual size |
| `Left` / `Right` | Previous / Next image in folder |
| `F` / `Ctrl+0` | Fit image to window |
| `1` | 100% actual size (triggers full-res upgrade if downscaled) |
| `R` / `G` / `B` / `A` / `C` | Isolate Red / Green / Blue / Alpha channel / Reset to RGB |
| `[` / `]` / `0` | Decrease / Increase / Reset Exposure (`±0.5 EV`) |
| `O` / `Shift+O` / `V` | Toggle OCIO / Cycle Input Space / Cycle View Transform |
| `Tab` / `PageUp` / `PageDown` | Cycle EXR layers / AOVs |
| `Space` / `,` / `.` | Pause/Play & step animated GIF / WebP / APNG frames |
| `I` / `H` | Toggle Details (EXIF/DPI) / Histogram panel |
| `T` / `P` | Cycle alpha backdrop (`Black` / `MidGray` / `White` / `Checkerboard`) / Toggle Premultiplied Alpha |
| `Ctrl+O` | Open image file dialog |
| `F11` / `Esc` | Toggle Fullscreen / Exit Fullscreen or close |

</details>

## Codebase Structure

```text
viewexer/
├── crates/
│   └── png_capi/            # Rust C-API (`viewexer_png.dll`) wrapping image-rs/image-png (streaming PNG + APNG)
└── src/
    ├── main.cpp             # Win32 entry point, CLI flags (--register / --unregister / --default-apps)
    ├── app.{h,cpp}          # Application controller, zoom/pan, async decode, OCIO routing, full-res upgrade
    ├── window.{h,cpp}       # Borderless Win32 window with DWM frame animations and state persistence
    ├── renderer.{h,cpp}     # Direct3D 11 renderer, OCIO HLSL shader/LUT cache, multi-quad HUD compositor
    ├── hud.{h,cpp}          # BUI strip-based HUD overlay (bottom bar, side pills, Details, Histogram, OCIO)
    ├── loader.{h,cpp}       # Multi-format decoder dispatch (EXR, TX, DDS, TIFF, PNG/APNG, JPEG, SVG, AVIF, JXL, WebP, GIF, HEIC, HDR, TGA, PSD)
    ├── color_manager.{h,cpp}# OpenColorIO config discovery, auto-routing, and HLSL + LUT generation
    ├── preloader.{h,cpp}    # Single-worker async decode queue with generation cancellation & directional prefetch
    ├── folder.{h,cpp}       # Folder navigation with Fileshelf and Windows Explorer sort/group mirroring
    ├── file_assoc.{h,cpp}   # Per-user HKCU Windows file association registration
    ├── image.{h,cpp}        # Unified 8-bit / 16F / 32F multi-layer & animated image container
    ├── viewexer.rc          # Win32 VERSIONINFO metadata resource (and app icon hook)
    └── shaders/             # Base HLSL shaders (quad_vs, image_ps, hud_ps)
```

## Building from Source

### Prerequisites
- **Windows 10 / 11** (64-bit)
- **Visual Studio 2022 Build Tools** (C++ desktop workload, Windows SDK with `fxc`, Ninja, and bundled `vcpkg`)
- **Rust** (stable toolchain with `cargo`, for `crates/png_capi` and `third_party/resvg`)

### Third-Party Submodules / External Repos (Gitignored)
Clone the two external repositories into `third_party/` once:

```powershell
git clone --depth 1 https://github.com/ppmpreetham/BUI.git third_party/bui
git clone --depth 1 https://github.com/linebender/resvg.git third_party/resvg
```

### Build & Package Release

```powershell
# Build Rust C-API DLLs
cargo build --manifest-path crates\png_capi\Cargo.toml --release
cargo build --manifest-path third_party\resvg\crates\c-api\Cargo.toml --release

# Configure & build Release viewexer.exe
cmd /c '"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" && cmake --preset win-msvc-release && cmake --build --preset release --target viewexer'
```

Or build and package portable Release folders (both `main` and `mod` worktrees) in one step:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build_release.ps1
```

## Credits

View-exer builds on the following open-source projects and libraries:

- **[OpenEXR](https://github.com/AcademySoftwareFoundation/openexr)** & **[Imath](https://github.com/AcademySoftwareFoundation/Imath)** — High dynamic range multi-part/multi-layer EXR decoding (`BSD-3-Clause`).
- **[OpenColorIO](https://github.com/AcademySoftwareFoundation/OpenColorIO)** — Color management and GPU HLSL/LUT shader generation (`BSD-3-Clause`).
- **[BUI](https://github.com/ppmpreetham/BUI)** — Decoupled Blender UI engine and software rasterizer (`GPL-3.0-or-later`).
- **[image-rs/image-png](https://github.com/image-rs/image-png)** & **[fdeflate](https://github.com/image-rs/fdeflate)** — High-speed streaming PNG and APNG decoding (`MIT / Apache-2.0`).
- **[resvg](https://github.com/linebender/resvg)** — Full SVG 1.1/2.0 rendering engine (`Apache-2.0 / MIT`).
- **[DirectXTex](https://github.com/microsoft/DirectXTex)** — DDS BC1–BC7 & BC6H texture decoding (`MIT`).
- **[libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo)**, **[libwebp](https://chromium.googlesource.com/webm/libwebp)**, **[libavif](https://github.com/AOMediaCodec/libavif)** (`dav1d`), **[libjxl](https://github.com/libjxl/libjxl)**, **[libtiff](https://gitlab.com/libtiff/libtiff)**, and **[stb](https://github.com/nothings/stb)** — Consumer and production image codecs.
- **[DirectStorage / GDeflate](https://github.com/microsoft/DirectStorage)** (`libGDeflate`, `MIT`) — GPU/CPU GDeflate decompression used on the [`mod`](https://github.com/re23071998/viewexer/tree/mod) branch for RE Engine `.tex` game modding textures.
- **RE Engine Modding Community** (including [REasy](https://github.com/seifhassine/REasy) / [RE_RSZ](https://github.com/eigeen/RE_RSZ) / [REE.Unpacker](https://github.com/Ekey/REE.Unpacker) format references) — RE Engine `TEX\0` header and version table documentation (`mod` branch).

## License

View-exer links against **[BUI](https://github.com/ppmpreetham/BUI)** (`GPL-3.0-or-later`), so View-exer is distributed under the **GNU General Public License v3.0 or later (GPL-3.0-or-later)** — Copyright (c) 2026 re23071998.
