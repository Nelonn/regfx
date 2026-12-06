#define SHAPE_RECT 0
#define SHAPE_CIRCLE 1
#define SHAPE_LINE 2

#define LINE_CAP_BUTT 0
#define LINE_CAP_ROUND 1
#define LINE_CAP_SQUARE 2

struct VSInput {
    float2 a_position : TEXCOORD0;
    float3 a_transform0 : TEXCOORD1;
    float3 a_transform1 : TEXCOORD2;
    float2 a_bounds : TEXCOORD3;
    float a_thickness : TEXCOORD4;
    float4 a_rounding : TEXCOORD5;
    float4 a_color : TEXCOORD6;
#ifndef SDF_BORDER
    // Not in the border variant, which has no use for it: an attribute the vertex stage does not
    // read is left out of the layout the shader compiler reports, and the instance would no
    // longer match it on every backend.
    int a_shape : TEXCOORD7;
    float4 a_clip : TEXCOORD8;
#else
    // The locations the layout reports are the attributes in order, and D3D12 binds them by
    // TEXCOORD<location>: without a_shape the indices close up.
    float4 a_clip : TEXCOORD7;
    float4 a_border_color : TEXCOORD8; // sdf_border.vert.hlsl
#endif
};

[[vk::binding(0, 0)]] cbuffer VertexUBO : register(b0) {
    float4 u_rtMatrix;
    float4 u_maskMatrix0;
    float4 u_maskMatrix1;
};

struct VSOutput {
    float4 position : SV_Position;
    float2 centerpos : TEXCOORD0;
    float4 maskuv : TEXCOORD1;
    nointerpolation float2 half_bounds : TEXCOORD2;
    nointerpolation float half_thickness : TEXCOORD3;
    nointerpolation float4 rounding : TEXCOORD4;
    nointerpolation float4 color : TEXCOORD5;
    nointerpolation float4 pixel_steps : TEXCOORD6; // LocalPixelSteps
#ifdef SDF_BORDER
    nointerpolation float4 border_color : TEXCOORD7;
#endif
};

#include <sdf_shape.hlsl>

VSOutput main(VSInput input) {
    VSOutput output;
    // A negative thickness marks the inside part of a split fill (see a_clip).
#ifdef SDF_BORDER
    // The thickness is the width of a border inside the rect: the quad needs no more room.
    float2 geometry_expansion = float2(0.0, 0.0);
#else
    float stroke_width = max(input.a_thickness, 0.0);
    float2 geometry_expansion = float2(stroke_width, stroke_width);
    if (input.a_shape == SHAPE_LINE) {
        geometry_expansion.x = 0.0;
    }
#endif

    // total_local_expansion = (geometry_expansion * scale + 2) / scale
    //                       = geometry_expansion + 2 / scale
    float2 inv_scale = rsqrt(float2(
        dot(float2(input.a_transform0.x, input.a_transform1.x), float2(input.a_transform0.x, input.a_transform1.x)),
        dot(float2(input.a_transform0.y, input.a_transform1.y), float2(input.a_transform0.y, input.a_transform1.y))));
    float2 total_local_expansion = geometry_expansion + 2.0 * inv_scale;
    float2 expanded_bounds = input.a_bounds + total_local_expansion;
    float2 localpos = input.a_position * expanded_bounds;
    localpos -= total_local_expansion * 0.5;
    float2 half_bounds = input.a_bounds * 0.5;
    // The part of the shape this instance covers. A clamp: the parts of one shape get the
    // edges they share bit for bit, so they rasterize without a seam between them. The parts
    // of a fill with a border are drawn by two programs (sdf_border.vert.hlsl for the edge
    // strips): `precise` keeps the compiler from contracting what follows into fused
    // multiply-adds differently in each, which would move a shared edge.
    localpos = clamp(localpos, input.a_clip.xy, input.a_clip.zw);
    precise float2 screenpos = float2(
        input.a_transform0.x * localpos.x + input.a_transform0.y * localpos.y + input.a_transform0.z,
        input.a_transform1.x * localpos.x + input.a_transform1.y * localpos.y + input.a_transform1.z
    );

    output.centerpos = localpos - half_bounds;
    output.maskuv.x = screenpos.x * u_maskMatrix0.x + screenpos.y * u_maskMatrix0.y + u_maskMatrix0.z;
    output.maskuv.y = screenpos.x * u_maskMatrix1.x + screenpos.y * u_maskMatrix1.y + u_maskMatrix1.z;
    output.maskuv.zw = float2(u_maskMatrix0.w, u_maskMatrix1.w);
    output.half_bounds = half_bounds;
    output.half_thickness = input.a_thickness * 0.5;
    output.rounding = input.a_rounding;
    output.color = input.a_color;
    output.pixel_steps = LocalPixelSteps(input.a_transform0, input.a_transform1);
#ifdef SDF_BORDER
    output.border_color = input.a_border_color;
#endif
    precise float2 clippos = screenpos * u_rtMatrix.xy + u_rtMatrix.zw;
    output.position = float4(clippos, 0.0, 1.0);
    return output;
}
