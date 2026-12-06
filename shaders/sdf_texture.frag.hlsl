#include <constants.hlsl>
#include <dithering.hlsl>

#define FM_SOLID 0
#define FM_LINEAR 1
#define FM_RADIAL 2

#define BM_IGNORE 0
#define BM_REPLACE 1
#define BM_MULTIPLY 2
#define BM_OVERLAY 3
#define BM_FILL_AS_ALPHA 4
#define BM_FILL_OVER_TEXTURE 5
#define BM_TEXTURE_ALPHA_MASK 6

#define SHAPE_RECT 0
#define SHAPE_CIRCLE 1
#define SHAPE_LINE 2

#define LINE_CAP_BUTT 0
#define LINE_CAP_ROUND 1
#define LINE_CAP_SQUARE 2

#include <sdf_shape.hlsl>
#include <clip_mask.hlsl>
#include <sdf_fill.hlsl>

[[vk::binding(1, 0)]] cbuffer FragmentUBO : register(b0) {
    uint u_fillMode;
    uint u_blendMode;
    bool u_useMask;
    float u_ditherScale;
    float4 u_gradientData;
    float4 u_gradientColor;
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> s_texture : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState s_texture_sampler : register(s0);
[[vk::binding(3, 0), vk::combinedImageSampler]] Texture2D<float4> s_mask : register(t1);
[[vk::binding(3, 0), vk::combinedImageSampler]] SamplerState s_mask_sampler : register(s1);

struct PSInput {
    float4 position : SV_Position;
    float2 centerpos : TEXCOORD0;
    float2 texuv : TEXCOORD1;
    float4 maskuv : TEXCOORD2;
    nointerpolation float2 half_bounds : TEXCOORD3;
    nointerpolation float half_thickness : TEXCOORD4;
    nointerpolation float4 rounding : TEXCOORD5;
    nointerpolation float4 color : TEXCOORD6;
};

float4 alphaBlend(float4 src, float4 dst) {
    float srcAlpha = src.a;
    float dstAlpha = dst.a * (1.0 - srcAlpha);
    float finalAlpha = srcAlpha + dstAlpha;
    if (finalAlpha < 0.001) return float4(0.0, 0.0, 0.0, 0.0);
    float3 finalColor = (src.rgb * srcAlpha + dst.rgb * dstAlpha) / finalAlpha;
    return float4(finalColor, finalAlpha);
}

float4 blendColors(float4 tex_sample, float4 fill_color, uint mode) {
    switch (mode) {
        case BM_IGNORE: return tex_sample;
        case BM_REPLACE: return fill_color;
        case BM_MULTIPLY: return tex_sample * fill_color;
        case BM_OVERLAY: {
            float3 result = lerp(
                2.0 * tex_sample.rgb * fill_color.rgb,
                1.0 - 2.0 * (1.0 - tex_sample.rgb) * (1.0 - fill_color.rgb),
                step(0.5, tex_sample.rgb)
            );
            return float4(result, tex_sample.a * fill_color.a);
        }
        case BM_FILL_AS_ALPHA: return float4(tex_sample.rgb, tex_sample.a * fill_color.a);
        case BM_FILL_OVER_TEXTURE: return alphaBlend(fill_color, tex_sample);
        case BM_TEXTURE_ALPHA_MASK: return float4(fill_color.rgb, fill_color.a * tex_sample.a);
        default: return fill_color;
    }
}

float4 main(PSInput input) : SV_Target0 {
    // Implicit-LOD sampling and derivatives happen in uniform control flow, before any discard.
    float2 dpdx = ddx(input.centerpos);
    float2 dpdy = ddy(input.centerpos);
    const float4 steps = float4(dpdx, dpdy);
    float4 tex_sample = s_texture.SampleBias(s_texture_sampler, input.texuv, DefaultMipBias);

    float mask_value = 1.0;
    if (u_useMask) {
        mask_value = s_mask.SampleLevel(s_mask_sampler, ClipMaskUV(input.maskuv), 0.0).r;
        if (mask_value < 0.001) discard;
    }

    float2 p = input.centerpos;

    // Texels outside the logical rect (AA fringe) contribute nothing.
    bool inside = all(abs(p) <= input.half_bounds);
    tex_sample = inside ? tex_sample : float4(0.0, 0.0, 0.0, 0.0);

    float shape_coverage;
    if (input.half_thickness > 0.0) {
        shape_coverage = RoundedRectStrokeCoverage(p, input.half_bounds, input.rounding, input.half_thickness, steps);
    } else {
        shape_coverage = RoundedRectCoverage(p, input.half_bounds, input.rounding, steps);
    }

    float4 fill_color = ComputeFill(u_fillMode, input.color, u_gradientColor, u_gradientData, p, input.position.xy, u_ditherScale);

    float4 final_color = blendColors(tex_sample, fill_color, u_blendMode);
    final_color.a *= shape_coverage * mask_value;
    final_color.rgb *= final_color.a;
    return final_color;
}
