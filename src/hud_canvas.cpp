#include "hud_canvas.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>

namespace viewexer {

using Microsoft::WRL::ComPtr;

namespace {

constexpr const wchar_t* kUiFontFamily = L"Segoe UI";

inline D2D1_COLOR_F to_d2d_color(const float rgba[4]) {
    return D2D1::ColorF(rgba[0], rgba[1], rgba[2], rgba[3]);
}

inline bool has_visible_alpha(const float rgba[4]) {
    return rgba != nullptr && rgba[3] > 0.0001f;
}

inline bool colors_equal(const float a[4], const float b[4]) {
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

std::wstring utf8_to_wide(const char* utf8, int len) {
    if (!utf8 || len == 0) return {};
    if (len < 0) len = static_cast<int>(std::strlen(utf8));
    if (len <= 0) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8, len, nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, len, out.data(), needed);
    return out;
}

ComPtr<ID2D1PathGeometry> create_partial_round_rect(ID2D1Factory* factory,
                                                    float x, float y, float w, float h,
                                                    float r, int corners) {
    ComPtr<ID2D1PathGeometry> geom;
    if (FAILED(factory->CreatePathGeometry(&geom))) return nullptr;

    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geom->Open(&sink))) return nullptr;

    const float r_tl = (corners & HUD_CORNER_TOP_LEFT) ? r : 0.0f;
    const float r_tr = (corners & HUD_CORNER_TOP_RIGHT) ? r : 0.0f;
    const float r_br = (corners & HUD_CORNER_BOTTOM_RIGHT) ? r : 0.0f;
    const float r_bl = (corners & HUD_CORNER_BOTTOM_LEFT) ? r : 0.0f;

    const float x0 = x;
    const float y0 = y;
    const float x1 = x + w;
    const float y1 = y + h;

    sink->BeginFigure(D2D1::Point2F(x0 + r_tl, y0), D2D1_FIGURE_BEGIN_FILLED);

    // Top edge -> Top-right corner
    sink->AddLine(D2D1::Point2F(x1 - r_tr, y0));
    if (r_tr > 0.0f) {
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(x1, y0 + r_tr),
            D2D1::SizeF(r_tr, r_tr),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
    }

    // Right edge -> Bottom-right corner
    sink->AddLine(D2D1::Point2F(x1, y1 - r_br));
    if (r_br > 0.0f) {
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(x1 - r_br, y1),
            D2D1::SizeF(r_br, r_br),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
    }

    // Bottom edge -> Bottom-left corner
    sink->AddLine(D2D1::Point2F(x0 + r_bl, y1));
    if (r_bl > 0.0f) {
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(x0, y1 - r_bl),
            D2D1::SizeF(r_bl, r_bl),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
    }

    // Left edge -> Top-left corner
    sink->AddLine(D2D1::Point2F(x0, y0 + r_tl));
    if (r_tl > 0.0f) {
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(x0 + r_tl, y0),
            D2D1::SizeF(r_tl, r_tl),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
    }

    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return nullptr;
    return geom;
}

} // namespace

struct HudGraphicsContext::Impl {
    ComPtr<ID2D1Factory> d2d_factory;
    ComPtr<IDWriteFactory> dwrite_factory;
    ComPtr<IWICImagingFactory> wic_factory;
    ComPtr<ID2D1StrokeStyle> round_stroke;
    mutable std::unordered_map<uint64_t, ComPtr<IDWriteTextFormat>> format_cache;
    float cap_ratio_regular = 0.70f;
    float cap_ratio_bold = 0.70f;

    IDWriteTextFormat* get_text_format(int font_flags, float font_size) const {
        if (!dwrite_factory) return nullptr;
        const float clamped_sz = std::max(1.0f, font_size);
        const uint32_t sz_key = static_cast<uint32_t>(std::lround(clamped_sz * 10.0f));
        const uint64_t key = (static_cast<uint64_t>(font_flags & HUD_FONT_BOLD) << 32) | sz_key;
        auto it = format_cache.find(key);
        if (it != format_cache.end()) {
            return it->second.Get();
        }
        const DWRITE_FONT_WEIGHT weight =
            (font_flags & HUD_FONT_BOLD) ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        ComPtr<IDWriteTextFormat> fmt;
        if (FAILED(dwrite_factory->CreateTextFormat(
                kUiFontFamily,
                nullptr,
                weight,
                DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,
                clamped_sz,
                L"en-us",
                &fmt))) {
            return nullptr;
        }
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        IDWriteTextFormat* raw = fmt.Get();
        format_cache.emplace(key, std::move(fmt));
        return raw;
    }

    ComPtr<IDWriteTextLayout> create_layout(int font_flags, float font_size,
                                            const char* utf8, int len) const {
        IDWriteTextFormat* fmt = get_text_format(font_flags, font_size);
        if (!fmt) return nullptr;
        const std::wstring wide = utf8_to_wide(utf8, len);
        if (wide.empty()) return nullptr;
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite_factory->CreateTextLayout(
                wide.c_str(),
                static_cast<UINT32>(wide.size()),
                fmt,
                100000.0f,
                100000.0f,
                &layout))) {
            return nullptr;
        }
        return layout;
    }

    float cap_ratio(int font_flags) const {
        return (font_flags & HUD_FONT_BOLD) ? cap_ratio_bold : cap_ratio_regular;
    }

    void query_cap_ratios() {
        if (!dwrite_factory) return;
        ComPtr<IDWriteFontCollection> collection;
        if (FAILED(dwrite_factory->GetSystemFontCollection(&collection))) return;
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (FAILED(collection->FindFamilyName(kUiFontFamily, &idx, &exists)) || !exists) return;
        ComPtr<IDWriteFontFamily> family;
        if (FAILED(collection->GetFontFamily(idx, &family))) return;

        auto read_ratio = [&](DWRITE_FONT_WEIGHT weight, float& out_ratio) {
            ComPtr<IDWriteFont> font;
            if (SUCCEEDED(family->GetFirstMatchingFont(
                    weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)) && font) {
                DWRITE_FONT_METRICS fm{};
                font->GetMetrics(&fm);
                if (fm.designUnitsPerEm > 0 && fm.capHeight > 0) {
                    out_ratio = static_cast<float>(fm.capHeight) / static_cast<float>(fm.designUnitsPerEm);
                }
            }
        };
        read_ratio(DWRITE_FONT_WEIGHT_NORMAL, cap_ratio_regular);
        read_ratio(DWRITE_FONT_WEIGHT_SEMI_BOLD, cap_ratio_bold);
    }
};

HudGraphicsContext::HudGraphicsContext() : impl_(std::make_unique<Impl>()) {}
HudGraphicsContext::~HudGraphicsContext() { shutdown(); }

bool HudGraphicsContext::init() {
    if (ready()) return true;

    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                 __uuidof(ID2D1Factory),
                                 &opts,
                                 reinterpret_cast<void**>(impl_->d2d_factory.GetAddressOf())))) {
        shutdown();
        return false;
    }

    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                   __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(impl_->dwrite_factory.GetAddressOf())))) {
        shutdown();
        return false;
    }

    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory,
                                nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&impl_->wic_factory)))) {
        shutdown();
        return false;
    }

    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND);
    impl_->d2d_factory->CreateStrokeStyle(sp, nullptr, 0, &impl_->round_stroke);

    impl_->query_cap_ratios();
    return true;
}

void HudGraphicsContext::shutdown() {
    if (!impl_) return;
    impl_->format_cache.clear();
    impl_->round_stroke.Reset();
    impl_->wic_factory.Reset();
    impl_->dwrite_factory.Reset();
    impl_->d2d_factory.Reset();
}

bool HudGraphicsContext::ready() const {
    return impl_ && impl_->d2d_factory && impl_->dwrite_factory && impl_->wic_factory;
}

float HudGraphicsContext::measure_text(int font_flags, float font_size, const char* utf8, int len) const {
    if (!ready()) return 0.0f;
    ComPtr<IDWriteTextLayout> layout = impl_->create_layout(font_flags, font_size, utf8, len);
    if (!layout) return 0.0f;
    DWRITE_TEXT_METRICS tm{};
    if (FAILED(layout->GetMetrics(&tm))) return 0.0f;
    return tm.widthIncludingTrailingWhitespace;
}

struct HudCanvas::Impl {
    ComPtr<IWICBitmap> wic_bitmap;
    ComPtr<ID2D1RenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
};

HudCanvas::HudCanvas(HudGraphicsContext* ctx)
    : ctx_(ctx), impl_(std::make_unique<Impl>()) {}

HudCanvas::~HudCanvas() {
    if (drawing_) {
        end_frame();
    }
}

bool HudCanvas::ensure_target(int width, int height) {
    if (!ctx_ || !ctx_->ready() || width <= 0 || height <= 0) return false;
    if (width_ == width && height_ == height && impl_->rt && impl_->wic_bitmap && impl_->brush) {
        return true;
    }

    impl_->brush.Reset();
    impl_->rt.Reset();
    impl_->wic_bitmap.Reset();
    width_ = 0;
    height_ = 0;

    auto* ci = ctx_->impl();
    if (FAILED(ci->wic_factory->CreateBitmap(
            static_cast<UINT>(width),
            static_cast<UINT>(height),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapCacheOnLoad,
            &impl_->wic_bitmap))) {
        return false;
    }

    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);

    if (FAILED(ci->d2d_factory->CreateWicBitmapRenderTarget(
            impl_->wic_bitmap.Get(), props, &impl_->rt))) {
        impl_->wic_bitmap.Reset();
        return false;
    }

    impl_->rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    impl_->rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    if (FAILED(impl_->rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &impl_->brush))) {
        impl_->rt.Reset();
        impl_->wic_bitmap.Reset();
        return false;
    }

    width_ = width;
    height_ = height;
    pixels_.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
    return true;
}

bool HudCanvas::begin_frame(int width, int height) {
    if (!ensure_target(width, height)) return false;
    clip_active_ = false;
    font_flags_ = HUD_FONT_REGULAR;
    impl_->rt->BeginDraw();
    drawing_ = true;
    return true;
}

void HudCanvas::end_frame() {
    if (!drawing_ || !impl_->rt) return;
    if (clip_active_) {
        impl_->rt->PopAxisAlignedClip();
        clip_active_ = false;
    }
    const HRESULT hr = impl_->rt->EndDraw();
    drawing_ = false;
    if (hr == D2DERR_RECREATE_TARGET) {
        impl_->brush.Reset();
        impl_->rt.Reset();
        impl_->wic_bitmap.Reset();
        width_ = 0;
        height_ = 0;
        return;
    }

    if (!impl_->wic_bitmap || width_ <= 0 || height_ <= 0) return;
    WICRect lock_rect{0, 0, width_, height_};
    ComPtr<IWICBitmapLock> lock;
    if (FAILED(impl_->wic_bitmap->Lock(&lock_rect, WICBitmapLockRead, &lock))) return;

    UINT stride = 0;
    UINT buf_size = 0;
    BYTE* src = nullptr;
    if (SUCCEEDED(lock->GetStride(&stride)) && SUCCEEDED(lock->GetDataPointer(&buf_size, &src)) && src) {
        const size_t row_bytes = static_cast<size_t>(width_) * 4u;
        if (stride == row_bytes) {
            std::memcpy(pixels_.data(), src, row_bytes * static_cast<size_t>(height_));
        } else {
            uint8_t* dst = reinterpret_cast<uint8_t*>(pixels_.data());
            for (int y = 0; y < height_; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * row_bytes,
                            src + static_cast<size_t>(y) * stride,
                            row_bytes);
            }
        }
    }
}

void HudCanvas::clear() {
    if (!drawing_ || !impl_->rt) return;
    impl_->rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
}

void HudCanvas::set_clip(int x, int y, int w, int h) {
    if (!drawing_ || !impl_->rt) return;
    if (clip_active_) {
        impl_->rt->PopAxisAlignedClip();
        clip_active_ = false;
    }
    if (w > 0 && h > 0) {
        impl_->rt->PushAxisAlignedClip(
            D2D1::RectF(static_cast<float>(x), static_cast<float>(y),
                        static_cast<float>(x + w), static_cast<float>(y + h)),
            D2D1_ANTIALIAS_MODE_ALIASED);
        clip_active_ = true;
    }
}

void HudCanvas::set_font(int font_flags) {
    font_flags_ = font_flags;
}

void HudCanvas::fill_rect(float x, float y, float w, float h, const float rgba[4]) {
    if (!drawing_ || !impl_->rt || !impl_->brush) return;
    if (w <= 0.0f || h <= 0.0f || !has_visible_alpha(rgba)) return;
    impl_->brush->SetColor(to_d2d_color(rgba));
    impl_->rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), impl_->brush.Get());
}

void HudCanvas::frame_rect(float x, float y, float w, float h, float thickness, const float rgba[4]) {
    if (!drawing_ || !impl_->rt || !impl_->brush) return;
    if (w <= 0.0f || h <= 0.0f || thickness <= 0.0f || !has_visible_alpha(rgba)) return;
    const float half = thickness * 0.5f;
    impl_->brush->SetColor(to_d2d_color(rgba));
    impl_->rt->DrawRectangle(
        D2D1::RectF(x + half, y + half, x + w - half, y + h - half),
        impl_->brush.Get(),
        thickness);
}

void HudCanvas::round_rect(float x, float y, float w, float h, float radius, const float rgba[4]) {
    if (!drawing_ || !impl_->rt || !impl_->brush) return;
    if (w <= 0.0f || h <= 0.0f || !has_visible_alpha(rgba)) return;
    const float r = std::clamp(radius, 0.0f, std::min(w, h) * 0.5f);
    impl_->brush->SetColor(to_d2d_color(rgba));
    if (r <= 0.0f) {
        impl_->rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), impl_->brush.Get());
    } else {
        impl_->rt->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r),
            impl_->brush.Get());
    }
}

void HudCanvas::line(float x1, float y1, float x2, float y2, float width, const float rgba[4]) {
    if (!drawing_ || !impl_->rt || !impl_->brush) return;
    if (width <= 0.0f || !has_visible_alpha(rgba)) return;
    impl_->brush->SetColor(to_d2d_color(rgba));
    impl_->rt->DrawLine(
        D2D1::Point2F(x1, y1),
        D2D1::Point2F(x2, y2),
        impl_->brush.Get(),
        width,
        ctx_->impl()->round_stroke.Get());
}

void HudCanvas::rounded_box(float x, float y, float w, float h,
                            float radius, int corners,
                            const float inner_top[4], const float inner_bottom[4],
                            const float outline[4], float outline_width) {
    if (!drawing_ || !impl_->rt || !impl_->brush) return;
    if (w <= 0.0f || h <= 0.0f) return;

    const float r = std::clamp(radius, 0.0f, std::min(w, h) * 0.5f);
    const bool draw_fill = has_visible_alpha(inner_top) || has_visible_alpha(inner_bottom);
    const bool draw_outline = outline_width > 0.0f && has_visible_alpha(outline);

    if (draw_fill) {
        ComPtr<ID2D1LinearGradientBrush> grad_brush;
        ID2D1Brush* fill_brush = impl_->brush.Get();

        const float* top_c = inner_top ? inner_top : inner_bottom;
        const float* bot_c = inner_bottom ? inner_bottom : inner_top;
        if (colors_equal(top_c, bot_c)) {
            impl_->brush->SetColor(to_d2d_color(top_c));
        } else {
            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, to_d2d_color(top_c)},
                {1.0f, to_d2d_color(bot_c)},
            };
            ComPtr<ID2D1GradientStopCollection> stop_col;
            if (SUCCEEDED(impl_->rt->CreateGradientStopCollection(stops, 2, &stop_col)) &&
                SUCCEEDED(impl_->rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, y), D2D1::Point2F(x, y + h)),
                    stop_col.Get(),
                    &grad_brush))) {
                fill_brush = grad_brush.Get();
            } else {
                impl_->brush->SetColor(to_d2d_color(top_c));
            }
        }

        if (r <= 0.0f || corners == HUD_CORNER_NONE) {
            impl_->rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), fill_brush);
        } else if ((corners & HUD_CORNER_ALL) == HUD_CORNER_ALL) {
            impl_->rt->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r),
                fill_brush);
        } else {
            ComPtr<ID2D1PathGeometry> geom =
                create_partial_round_rect(ctx_->impl()->d2d_factory.Get(), x, y, w, h, r, corners);
            if (geom) {
                impl_->rt->FillGeometry(geom.Get(), fill_brush);
            }
        }
    }

    if (draw_outline) {
        const float half = outline_width * 0.5f;
        const float ox = x + half;
        const float oy = y + half;
        const float ow = std::max(0.0f, w - outline_width);
        const float oh = std::max(0.0f, h - outline_width);
        const float orad = std::max(0.0f, r - half);
        impl_->brush->SetColor(to_d2d_color(outline));

        if (orad <= 0.0f || corners == HUD_CORNER_NONE) {
            impl_->rt->DrawRectangle(D2D1::RectF(ox, oy, ox + ow, oy + oh), impl_->brush.Get(), outline_width);
        } else if ((corners & HUD_CORNER_ALL) == HUD_CORNER_ALL) {
            impl_->rt->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(ox, oy, ox + ow, oy + oh), orad, orad),
                impl_->brush.Get(),
                outline_width);
        } else {
            ComPtr<ID2D1PathGeometry> geom =
                create_partial_round_rect(ctx_->impl()->d2d_factory.Get(), ox, oy, ow, oh, orad, corners);
            if (geom) {
                impl_->rt->DrawGeometry(geom.Get(), impl_->brush.Get(), outline_width);
            }
        }
    }
}

void HudCanvas::draw_text(float x, float y_baseline, const char* utf8, int len,
                          float font_size, const float rgba[4]) {
    if (!drawing_ || !impl_->rt || !impl_->brush || !has_visible_alpha(rgba)) return;
    ComPtr<IDWriteTextLayout> layout = ctx_->impl()->create_layout(font_flags_, font_size, utf8, len);
    if (!layout) return;

    DWRITE_LINE_METRICS lm{};
    UINT32 line_count = 0;
    float baseline = font_size * 0.8f;
    if (SUCCEEDED(layout->GetLineMetrics(&lm, 1, &line_count)) && line_count > 0) {
        baseline = lm.baseline;
    }

    impl_->brush->SetColor(to_d2d_color(rgba));
    impl_->rt->DrawTextLayout(D2D1::Point2F(x, y_baseline - baseline), layout.Get(), impl_->brush.Get());
}

void HudCanvas::draw_centered_text(float rx, float ry, float rw, float rh,
                                   const char* utf8, int len,
                                   int font_flags, float font_size,
                                   const float rgba[4], float x_offset) {
    if (!drawing_ || !impl_->rt || !impl_->brush || !has_visible_alpha(rgba)) return;
    ComPtr<IDWriteTextLayout> layout = ctx_->impl()->create_layout(font_flags, font_size, utf8, len);
    if (!layout) return;

    DWRITE_TEXT_METRICS tm{};
    if (FAILED(layout->GetMetrics(&tm))) return;

    DWRITE_LINE_METRICS lm{};
    UINT32 line_count = 0;
    float baseline = font_size * 0.8f;
    if (SUCCEEDED(layout->GetLineMetrics(&lm, 1, &line_count)) && line_count > 0) {
        baseline = lm.baseline;
    }

    const float cap_h = font_size * ctx_->impl()->cap_ratio(font_flags);
    const float baseline_y = std::floor(ry + (rh + cap_h) * 0.5f + 0.5f);
    const float draw_y = baseline_y - baseline;
    const float draw_x = std::floor(rx + (rw - tm.width) * 0.5f + 0.5f) + x_offset;

    impl_->brush->SetColor(to_d2d_color(rgba));
    impl_->rt->DrawTextLayout(D2D1::Point2F(draw_x, draw_y), layout.Get(), impl_->brush.Get());
}

} // namespace viewexer
