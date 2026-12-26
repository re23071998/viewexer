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

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut main(uint id : SV_VertexID) {
    float2 corner = float2((id & 1) ? 1.0f : -1.0f, (id & 2) ? -1.0f : 1.0f);
    VSOut o;
    o.pos = float4(rect_ndc.xy + corner * rect_ndc.zw, 0.0f, 1.0f);
    o.uv  = float2((id & 1) ? 1.0f : 0.0f, (id & 2) ? 1.0f : 0.0f);
    return o;
}
