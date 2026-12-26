#pragma once

#include "color_manager.h"
#include "image.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace viewexer {

struct HudQuadUpload {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    const uint32_t* pixels = nullptr;
};

struct RenderParams {
    int win_w = 1;
    int win_h = 1;
    int img_w = 0;
    int img_h = 0;
    float pan_x = 0.0f;
    float pan_y = 0.0f;
    float zoom = 1.0f;
    float exposure = 0.0f;
    ChannelMode channel = ChannelMode::RGB;
    AlphaBgMode alpha_bg = AlphaBgMode::Black;
    bool premultiplied_alpha = false;
    bool ignore_alpha = false;
    bool is_float_image = false;
    bool is_data_layer = false;
    bool use_ocio = false;
    bool draw_hud = false;
};

class Renderer {
public:
    bool init(HWND hwnd, int width, int height);
    void shutdown();

    void resize(int width, int height);
    bool upload_image(const ImageData& img, size_t layer_index = 0);
    bool update_anim_frame(const ImageData& img, size_t frame_index);
    void clear_image();

    // Compiles (or retrieves from cache) the OCIO HLSL pixel shader & LUT textures.
    bool set_ocio_shader(const OcioGpuShader& shader);
    // Activates an already-compiled shader by cache key without invoking OCIO codegen.
    bool activate_cached_ocio_shader(const std::string& cache_key);
    // Thread-safe background precompilation into the OCIO cache without changing active shader.
    bool precompile_ocio_shader(const OcioGpuShader& shader);
    void clear_ocio_shader();
    bool has_active_ocio_shader() const { return active_ocio_ != nullptr; }

    void upload_hud_quads(const std::vector<HudQuadUpload>& quads);
    void clear_hud();
    void render(const RenderParams& params);

private:
    struct OcioBinding {
        UINT tex_slot = 0;
        UINT sampler_slot = 0;
        bool has_tex_slot = false;
        bool has_sampler_slot = false;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
    };

    struct OcioPipeline {
        Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;
        std::vector<OcioBinding> bindings;
    };

    bool create_render_target();
    bool create_pipelines();

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapchain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> quad_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> image_ps_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> hud_ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;

    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_linear_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_point_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_opaque_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_premul_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> image_tex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> image_srv_;
    bool image_single_channel_ = false;

    struct HudGpuQuad {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    };
    std::vector<HudGpuQuad> hud_quads_;

    mutable std::mutex ocio_mtx_;
    std::unordered_map<std::string, OcioPipeline> ocio_cache_;
    const OcioPipeline* active_ocio_ = nullptr;

    int width_ = 0;
    int height_ = 0;
};

} // namespace viewexer
