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
        if (is_float != 0) {
            rgb *= gain;
            rgb = linear_to_srgb(rgb);
        } else if (abs(exposure) > 1e-4f) {
            rgb = linear_to_srgb(srgb_to_linear(rgb) * gain);
        }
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
