#define FM_SOLID 0
#define FM_LINEAR 1
#define FM_RADIAL 2

#include <sdf_fill.hlsl>
#include <clip_mask.hlsl>
#include <transfer.hlsl>

[[vk::binding(1, 0)]] cbuffer FragmentUBO : register(b0) {
    uint u_fillMode;
    bool u_useMask;
    // Text contrast of TextCoverage(); negative turns the correction off (linear surfaces).
    float u_textContrast;
    float4 u_gradientData;
    float4 u_gradientColor;
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> s_texture : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState s_texture_sampler : register(s0);
[[vk::binding(3, 0), vk::combinedImageSampler]] Texture2D<float4> s_mask : register(t1);
[[vk::binding(3, 0), vk::combinedImageSampler]] SamplerState s_mask_sampler : register(s1);

// Glyph coverage is blended in the surface's encoded (gamma) space, which is not how light
// adds up: the edge pixels of light text come out too dark (thin, broken strokes) and those of
// dark text too dark as well (heavy, smeared strokes). This is Skia's text "preblend"
// (SkMaskGamma, what Chrome and Android ship), evaluated exactly per pixel instead of through
// its quantized tables: find the coverage that, blended in encoded space, gives the same
// result as blending in linear light would. The background is unknown here, so like Skia it
// is assumed to be the opposite of the text's luminance (dark text on light, light on dark).
// `contrast` then darkens dark text a little, compensating for the weight it loses.
float TextCoverage(float coverage, float3 color, float contrast) {
    float lin_src = dot(srgbToLinear(saturate(color)), float3(0.2126, 0.7152, 0.0722));
    float src = linearToSrgb(float3(lin_src, lin_src, lin_src)).x;
    float dst = 1.0 - src;
    float lin_dst = srgbToLinear(float3(dst, dst, dst)).x;
    float adjusted = coverage + (1.0 - coverage) * contrast * lin_dst * coverage;
    float span = src - dst;
    // Mid-gray text: the two blends agree, only the contrast term is left.
    if (abs(span) < 1.0 / 256.0) return adjusted;
    float lin_out = lerp(lin_dst, lin_src, adjusted);
    float encoded = linearToSrgb(float3(lin_out, lin_out, lin_out)).x;
    return saturate((encoded - dst) / span);
}

struct PSInput {
    float4 position : SV_Position;
    float2 centerpos : TEXCOORD0;
    float2 texuv : TEXCOORD1;
    float4 maskuv : TEXCOORD2;
    nointerpolation float4 color : TEXCOORD3;
    nointerpolation float4 text : TEXCOORD4;
    nointerpolation float text_dst : TEXCOORD5;
};

// TextCoverage() of a solid colour: the colour is the same for the whole glyph, so the vertex
// stage has done everything but the part that depends on the coverage -- one pow per pixel
// instead of five.
float TextCoverageSolid(float coverage, float4 text, float dst) {
    float adjusted = coverage + (1.0 - coverage) * text.x * coverage;
    float lin_out = text.y + text.z * adjusted;
    float encoded = lin_out <= 0.0031308 ? lin_out * 12.92 : 1.055 * pow(lin_out, 1.0 / 2.4) - 0.055;
    return text.w != 0.0 ? saturate((encoded - dst) * text.w) : adjusted;
}

float4 main(PSInput input) : SV_Target0 {
    // Glyphs are rasterized 1:1 into a mip-less atlas: an explicit LOD 0 fetch is exact,
    // skips the implicit derivative and stays well-defined after the discard below.
    float coverage = s_texture.SampleLevel(s_texture_sampler, input.texuv, 0.0).r;
    float4 final_color = input.color;
    if (u_fillMode == FM_SOLID) {
        if (u_textContrast >= 0.0) coverage = TextCoverageSolid(coverage, input.text, input.text_dst);
    } else {
        final_color = ComputeFillNoDither(u_fillMode, input.color, u_gradientColor, u_gradientData, input.centerpos);
        if (u_textContrast >= 0.0) coverage = TextCoverage(coverage, final_color.rgb, u_textContrast);
    }

    if (u_useMask) {
        float mask_value = s_mask.SampleLevel(s_mask_sampler, ClipMaskUV(input.maskuv), 0.0).r;
        if (mask_value < 0.001) discard;
        coverage *= mask_value;
    }

    final_color.a *= coverage;
    final_color.rgb *= final_color.a;
    return final_color;
}
