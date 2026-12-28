# View-exer

An image and texture viewer with minimal UI and OCIO support.

> [!NOTE]
> View-exer is still under active development.

<!-- Add when available: ![View-exer screenshot](docs/images/preview.png) -->
<!-- Add once published: a Download section linking to GitHub Releases -->

## Features

- **Wide format support:** `.exr`, `.tx`, `.dds` (BC1–BC7, BC6H), `.tif`/`.tiff` (8/16/32F), `.hdr`, `.tga`, `.psd`, `.png`/`.apng`, `.jpg`/`.jpeg`, `.webp`, `.gif`, `.avif`, `.jxl`, `.heic`/`.heif`, `.svg`, `.bmp`, `.pnm`
- **EXR inspection:** native-resolution float decoding, EXR layer/AOV cycling, exposure control
- **OCIO color management:** auto-routes color spaces by bit depth, chromaticities, and texture naming conventions (`ACEScg`, `scene-linear Rec.709-sRGB`, `Raw` data bypass)
- **Texture tools:** channel isolation, alpha modes, histogram, pixel inspector
- **Minimal UI:** borderless window with autohide UI elements

<details>
<summary>Details</summary>

### Image pipeline

- VFX/HDR formats (`.exr`, `.tx`, `.tif`, `.dds`, `.hdr`, `.tga`, `.psd`) decode at native resolution and precision (`R16F`, `R32F`, `RGBA16F`, `RGBA32F`). `RGBA32F` textures over 1.5 GiB upload to the GPU as `RGBA16F`; pixel sampling still uses `float32`.
- Data layers (normals, roughness, depth, displacement, ID/Cryptomatte) are detected automatically and bypass OCIO and exposure.
- Standard images open in sRGB with OCIO off. Press `O` to inspect 8-bit textures under OCIO.
- SVG renders through delay-loaded `resvg`, including clip paths, masks, filters, gradients, and text.

### OpenColorIO

Color spaces are routed by bit depth, chromaticities, and texture naming. The config is discovered in this order:

1. `--ocio <path>`
2. Saved config (`--set-ocio <path>`)
3. `$OCIO`
4. `<exe_dir>\config.ocio`, `<exe_dir>\ocio\config.ocio`, `%APPDATA%\viewexer\config.ocio`
5. Installed Maya config
6. Installed Blender config
7. Built-in `ocio://cg-config-latest`

```text
viewexer.exe --ocio <config> [image]   Use a config for this session
viewexer.exe --set-ocio <config>       Save a default config
viewexer.exe --clear-ocio              Return to auto-discovery
```

Folders containing `.exr`, `.tx`, `.hdr`, `.tif`, or `.dds` files pre-warm OCIO in the background.

### File associations (no admin required)

```text
viewexer.exe --register       Add to "Open with" and Default apps
viewexer.exe --default-apps   Register and open Default Apps settings
viewexer.exe --unregister     Remove all per-user registry entries
```

### Rendering

- Win32 + Direct3D 11 for image rendering and Direct2D + DirectWrite + WIC for the HUD, with no third-party UI or windowing framework.
- Base shaders are precompiled with `fxc`; `d3dcompiler_47.dll` loads only for OCIO shaders.
- Heavy format libraries are delay-loaded.
- Single-channel EXR/TIFF layers upload as `R16_FLOAT` / `R32_FLOAT`; half-float RGBA EXRs upload without promotion to float32.
- The HUD rasterizes only active strips. A full-window buffer exists only while a panel is open (~12.4 MB idle RAM when maximized).

### Loading

- PNG/APNG stream row by row and downscale to the viewport in Fit mode.
- JPEG uses WIC scaling in Fit mode and `libjpeg-turbo` for full resolution.
- Zooming past the decoded resolution loads full resolution in the background, keeping zoom and pan.
- Standard formats can show Windows' cached thumbnail while loading, with no disk writes.

### Source layout

```text
viewexer/
├── crates/
│   └── png_capi/            # Rust C-API (`viewexer_png.dll`) wrapping image-rs/image-png (streaming PNG + APNG)
└── src/
    ├── main.cpp             # Win32 entry point, CLI flags (--register / --unregister / --default-apps)
    ├── app.{h,cpp}          # Application controller, zoom/pan, async decode, OCIO routing, full-res upgrade
    ├── window.{h,cpp}       # Borderless Win32 window with DWM frame animations and state persistence
    ├── renderer.{h,cpp}     # Direct3D 11 renderer, OCIO HLSL shader/LUT cache, multi-quad HUD compositor
    ├── hud.{h,cpp}          # Strip-based HUD overlay (bottom bar, side pills, Details, Histogram, OCIO)
    ├── hud_canvas.{h,cpp}   # Native Direct2D + DirectWrite + WIC 2D rasterizer and text backend
    ├── loader.{h,cpp}       # Multi-format decoder dispatch (EXR, TX, DDS, TIFF, PNG/APNG, JPEG, SVG, AVIF, JXL, WebP, GIF, HEIC, HDR, TGA, PSD)
    ├── color_manager.{h,cpp}# OpenColorIO config discovery, auto-routing, and HLSL + LUT generation
    ├── preloader.{h,cpp}    # Single-worker async decode queue with generation cancellation & directional prefetch
    ├── folder.{h,cpp}       # Folder navigation with Windows Explorer sort/group mirroring
    ├── file_assoc.{h,cpp}   # Per-user HKCU Windows file association registration
    ├── image.{h,cpp}        # Unified 8-bit / 16F / 32F multi-layer & animated image container
    ├── viewexer.rc          # Win32 VERSIONINFO metadata resource (and app icon hook)
    └── shaders/             # Base HLSL shaders (quad_vs, image_ps, hud_ps)
```

</details>

## Controls

<details>
<summary>Controls and keyboard shortcuts</summary>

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

## `mod` branch

The [`mod`](https://github.com/re23071998/viewexer/tree/mod) branch adds support for RE Engine `.tex` / `.tex.*` textures.

## Building from source

Requires 64-bit Windows 10/11, Visual Studio 2022 Build Tools (C++ desktop workload, Windows SDK with `fxc`, Ninja, bundled `vcpkg`), and stable Rust.

```powershell
git clone https://github.com/re23071998/viewexer.git
cd viewexer

# External dependency (gitignored)
git clone --depth 1 https://github.com/linebender/resvg.git third_party/resvg

# Rust DLLs
cargo build --manifest-path crates\png_capi\Cargo.toml --release
cargo build --manifest-path third_party\resvg\crates\c-api\Cargo.toml --release

# Application (automatically installs vcpkg.json dependencies on first configure)
cmd /c '"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" && cmake --preset win-msvc-release && cmake --build --preset release --target viewexer'
```

<details>
<summary>for mod branch</summary>

GDeflate-compressed `.tex` files (MHWilds, RE9, Pragmata/MHST3) require `libGDeflate.dll`. You can build it from Microsoft's [DirectStorage](https://github.com/microsoft/DirectStorage) GDeflate library or grab a prebuilt copy from RE Engine modding tools (such as [RE-Engine-Lib](https://github.com/kagenocookie/RE-Engine-Lib) / [REE-Lib](https://github.com/kagenocookie/REE-Lib-Resources)). Place `libGDeflate.dll` next to `viewexer.exe` at runtime—or in `third_party/gdeflate/libGDeflate.dll` before building so CMake copies it automatically.

</details>

## Credits

- [OpenEXR](https://github.com/AcademySoftwareFoundation/openexr), [Imath](https://github.com/AcademySoftwareFoundation/Imath), [OpenColorIO](https://github.com/AcademySoftwareFoundation/OpenColorIO) (`BSD-3-Clause`)
- [image-png](https://github.com/image-rs/image-png), [fdeflate](https://github.com/image-rs/fdeflate), [resvg](https://github.com/linebender/resvg) (`MIT` / `Apache-2.0`)
- [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo), [libwebp](https://chromium.googlesource.com/webm/libwebp), [libavif](https://github.com/AOMediaCodec/libavif) (`dav1d`), [libjxl](https://github.com/libjxl/libjxl), [libtiff](https://gitlab.com/libtiff/libtiff), [stb](https://github.com/nothings/stb)
- [DirectXTex](https://github.com/microsoft/DirectXTex), [DirectStorage / GDeflate](https://github.com/microsoft/DirectStorage) (`MIT`)
- [RE-Engine-Lib](https://github.com/kagenocookie/RE-Engine-Lib), [REE-Lib](https://github.com/kagenocookie/REE-Lib-Resources) (`MIT`)

## License

[GPL-3.0-or-later](https://www.gnu.org/licenses/gpl-3.0.html)
