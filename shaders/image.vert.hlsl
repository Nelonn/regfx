// Instanced textured quad: images, layer composites, backdrops. The quad covers the local
// rect [0, a_bounds] grown by one device pixel for the anti-aliased (rounded) edge.

struct VSInput {
    float2 a_position : TEXCOORD0;
    float3 a_transform0 : TEXCOORD1;
    float3 a_transform1 : TEXCOORD2;
    float2 a_bounds : TEXCOORD3;
    float4 a_rounding : TEXCOORD4;
    float3 a_uvMatrix0 : TEXCOORD5;
    float3 a_uvMatrix1 : TEXCOORD6;
    float4 a_clamp : TEXCOORD7;
    float4 a_color : TEXCOORD8;
    float4 a_clip : TEXCOORD9;
};

[[vk::binding(0, 0)]] cbuffer VertexUBO : register(b0) {
    float4 u_rtMatrix;
    float4 u_maskMatrix0;
    float4 u_maskMatrix1;
};

struct VSOutput {
    float4 position : SV_Position;
    float2 centerpos : TEXCOORD0;
    float2 texuv : TEXCOORD1;
    float4 maskuv : TEXCOORD2;
    float2 devicepos : TEXCOORD3;
    nointerpolation float2 half_bounds : TEXCOORD4;
    nointerpolation float4 rounding : TEXCOORD5;
    nointerpolation float4 clamp_rect : TEXCOORD6;
    nointerpolation float4 color : TEXCOORD7;
    nointerpolation float4 pixel_steps : TEXCOORD8; // LocalPixelSteps
};

#define LINE_CAP_BUTT 0
#define LINE_CAP_ROUND 1
#define LINE_CAP_SQUARE 2
#include <sdf_shape.hlsl>

VSOutput main(VSInput input) {
    VSOutput output;
    float2 inv_scale = rsqrt(max(float2(
        dot(float2(input.a_transform0.x, input.a_transform1.x), float2(input.a_transform0.x, input.a_transform1.x)),
        dot(float2(input.a_transform0.y, input.a_transform1.y), float2(input.a_transform0.y, input.a_transform1.y))), 1e-12));
    float2 grow = 2.0 * inv_scale;
    float2 localpos = input.a_position * (input.a_bounds + grow) - grow * 0.5;
    // The part of the rect this instance covers. A clamp: the parts of one picture get the
    // edges they share bit for bit, so they rasterize without a seam between them.
    localpos = clamp(localpos, input.a_clip.xy, input.a_clip.zw);
    float2 screenpos = float2(
        input.a_transform0.x * localpos.x + input.a_transform0.y * localpos.y + input.a_transform0.z,
        input.a_transform1.x * localpos.x + input.a_transform1.y * localpos.y + input.a_transform1.z);

    output.half_bounds = input.a_bounds * 0.5;
    output.centerpos = localpos - output.half_bounds;
    output.texuv = float2(
        dot(input.a_uvMatrix0, float3(localpos, 1.0)),
        dot(input.a_uvMatrix1, float3(localpos, 1.0)));
    output.maskuv.x = screenpos.x * u_maskMatrix0.x + screenpos.y * u_maskMatrix0.y + u_maskMatrix0.z;
    output.maskuv.y = screenpos.x * u_maskMatrix1.x + screenpos.y * u_maskMatrix1.y + u_maskMatrix1.z;
    output.maskuv.zw = float2(u_maskMatrix0.w, u_maskMatrix1.w);
    output.devicepos = screenpos;
    output.rounding = input.a_rounding;
    output.clamp_rect = input.a_clamp;
    output.color = input.a_color;
    output.pixel_steps = LocalPixelSteps(input.a_transform0, input.a_transform1);
    output.position = float4(screenpos * u_rtMatrix.xy + u_rtMatrix.zw, 0.0, 1.0);
    return output;
}
