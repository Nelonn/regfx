// Analytic rounded-rect shadow / blur mask filter. Local space has its origin at the box
// center; the quad covers a_quad (min.xy, max.zw) in local units.
#define LINE_CAP_BUTT 0
#define LINE_CAP_ROUND 1
#define LINE_CAP_SQUARE 2
#include <sdf_shape.hlsl>

struct VSInput {
    float2 a_position : TEXCOORD0;
    float3 a_transform0 : TEXCOORD1;
    float3 a_transform1 : TEXCOORD2;
    float4 a_quad : TEXCOORD3;
    float4 a_box : TEXCOORD4;          // xy = box half size, z = sigma, w = mode
    float4 a_boxRounding : TEXCOORD5;
    float4 a_shadow : TEXCOORD6;       // xy = shadow center, zw = shadow half size
    float4 a_shadowRounding : TEXCOORD7;
    float4 a_color : TEXCOORD8;        // unpremultiplied
};

[[vk::binding(0, 0)]] cbuffer VertexUBO : register(b0) {
    float4 u_rtMatrix;
    float4 u_maskMatrix0;
    float4 u_maskMatrix1;
};

struct VSOutput {
    float4 position : SV_Position;
    float2 localpos : TEXCOORD0;
    float4 maskuv : TEXCOORD1;
    nointerpolation float4 box : TEXCOORD2;
    nointerpolation float4 box_rounding : TEXCOORD3;
    nointerpolation float4 shadow : TEXCOORD4;
    nointerpolation float4 shadow_rounding : TEXCOORD5;
    nointerpolation float4 color : TEXCOORD6;
    nointerpolation float4 pixel_steps : TEXCOORD7; // LocalPixelSteps
};

VSOutput main(VSInput input) {
    VSOutput output;
    // A select, not a lerp: the corners are a_quad's values bit for bit, so quads that share
    // an edge coordinate (the strips of a hollowed shadow) rasterize without a seam.
    float2 localpos = float2(input.a_position.x > 0.5 ? input.a_quad.z : input.a_quad.x,
                             input.a_position.y > 0.5 ? input.a_quad.w : input.a_quad.y);
    float2 screenpos = float2(
        input.a_transform0.x * localpos.x + input.a_transform0.y * localpos.y + input.a_transform0.z,
        input.a_transform1.x * localpos.x + input.a_transform1.y * localpos.y + input.a_transform1.z);
    output.localpos = localpos;
    output.maskuv.x = screenpos.x * u_maskMatrix0.x + screenpos.y * u_maskMatrix0.y + u_maskMatrix0.z;
    output.maskuv.y = screenpos.x * u_maskMatrix1.x + screenpos.y * u_maskMatrix1.y + u_maskMatrix1.z;
    output.maskuv.zw = float2(u_maskMatrix0.w, u_maskMatrix1.w);
    output.box = input.a_box;
    output.box_rounding = input.a_boxRounding;
    output.shadow = input.a_shadow;
    output.shadow_rounding = input.a_shadowRounding;
    output.color = input.a_color;
    output.pixel_steps = LocalPixelSteps(input.a_transform0, input.a_transform1);
    output.position = float4(screenpos * u_rtMatrix.xy + u_rtMatrix.zw, 0.0, 1.0);
    return output;
}
