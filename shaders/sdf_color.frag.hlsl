#include <dithering.hlsl>

#define FM_SOLID 0
#define FM_LINEAR 1
#define FM_RADIAL 2

#define SHAPE_RECT 0
#define SHAPE_CIRCLE 1
#define SHAPE_LINE 2

#define LINE_CAP_BUTT 0
#define LINE_CAP_ROUND 1
#define LINE_CAP_SQUARE 2

#include <sdf_shape.hlsl>
#include <clip_mask.hlsl>
#include <sdf_fill.hlsl>
#ifdef SDF_DUAL_SOURCE
#include <color.hlsl>
#endif

[[vk::binding(1, 0)]] cbuffer FragmentUBO : register(b0) {
    uint u_fillMode;
    uint u_blendMode;
    bool u_useMask;
    float u_ditherScale;
    int u_pdBlendMode;  // regfx::BlendMode, only read by the dual-source variant
    float4 u_gradientData;
    float4 u_gradientColor; // FM_LUT: ramp u = t * x + y, v = z
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> s_mask : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState s_mask_sampler : register(s0);
// Gradient ramps (FM_LUT), one gradient a row.
[[vk::binding(3, 0), vk::combinedImageSampler]] Texture2D<float4> s_lut : register(t1);
[[vk::binding(3, 0), vk::combinedImageSampler]] SamplerState s_lut_sampler : register(s1);

struct PSInput {
    float4 position : SV_Position;
    float2 centerpos : TEXCOORD0;
    float4 maskuv : TEXCOORD1;
    nointerpolation float2 half_bounds : TEXCOORD2;
    nointerpolation float half_thickness : TEXCOORD3;
    nointerpolation float4 rounding : TEXCOORD4;
    nointerpolation float4 color : TEXCOORD5;
    nointerpolation float4 pixel_steps : TEXCOORD6; // LocalPixelSteps
#ifdef SDF_BORDER
    nointerpolation float4 border_color : TEXCOORD7; // unpremultiplied
#endif
};

#ifdef SDF_DUAL_SOURCE
// One-pass coverage-sensitive blending: see dualSourceFactor in color.hlsl.
struct PSOutput {
    // Both are color 0 of the one attachment: the second is its dual-source index, which
    // SPIR-V (and from it GLSL and MSL) has to be told; in D3D SV_Target1 says it already.
    [[vk::location(0), vk::index(0)]] float4 color : SV_Target0;
    [[vk::location(0), vk::index(1)]] float4 blend : SV_Target1;
};

PSOutput main(PSInput input) {
#else
float4 main(PSInput input) : SV_Target0 {
#endif
    float mask_value = 1.0;
    if (u_useMask) {
        mask_value = s_mask.SampleLevel(s_mask_sampler, ClipMaskUV(input.maskuv), 0.0).r;
#ifndef SDF_DUAL_SOURCE
        // A discard would also drop the second output, so the dual-source variant keeps going.
        if (mask_value < 0.001) discard;
#endif
    }

    float2 p = input.centerpos;

#ifdef SDF_BORDER
    // A fill with its border (sdf_border.frag.hlsl): the border is half_thickness * 2 wide and
    // lies inside the rect, as a stroke does. Never the inside part of a split fill.
    float outer_coverage;
    float inner_coverage;
    RoundedRectFillBorderCoverage(p, input.half_bounds, input.rounding, 2.0 * input.half_thickness, input.pixel_steps,
                                  outer_coverage, inner_coverage);
#else
    float shape_coverage = 1.0;
    // The inside part of a split fill (a negative thickness): the same for every pixel of the
    // primitive, so the branch is free, and none of the coverage maths is run where its result
    // is known.
    [branch] if (input.half_thickness >= 0.0) {
        const float4 steps = input.pixel_steps;
        [branch] if (input.half_thickness > 0.0) {
            shape_coverage = RoundedRectStrokeCoverage(p, input.half_bounds, input.rounding, input.half_thickness, steps);
        } else {
            shape_coverage = RoundedRectCoverage(p, input.half_bounds, input.rounding, steps);
        }
    }
#endif
    float4 final_color;
    // The same for every pixel of the batch.
    [branch] if ((u_fillMode & FM_LUT) != 0u) {
        float t = saturate(GradientT(u_fillMode & 3u, u_gradientData, p));
        float4 ramp = s_lut.SampleLevel(s_lut_sampler, float2(t * u_gradientColor.x + u_gradientColor.y, u_gradientColor.z), 0.0);
        final_color = DitherFill(ramp, input.position.xy, u_ditherScale);
    } else {
        final_color = ComputeFill(u_fillMode, input.color, u_gradientColor, u_gradientData, p, input.position.xy, u_ditherScale);
    }
#if defined(SDF_BORDER)
    // The pixel is the fill where the border leaves it (inner) and the border over the fill on
    // the band between the two edges (outer - inner). The shares add up to the coverage of the
    // shape, so the outer edge has nothing of the fill in it that the border would not cover,
    // as it has when the two are drawn as shapes of their own (PAPER.md, section 3.3).
    const float4 fill = float4(final_color.rgb * final_color.a, final_color.a);
    const float4 border_color = input.border_color;
    const float4 border = float4(border_color.rgb * border_color.a, border_color.a);
    const float4 border_over_fill = border + fill * (1.0 - border.a);
    const float band = max(outer_coverage - inner_coverage, 0.0);
    return (fill * inner_coverage + border_over_fill * band) * mask_value;
#elif defined(SDF_DUAL_SOURCE)
    const float coverage = shape_coverage * mask_value;
    const float4 src_premul = float4(final_color.rgb * final_color.a, final_color.a);
    PSOutput output;
    output.color = src_premul * coverage;
    output.blend = dualSourceFactor(u_pdBlendMode, src_premul, coverage);
    return output;
#else
    final_color.a *= shape_coverage * mask_value;
    final_color.rgb *= final_color.a;
    return final_color;
#endif
}
