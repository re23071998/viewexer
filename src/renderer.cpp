#include "renderer.h"

#include "hud_ps_bc.h"
#include "image_ps_bc.h"
#include "quad_vs_bc.h"

#include <Imath/half.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace viewexer {

namespace {

struct alignas(16) ImageCB {
    float rect_ndc[4];     // xy = center in NDC, zw = half-size in NDC
    float win_size[2];     // window width, height in pixels
    float exposure;        // EV
    int32_t channel_mode;  // 0=RGB, 1=R, 2=G, 3=B, 4=A
    int32_t alpha_bg;      // 0=checker, 1=black, 2=gray, 3=white
    int32_t premult;       // 0=straight, 1=premultiplied
    int32_t is_float;      // 1 if linear float texture
    int32_t flags;         // bit 0: is_data_layer, bit 1: is_single_channel, bit 2: ignore_alpha
};

constexpr const char* kImagePSPrefix = R"hlsl(
Texture2D<float4> src_tex : register(t0);
SamplerState src_sampler  : register(s0);

cbuffer Params : register(b0) {
    float4 rect_ndc;
    float2 win_size;
    float exposure;
    int channel_mode;
    int alpha_bg;
    int premult;
    int is_float;
    int flags;
};
)hlsl";

constexpr const char* kImagePSBody = R"hlsl(
float3 srgb_to_linear(float3 c) {
    float3 lo = c / 12.92f;
    float3 hi = pow(max((c + 0.055f) / 1.055f, 0.0f), 2.4f);
    return (c <= 0.04045f) ? lo : hi;
}

float3 linear_to_srgb(float3 c) {
    c = max(c, 0.0f);
    float3 lo = c * 12.92f;
    float3 hi = 1.055f * pow(c, 1.0f / 2.4f) - 0.055f;
    return (c <= 0.0031308f) ? lo : hi;
}

float3 bg_color(float2 pixel_pos) {
    if (alpha_bg == 1) return float3(0.0f, 0.0f, 0.0f);
    if (alpha_bg == 2) return float3(0.18f, 0.18f, 0.18f);
    if (alpha_bg == 3) return float3(1.0f, 1.0f, 1.0f);
    int2 cell = int2(floor(pixel_pos / 12.0f));
    bool even = ((cell.x + cell.y) & 1) == 0;
    return even ? float3(0.14f, 0.14f, 0.15f) : float3(0.20f, 0.20f, 0.22f);
}

float dither_noise(float2 p) {
    float3 magic = float3(0.06711056f, 0.00583715f, 52.9829189f);
    float v = frac(magic.z * frac(dot(p, magic.xy)));
    return (v - 0.5f) / 255.0f;
}

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float4 tex = src_tex.Sample(src_sampler, uv);
    bool is_data_layer = (flags & 1) != 0;
    bool is_single_ch  = (flags & 2) != 0;
    bool ignore_alpha  = (flags & 4) != 0;
    float3 rgb = is_single_ch ? tex.rrr : tex.rgb;
    float a = is_single_ch ? 1.0f : saturate(tex.a);

    if (channel_mode == 4) {
        return float4(a, a, a, 1.0f);
    }

    if (!is_data_layer) {
        float gain = exp2(exposure);
#ifdef VIEWEXER_USE_OCIO
        if (is_float != 0) {
            rgb *= gain;
        } else if (abs(exposure) > 1e-4f) {
            rgb = linear_to_srgb(srgb_to_linear(rgb) * gain);
        }
        rgb = OCIODisplay(float4(rgb, a)).rgb;
#else
        if (is_float != 0) {
            rgb *= gain;
            rgb = linear_to_srgb(rgb);
        } else if (abs(exposure) > 1e-4f) {
            rgb = linear_to_srgb(srgb_to_linear(rgb) * gain);
        }
#endif
    }

    if (channel_mode == 1) return float4(rgb.r, rgb.r, rgb.r, 1.0f);
    if (channel_mode == 2) return float4(rgb.g, rgb.g, rgb.g, 1.0f);
    if (channel_mode == 3) return float4(rgb.b, rgb.b, rgb.b, 1.0f);

    float3 out_rgb = rgb;
    if (!ignore_alpha) {
        float3 bg = bg_color(pos.xy);
        out_rgb = (premult != 0) ? (rgb + bg * (1.0f - a)) : lerp(bg, rgb, a);
    }
    out_rgb = saturate(out_rgb + dither_noise(pos.xy));
    return float4(out_rgb, 1.0f);
}
)hlsl";

ComPtr<ID3DBlob> compile_shader(const char* src, size_t len, const char* target,
                                const D3D_SHADER_MACRO* macros = nullptr) {
    ComPtr<ID3DBlob> bytecode;
    ComPtr<ID3DBlob> errors;
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    HRESULT hr = D3DCompile(
        src, len, nullptr, macros, nullptr,
        "main", target, flags, 0, &bytecode, &errors);
    if (FAILED(hr)) {
        return nullptr;
    }
    return bytecode;
}

} // namespace

bool Renderer::init(HWND hwnd, int width, int height) {
    width_ = std::max(width, 1);
    height_ = std::max(height, 1);

    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, _countof(levels), D3D11_SDK_VERSION,
        &device_, nullptr, &ctx_);
    if (FAILED(hr)) {
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            levels, _countof(levels), D3D11_SDK_VERSION,
            &device_, nullptr, &ctx_);
        if (FAILED(hr)) return false;
    }

    ComPtr<IDXGIDevice> dxgi_dev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(device_.As(&dxgi_dev)) ||
        FAILED(dxgi_dev->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = static_cast<UINT>(width_);
    scd.Height = static_cast<UINT>(height_);
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    if (FAILED(factory->CreateSwapChainForHwnd(device_.Get(), hwnd, &scd, nullptr, nullptr, &swapchain_))) {
        return false;
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    if (!create_render_target() || !create_pipelines()) {
        return false;
    }
    return true;
}

void Renderer::shutdown() {
    {
        std::lock_guard<std::mutex> lock(ocio_mtx_);
        active_ocio_ = nullptr;
        ocio_cache_.clear();
    }
    image_srv_.Reset();
    image_tex_.Reset();
    hud_quads_.clear();
    rtv_.Reset();
    swapchain_.Reset();
    ctx_.Reset();
    device_.Reset();
}

bool Renderer::create_render_target() {
    rtv_.Reset();
    ComPtr<ID3D11Texture2D> backbuffer;
    if (FAILED(swapchain_->GetBuffer(0, IID_PPV_ARGS(&backbuffer)))) {
        return false;
    }
    return SUCCEEDED(device_->CreateRenderTargetView(backbuffer.Get(), nullptr, &rtv_));
}

bool Renderer::create_pipelines() {
    if (FAILED(device_->CreateVertexShader(g_quad_vs_bc, sizeof(g_quad_vs_bc), nullptr, &quad_vs_))) return false;
    if (FAILED(device_->CreatePixelShader(g_image_ps_bc, sizeof(g_image_ps_bc), nullptr, &image_ps_))) return false;
    if (FAILED(device_->CreatePixelShader(g_hud_ps_bc, sizeof(g_hud_ps_bc), nullptr, &hud_ps_))) return false;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(ImageCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_))) return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&sd, &sampler_linear_))) return false;

    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(device_->CreateSamplerState(&sd, &sampler_point_))) return false;

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = FALSE;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&bd, &blend_opaque_))) return false;

    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    if (FAILED(device_->CreateBlendState(&bd, &blend_premul_))) return false;

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    if (FAILED(device_->CreateRasterizerState(&rd, &rasterizer_))) return false;

    return true;
}

void Renderer::resize(int width, int height) {
    width = std::max(width, 1);
    height = std::max(height, 1);
    if (width == width_ && height == height_) return;
    width_ = width;
    height_ = height;

    if (!swapchain_) return;
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    rtv_.Reset();
    swapchain_->ResizeBuffers(0, static_cast<UINT>(width_), static_cast<UINT>(height_), DXGI_FORMAT_UNKNOWN, 0);
    create_render_target();
}

bool Renderer::upload_image(const ImageData& img, size_t layer_index) {
    if (!device_ || !img.valid()) return false;

    image_srv_.Reset();
    image_tex_.Reset();

    DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    UINT row_pitch = static_cast<UINT>(img.width) * 4u;
    const void* pixels = nullptr;
    std::vector<uint16_t> temp_half;
    image_single_channel_ = false;

    if (img.is_float) {
        const auto* layer = img.get_layer(layer_index);
        if (!layer || !layer->valid()) return false;
        image_single_channel_ = (layer->pixel_channels == 1);

        if (layer->pixel_channels == 1) {
            if (layer->is_half) {
                fmt = DXGI_FORMAT_R16_FLOAT;
                row_pitch = static_cast<UINT>(img.width) * 2u;
                pixels = layer->half_rgba.data();
            } else {
                fmt = DXGI_FORMAT_R32_FLOAT;
                row_pitch = static_cast<UINT>(img.width) * 4u;
                pixels = layer->float_rgba.data();
            }
        } else if (layer->is_half) {
            fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
            row_pitch = static_cast<UINT>(img.width) * 8u;
            pixels = layer->half_rgba.data();
        } else {
            const uint64_t total_bytes =
                static_cast<uint64_t>(img.width) * static_cast<uint64_t>(img.height) * 16ULL;
            // DX11 single-resource limit is 2048 MiB; downconvert huge 16K RGBA32F to RGBA16F
            // for GPU upload while keeping full float32 in CPU RAM for exact pixel inspection.
            if (total_bytes > 1536ULL * 1024ULL * 1024ULL) {
                temp_half.resize(layer->float_rgba.size());
                for (size_t i = 0; i < layer->float_rgba.size(); ++i) {
                    temp_half[i] = Imath::half(layer->float_rgba[i]).bits();
                }
                fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
                row_pitch = static_cast<UINT>(img.width) * 8u;
                pixels = temp_half.data();
            } else {
                fmt = DXGI_FORMAT_R32G32B32A32_FLOAT;
                row_pitch = static_cast<UINT>(img.width) * 16u;
                pixels = layer->float_rgba.data();
            }
        }
    } else if (img.is_animated()) {
        const size_t fi = layer_index < img.frames.size() ? layer_index : 0;
        pixels = img.frames[fi].u8_rgba.data();
    } else {
        pixels = img.u8_rgba.data();
    }

    // Avoid generating full mip chain if mipmapped size would exceed ~1.5 GiB VRAM.
    const uint64_t gpu_bytes = static_cast<uint64_t>(row_pitch) * static_cast<uint64_t>(img.height);
    const bool want_mips = (gpu_bytes <= 1024ULL * 1024ULL * 1024ULL);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(img.width);
    td.Height = static_cast<UINT>(img.height);
    td.MipLevels = want_mips ? 0 : 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = want_mips ? (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET)
                             : D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = want_mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;

    if (!want_mips || FAILED(device_->CreateTexture2D(&td, nullptr, &image_tex_))) {
        td.MipLevels = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = 0;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = pixels;
        init.SysMemPitch = row_pitch;
        if (FAILED(device_->CreateTexture2D(&td, &init, &image_tex_))) {
            return false;
        }
        return SUCCEEDED(device_->CreateShaderResourceView(image_tex_.Get(), nullptr, &image_srv_));
    }

    ctx_->UpdateSubresource(image_tex_.Get(), 0, nullptr, pixels, row_pitch, 0);

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = fmt;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MipLevels = static_cast<UINT>(-1);
    srvd.Texture2D.MostDetailedMip = 0;
    if (FAILED(device_->CreateShaderResourceView(image_tex_.Get(), &srvd, &image_srv_))) {
        return false;
    }

    ctx_->GenerateMips(image_srv_.Get());
    return true;
}

bool Renderer::update_anim_frame(const ImageData& img, size_t frame_index) {
    if (!ctx_ || !image_tex_ || !image_srv_ || !img.is_animated()) return false;
    const size_t fi = frame_index < img.frames.size() ? frame_index : 0;
    const UINT row_pitch = static_cast<UINT>(img.width) * 4u;
    ctx_->UpdateSubresource(image_tex_.Get(), 0, nullptr, img.frames[fi].u8_rgba.data(), row_pitch, 0);
    ctx_->GenerateMips(image_srv_.Get());
    return true;
}

void Renderer::clear_image() {
    image_srv_.Reset();
    image_tex_.Reset();
}

bool Renderer::precompile_ocio_shader(const OcioGpuShader& shader) {
    if (!device_ || !shader.valid()) return false;

    {
        std::lock_guard<std::mutex> lock(ocio_mtx_);
        if (ocio_cache_.find(shader.cache_key) != ocio_cache_.end()) {
            return true;
        }
    }

    const std::string full_src =
        std::string(kImagePSPrefix) + "\n" + shader.hlsl_code + "\n" + kImagePSBody;
    const D3D_SHADER_MACRO macros[] = {{"VIEWEXER_USE_OCIO", "1"}, {nullptr, nullptr}};
    auto blob = compile_shader(full_src.c_str(), full_src.size(), "ps_5_0", macros);
    if (!blob) return false;

    OcioPipeline pipe;
    if (FAILED(device_->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &pipe.ps))) {
        return false;
    }

    ComPtr<ID3D11ShaderReflection> refl;
    if (FAILED(D3DReflect(blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&refl)))) {
        return false;
    }

    for (const auto& td : shader.textures) {
        OcioBinding b;
        D3D11_SHADER_INPUT_BIND_DESC desc{};
        if (!td.tex_name.empty() && SUCCEEDED(refl->GetResourceBindingDescByName(td.tex_name.c_str(), &desc))) {
            b.tex_slot = desc.BindPoint;
            b.has_tex_slot = true;
        }
        if (!td.sampler_name.empty() && SUCCEEDED(refl->GetResourceBindingDescByName(td.sampler_name.c_str(), &desc))) {
            b.sampler_slot = desc.BindPoint;
            b.has_sampler_slot = true;
        }
        if (!b.has_tex_slot && !b.has_sampler_slot) continue;

        const DXGI_FORMAT fmt = td.is_rgb ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32_FLOAT;
        const UINT px_bytes = td.is_rgb ? 16u : 4u;

        if (td.dims == 3) {
            D3D11_TEXTURE3D_DESC t3{};
            t3.Width = static_cast<UINT>(td.width);
            t3.Height = static_cast<UINT>(td.height);
            t3.Depth = static_cast<UINT>(td.depth);
            t3.MipLevels = 1;
            t3.Format = fmt;
            t3.Usage = D3D11_USAGE_IMMUTABLE;
            t3.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = td.data.data();
            init.SysMemPitch = static_cast<UINT>(td.width) * px_bytes;
            init.SysMemSlicePitch = init.SysMemPitch * static_cast<UINT>(td.height);

            ComPtr<ID3D11Texture3D> tex;
            if (FAILED(device_->CreateTexture3D(&t3, &init, &tex))) continue;
            if (FAILED(device_->CreateShaderResourceView(tex.Get(), nullptr, &b.srv))) continue;
        } else if (td.dims == 1) {
            D3D11_TEXTURE1D_DESC t1{};
            t1.Width = static_cast<UINT>(td.width);
            t1.MipLevels = 1;
            t1.ArraySize = 1;
            t1.Format = fmt;
            t1.Usage = D3D11_USAGE_IMMUTABLE;
            t1.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = td.data.data();

            ComPtr<ID3D11Texture1D> tex;
            if (FAILED(device_->CreateTexture1D(&t1, &init, &tex))) continue;
            if (FAILED(device_->CreateShaderResourceView(tex.Get(), nullptr, &b.srv))) continue;
        } else {
            D3D11_TEXTURE2D_DESC t2{};
            t2.Width = static_cast<UINT>(td.width);
            t2.Height = static_cast<UINT>(td.height);
            t2.MipLevels = 1;
            t2.ArraySize = 1;
            t2.Format = fmt;
            t2.SampleDesc.Count = 1;
            t2.Usage = D3D11_USAGE_IMMUTABLE;
            t2.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = td.data.data();
            init.SysMemPitch = static_cast<UINT>(td.width) * px_bytes;

            ComPtr<ID3D11Texture2D> tex;
            if (FAILED(device_->CreateTexture2D(&t2, &init, &tex))) continue;
            if (FAILED(device_->CreateShaderResourceView(tex.Get(), nullptr, &b.srv))) continue;
        }

        b.sampler = td.linear_interp ? sampler_linear_ : sampler_point_;
        pipe.bindings.push_back(std::move(b));
    }

    std::lock_guard<std::mutex> lock(ocio_mtx_);
    ocio_cache_.emplace(shader.cache_key, std::move(pipe));
    return true;
}

bool Renderer::activate_cached_ocio_shader(const std::string& cache_key) {
    if (cache_key.empty()) return false;
    std::lock_guard<std::mutex> lock(ocio_mtx_);
    auto it = ocio_cache_.find(cache_key);
    if (it == ocio_cache_.end()) return false;
    active_ocio_ = &it->second;
    return true;
}

bool Renderer::set_ocio_shader(const OcioGpuShader& shader) {
    if (!device_ || !shader.valid()) {
        std::lock_guard<std::mutex> lock(ocio_mtx_);
        active_ocio_ = nullptr;
        return false;
    }

    if (!precompile_ocio_shader(shader)) {
        std::lock_guard<std::mutex> lock(ocio_mtx_);
        active_ocio_ = nullptr;
        return false;
    }

    std::lock_guard<std::mutex> lock(ocio_mtx_);
    auto it = ocio_cache_.find(shader.cache_key);
    active_ocio_ = (it != ocio_cache_.end()) ? &it->second : nullptr;
    return active_ocio_ != nullptr;
}

void Renderer::clear_ocio_shader() {
    std::lock_guard<std::mutex> lock(ocio_mtx_);
    active_ocio_ = nullptr;
}

void Renderer::clear_hud() {
    hud_quads_.clear();
}

void Renderer::upload_hud_quads(const std::vector<HudQuadUpload>& quads) {
    if (!device_) return;
    hud_quads_.resize(quads.size());

    for (size_t i = 0; i < quads.size(); ++i) {
        const auto& src = quads[i];
        auto& dst = hud_quads_[i];
        dst.x = src.x;
        dst.y = src.y;
        if (!src.pixels || src.w <= 0 || src.h <= 0) {
            dst.w = 0;
            dst.h = 0;
            dst.srv.Reset();
            dst.tex.Reset();
            continue;
        }
        if (!dst.tex || src.w != dst.w || src.h != dst.h) {
            dst.srv.Reset();
            dst.tex.Reset();
            dst.w = src.w;
            dst.h = src.h;

            D3D11_TEXTURE2D_DESC td{};
            td.Width = static_cast<UINT>(src.w);
            td.Height = static_cast<UINT>(src.h);
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device_->CreateTexture2D(&td, nullptr, &dst.tex)) ||
                FAILED(device_->CreateShaderResourceView(dst.tex.Get(), nullptr, &dst.srv))) {
                dst.w = 0;
                dst.h = 0;
                continue;
            }
        }
        ctx_->UpdateSubresource(dst.tex.Get(), 0, nullptr, src.pixels, static_cast<UINT>(src.w) * 4u, 0);
    }
}

void Renderer::render(const RenderParams& params) {
    if (!ctx_ || !rtv_) return;

    const float clear_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    ctx_->ClearRenderTargetView(rtv_.Get(), clear_color);
    ctx_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(width_);
    vp.Height = static_cast<float>(height_);
    vp.MaxDepth = 1.0f;
    ctx_->RSSetViewports(1, &vp);
    ctx_->RSSetState(rasterizer_.Get());
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx_->VSSetShader(quad_vs_.Get(), nullptr, 0);
    ctx_->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());

    auto write_cb = [&](const ImageCB& data) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx_->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, &data, sizeof(data));
            ctx_->Unmap(cb_.Get(), 0);
        }
    };

    // 1. Draw image quad
    if (image_srv_ && params.img_w > 0 && params.img_h > 0) {
        const float win_w = static_cast<float>(std::max(params.win_w, 1));
        const float win_h = static_cast<float>(std::max(params.win_h, 1));
        const float disp_w = static_cast<float>(params.img_w) * params.zoom;
        const float disp_h = static_cast<float>(params.img_h) * params.zoom;

        ImageCB cb{};
        cb.rect_ndc[0] = (params.pan_x * 2.0f) / win_w;
        cb.rect_ndc[1] = -(params.pan_y * 2.0f) / win_h;
        cb.rect_ndc[2] = disp_w / win_w;
        cb.rect_ndc[3] = disp_h / win_h;
        cb.win_size[0] = win_w;
        cb.win_size[1] = win_h;
        cb.exposure = params.exposure;
        cb.channel_mode = static_cast<int32_t>(params.channel);
        cb.alpha_bg = static_cast<int32_t>(params.alpha_bg);
        cb.premult = params.premultiplied_alpha ? 1 : 0;
        cb.is_float = params.is_float_image ? 1 : 0;
        cb.flags = (params.is_data_layer ? 1 : 0) |
                   (image_single_channel_ ? 2 : 0) |
                   (params.ignore_alpha ? 4 : 0);
        write_cb(cb);

        ID3D11SamplerState* sampler = (params.zoom >= 4.0f) ? sampler_point_.Get() : sampler_linear_.Get();
        ctx_->OMSetBlendState(blend_opaque_.Get(), nullptr, 0xFFFFFFFF);
        ctx_->PSSetShaderResources(0, 1, image_srv_.GetAddressOf());
        ctx_->PSSetSamplers(0, 1, &sampler);

        const OcioPipeline* ocio_pipe = nullptr;
        if (params.use_ocio && !params.is_data_layer) {
            std::lock_guard<std::mutex> lock(ocio_mtx_);
            ocio_pipe = active_ocio_;
        }
        const bool bind_ocio = (ocio_pipe && ocio_pipe->ps);
        if (bind_ocio) {
            ctx_->PSSetShader(ocio_pipe->ps.Get(), nullptr, 0);
            for (const auto& b : ocio_pipe->bindings) {
                if (b.has_tex_slot && b.srv) {
                    ctx_->PSSetShaderResources(b.tex_slot, 1, b.srv.GetAddressOf());
                }
                if (b.has_sampler_slot && b.sampler) {
                    ctx_->PSSetSamplers(b.sampler_slot, 1, b.sampler.GetAddressOf());
                }
            }
        } else {
            ctx_->PSSetShader(image_ps_.Get(), nullptr, 0);
        }

        ctx_->Draw(4, 0);

        if (bind_ocio) {
            ID3D11ShaderResourceView* null_srv = nullptr;
            for (const auto& b : ocio_pipe->bindings) {
                if (b.has_tex_slot) {
                    ctx_->PSSetShaderResources(b.tex_slot, 1, &null_srv);
                }
            }
        }
    }

    // 2. Draw transparent HUD overlay quads
    if (params.draw_hud && !hud_quads_.empty()) {
        const float win_w = static_cast<float>(std::max(width_, 1));
        const float win_h = static_cast<float>(std::max(height_, 1));
        ID3D11SamplerState* sampler = sampler_point_.Get();
        ctx_->OMSetBlendState(blend_premul_.Get(), nullptr, 0xFFFFFFFF);
        ctx_->PSSetShader(hud_ps_.Get(), nullptr, 0);
        ctx_->PSSetSamplers(0, 1, &sampler);

        for (const auto& q : hud_quads_) {
            if (!q.srv || q.w <= 0 || q.h <= 0) continue;
            const float cx_px = static_cast<float>(q.x) + static_cast<float>(q.w) * 0.5f;
            const float cy_px = static_cast<float>(q.y) + static_cast<float>(q.h) * 0.5f;
            ImageCB cb{};
            cb.rect_ndc[0] = (cx_px / win_w) * 2.0f - 1.0f;
            cb.rect_ndc[1] = 1.0f - (cy_px / win_h) * 2.0f;
            cb.rect_ndc[2] = static_cast<float>(q.w) / win_w;
            cb.rect_ndc[3] = static_cast<float>(q.h) / win_h;
            cb.win_size[0] = win_w;
            cb.win_size[1] = win_h;
            write_cb(cb);

            ctx_->PSSetShaderResources(0, 1, q.srv.GetAddressOf());
            ctx_->Draw(4, 0);
        }
    }

    ID3D11ShaderResourceView* null_srv = nullptr;
    ctx_->PSSetShaderResources(0, 1, &null_srv);

    swapchain_->Present(1, 0);
}

} // namespace viewexer
