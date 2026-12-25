#include "color_manager.h"
#include "loader.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: viewexer_engine_test <exr_or_image_path> [...]\n");
        return 1;
    }

    viewexer::ColorManager cm;
    if (!cm.init()) {
        std::fprintf(stderr, "FAIL: ColorManager init failed\n");
        return 2;
    }
    std::printf("OCIO config: '%s' | default display='%s' view='%s' (%zu color spaces)\n",
                cm.config_name().c_str(), cm.default_display().c_str(),
                cm.default_view().c_str(), cm.color_spaces().size());

    for (int i = 1; i < argc; ++i) {
        const std::filesystem::path p(argv[i]);
        const auto t0 = std::chrono::steady_clock::now();
        auto res = viewexer::load_image_file(p);
        const auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        if (!res.image) {
            std::fprintf(stderr, "FAIL [%s]: %s\n", p.filename().string().c_str(), res.error.c_str());
            return 3;
        }

        const auto& img = *res.image;
        const std::string auto_cs = cm.resolve_auto_input_space(img);
        std::printf("\n[%s]\n  %dx%d %s/%s (%d-bit, %d ch) | %.1f ms | RAM=%.1f MiB | layers=%zu\n",
                    p.filename().string().c_str(), img.width, img.height,
                    img.format_name.c_str(), img.compression_name.c_str(),
                    img.bit_depth, img.source_channels, ms,
                    static_cast<double>(img.memory_bytes()) / (1024.0 * 1024.0),
                    img.layer_count());
        std::printf("  detected_cs='%s' | ocio_auto_in='%s'\n",
                    img.detected_colorspace.c_str(), auto_cs.c_str());

        for (size_t l = 0; l < img.layer_count(); ++l) {
            const auto* layer = img.get_layer(l);
            float px[4]{};
            img.sample_pixel(img.width / 2, img.height / 2, l, px);
            std::printf("  layer[%zu]: %-12s is_data=%d center_px=(%.4f, %.4f, %.4f, %.4f)\n",
                        l, layer ? layer->name.c_str() : "RGBA",
                        (layer && layer->is_data) ? 1 : 0, px[0], px[1], px[2], px[3]);
        }

        auto shader = cm.build_gpu_shader(auto_cs, cm.default_display(), cm.default_view());
        if (!shader.valid()) {
            std::fprintf(stderr, "FAIL: OCIO shader build failed for '%s'\n", auto_cs.c_str());
            return 4;
        }
        std::string test_hlsl =
            "Texture2D<float4> src_tex : register(t0);\n"
            "SamplerState src_sampler : register(s0);\n"
            + shader.hlsl_code +
            "\nfloat4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
            "    return OCIODisplay(src_tex.Sample(src_sampler, uv));\n"
            "}\n";
        Microsoft::WRL::ComPtr<ID3DBlob> blob, errs;
        HRESULT hr = D3DCompile(test_hlsl.c_str(), test_hlsl.size(), nullptr, nullptr, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &errs);
        if (FAILED(hr)) {
            std::fprintf(stderr, "FAIL: D3DCompile failed for '%s':\n%s\n",
                         auto_cs.c_str(),
                         errs ? static_cast<const char*>(errs->GetBufferPointer()) : "");
            return 5;
        }
        std::printf("  OCIO HLSL OK (%zu LUTs, %zu bytes bytecode)\n",
                    shader.textures.size(), blob->GetBufferSize());
    }

    std::printf("\nALL REAL-TEXTURE TESTS PASSED\n");
    return 0;
}
