# viewexer — Architecture & Implementation Plan

A fast, pure, canvas-first image viewer for Windows designed for both **everyday photos** and **high-precision VFX/game textures** (EXR, TGA, 16/32-bit TIFF, HDR) with RGB/Alpha channel inspection and OpenColorIO (OCIO) support.

No image gallery or file manager chrome — pairs directly with `fileshelf`.

---

## Core Design Principles

1. **Float-first GPU pipeline (Direct3D 11):**
   - Standard 8-bit stills (`.jpg`, `.png`, `.webp`, `.tga`, `.bmp`) upload as `DXGI_FORMAT_R8G8B8A8_UNORM` (no wasted 4× VRAM).
   - High-precision / HDR files (`.exr`, `.hdr`, 16/32-bit `.tif`) upload as `DXGI_FORMAT_R16G16B16A16_FLOAT` or `DXGI_FORMAT_R32G32B32A32_FLOAT`.
   - Single HLSL pixel shader handles exposure, gamma, channel isolation (`RGB`, `R`, `G`, `B`, `A`), premultiplied vs. straight alpha, checkerboard background, dithering, and optional OCIO GPU transform.
2. **mpv-inspired UI & ergonomics:**
   - Borderless window (`title-bar=no`), auto-fit to image clamped to `90%×90%` of monitor work area, native Win32 resize borders and Aero Snap (`WM_NCHITTEST`).
   - Hover top `60px` → crisp `40×30px` top-right window controls (`min`, `max`, `close` with `#E81123` close hover and 1px pixel-aligned icons).
   - Hover bottom strip (`deadzone ~95%`) → auto-hiding floating OSC bar rendered with **BUI (`bui::kit`)** (Blender's native dark widgets: draggable EV slider, compact dropdowns) composited as a damage-driven transparent RGBA8 texture over DX11.
   - Zero CPU/GPU HUD overhead when hidden.
3. **Auto-routed color management:**
   - Float/HDR files → OCIO enabled by default (checking EXR chromaticities/ACES metadata, defaulting to Linear → Display/View).
   - Data layers (`normal`, `roughness`, `depth`, `cryptomatte`, etc.) → bypass OCIO and exposure.
   - Standard 8-bit images → bypass OCIO by default, one-key `O` toggle to inspect under OCIO.

---

## Controls

| Input | Action |
|---|---|
| `Mouse Wheel` | Zoom in/out toward cursor |
| `Left Drag` | Pan image (or drag window when unzoomed / `Alt+Drag`) |
| `Ctrl+0` / `F` | Fit image to window |
| `1` | 100% (1:1 pixel zoom) |
| `Left` / `Right` | Previous / next image in current folder |
| `R` / `G` / `B` / `A` / `C` | Isolate Red, Green, Blue, Alpha, or back to RGB |
| `[` / `]` | Exposure -0.5 EV / +0.5 EV |
| `0` | Reset exposure to 0.0 EV |
| `O` | Toggle OCIO color management |
| `P` | Toggle premultiplied / straight alpha |
| `T` | Cycle alpha background (checkerboard / black / mid-gray / white) |
| `I` | Toggle mpv-style stats & pixel inspector overlay |
| `F11` / `Double-click` | Toggle fullscreen |
| `Esc` | Exit fullscreen (or close window) |

---

## Tech Stack

- **Language & Build:** C++20, CMake, Ninja, MSVC (VS 2022 BuildTools), `vcpkg` (manifest mode)
- **Platform & Graphics:** Win32 API, DWM, Direct3D 11 (`d3d11`, `dxgi`, `d3dcompiler`)
- **UI Overlay:** `ppmpreetham/BUI` (`bui::kit`, GPL-2.0-or-later / GPL-3.0)
- **Image Codecs & Color:**
  - Milestone 1: `stb_image` (PNG, JPG, TGA, BMP, HDR, PSD), `libjpeg-turbo`, `libpng`, `tiff`, `libwebp`
  - Milestone 2: `openexr` (multi-layer / multi-channel EXR)
  - Milestone 3: `opencolorio` (runtime HLSL shader + 1D/3D LUT textures)

---

## Directory Structure

```text
viewexer/
├── CMakeLists.txt
├── CMakePresets.json
├── vcpkg.json
├── docs/
│   ├── PLAN.md              # Architecture & roadmap (this file)
│   └── PROGRESS.md          # Milestone tracking & implementation log
├── third_party/
│   └── bui/                 # ppmpreetham/BUI (lean static build)
└── src/
    ├── main.cpp             # Entry point, CLI args, main loop
    ├── app.h / app.cpp      # App state, viewport transform, hotkeys, folder nav
    ├── window.h / window.cpp# Borderless Win32 window, WM_NCHITTEST, input
    ├── renderer.h / renderer.cpp # DX11 device, swapchain, float/8-bit textures, HLSL
    ├── image.h / image.cpp  # Decoded image model (f32/u8, layers, metadata)
    ├── loader.h / loader.cpp# Format decoders (standard + EXR)
    ├── folder.h / folder.cpp# Folder scanning & natural sorting
    └── hud.h / hud.cpp      # Top-right mpv hover controls + BUI bottom OSC overlay
```

---

## Milestones

- **Milestone 1 — Core DX11 Viewer + mpv/BUI Shell:** Build system, borderless Win32 + DX11 window, pan/zoom/fit, folder navigation (`Left`/`Right`), standard formats (PNG/JPG/TGA/TIF/WebP/BMP/HDR), channel/exposure shader, top-right hover buttons, and BUI bottom hover OSC bar.
- **Milestone 2 — EXR & Texture Inspector:** OpenEXR multi-layer/multi-channel float loader, EXR layer switching, premultiplied/straight alpha + background toggle, cursor linear/display pixel inspector, `I` stats overlay.
- **Milestone 3 — OpenColorIO GPU Pipeline:** OCIO config loading (`$OCIO` + built-in fallback), auto-routing by bit depth/layer, runtime OCIO HLSL shader + 1D/3D LUT compilation, Input/Display/View pickers in BUI OSC.
- **Milestone 4 — Speed & Polish:** Memory-capped `idx ± 1` async preloader, linear-light mipmap downscaling + dithering, drag-and-drop, `fileshelf` launch polish.
