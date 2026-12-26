Texture2D<float4> hud_tex : register(t0);
SamplerState hud_sampler  : register(s0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    return hud_tex.Sample(hud_sampler, uv);
}
