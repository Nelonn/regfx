// Path rasterizer, vertex stage: one instanced quad per tile (or per run of fully covered
// tiles). Instances are in device pixels; see src/path_raster.hpp for the whole scheme.

struct VSInput {
    float2 a_position : TEXCOORD0;
    int4 a_rect : TEXCOORD1;    // x, y, size, backdrop; size = w | h << 16 | tile x << 21 | tile y << 26
    uint2 a_segs : TEXCOORD2;   // first segment, count | (even-odd << 31)
    float4 a_color : TEXCOORD3;
};

[[vk::binding(0, 0)]] cbuffer VertexUBO : register(b0) {
    float4 u_rtMatrix;
    float4 u_maskMatrix0;
    float4 u_maskMatrix1;
    float4 u_fillMatrix0;   // device -> gradient / texture space
    float4 u_fillMatrix1;
};

struct VSOutput {
    float4 position : SV_Position;
    float2 tilepos : TEXCOORD0;
    float4 maskuv : TEXCOORD1;
    float2 fillpos : TEXCOORD2;
    nointerpolation float4 color : TEXCOORD3;
    nointerpolation int3 data : TEXCOORD4;   // first segment, count | flags, backdrop
};

VSOutput main(VSInput input) {
    VSOutput output;
    // The quad may be a part of its tile: (tile x, tile y) is where it starts inside it.
    int size = input.a_rect.z;
    float2 quad = input.a_position * float2(float(size & 0xFFFF), float((size >> 16) & 31));
    float2 screenpos = float2(float(input.a_rect.x), float(input.a_rect.y)) + quad;

    output.tilepos = quad + float2(float((size >> 21) & 31), float((size >> 26) & 31));
    output.maskuv.x = screenpos.x * u_maskMatrix0.x + screenpos.y * u_maskMatrix0.y + u_maskMatrix0.z;
    output.maskuv.y = screenpos.x * u_maskMatrix1.x + screenpos.y * u_maskMatrix1.y + u_maskMatrix1.z;
    output.maskuv.zw = float2(u_maskMatrix0.w, u_maskMatrix1.w);
    output.fillpos.x = screenpos.x * u_fillMatrix0.x + screenpos.y * u_fillMatrix0.y + u_fillMatrix0.z;
    output.fillpos.y = screenpos.x * u_fillMatrix1.x + screenpos.y * u_fillMatrix1.y + u_fillMatrix1.z;
    output.color = input.a_color;
    output.data = int3(int(input.a_segs.x), int(input.a_segs.y), input.a_rect.w);
    output.position = float4(screenpos * u_rtMatrix.xy + u_rtMatrix.zw, 0.0, 1.0);
    return output;
}
