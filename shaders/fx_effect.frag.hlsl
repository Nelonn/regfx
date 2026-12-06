// General per-pixel filter pass:
//   a = tile(src0) -> tint -> color filter -> color space transform
//   out = has_src1 ? blend(mode, a, src1) : a, then optional dither.
// Covers downsampling, offset, color filters, drop shadow tint/merge, image-filter blend and
// the HDR / wide-gamut output transform.
#include <color.hlsl>
#include <bspline.hlsl>
#include <dithering.hlsl>

#define FX_TINT 1
#define FX_SRC1 2
#define FX_XFORM 4
#define FX_DITHER 8
#define FX_BICUBIC 16
#define FX_BOX4 32

[[vk::binding(1, 0)]] cbuffer FragmentUBO : register(b0) {
    int u_flags;
    int u_blendMode;
    int u_tile0;
    float u_ditherScale;
    float4 u_rect0;   // src0 content uv rect
    float4 u_texel0;  // 1/w, 1/h of src0
    float4 u_rect1;   // src1 content uv rect
    float4 u_xform1;  // src1 uv = coord * xy + zw
    float4 u_tint;    // premultiplied tint (rgb = color * a)
    float4 u_srcTf0;
    float4 u_srcTf1;
    float4 u_dstTf0;
    float4 u_dstTf1;
    float4 u_gamut[3];
    int4 u_cfTypes;
    float4 u_cf[20];
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> s_src0 : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState s_src0_sampler : register(s0);
[[vk::binding(3, 0), vk::combinedImageSampler]] Texture2D<float4> s_src1 : register(t1);
[[vk::binding(3, 0), vk::combinedImageSampler]] SamplerState s_src1_sampler : register(s1);

struct PSInput {
    float4 position : SV_Position;
    float2 coord : TEXCOORD0;
};

float4 fetch0(float2 uv) {
    float inside = 1.0;
    uv.x = tileCoord(uv.x, u_rect0.x, u_rect0.z, u_tile0, 0.5 * u_texel0.x, inside);
    uv.y = tileCoord(uv.y, u_rect0.y, u_rect0.w, u_tile0, 0.5 * u_texel0.y, inside);
    return s_src0.SampleLevel(s_src0_sampler, uv, 0.0) * inside;
}

// Cubic B-spline upsample; the weights live in bspline.hlsl, shared with image.frag.hlsl.
float4 fetch0BSpline(float2 uv) {
    BSpline4 b = bspline4(uv, u_texel0.xy);
    return b.g0.y * (b.g0.x * fetch0(float2(b.h0.x, b.h0.y)) + b.g1.x * fetch0(float2(b.h1.x, b.h0.y))) +
           b.g1.y * (b.g0.x * fetch0(float2(b.h0.x, b.h1.y)) + b.g1.x * fetch0(float2(b.h1.x, b.h1.y)));
}

// Mean of the 4x4 texels around the sample, for a target a quarter the size of src0 on both
// axes: each tap sits between four texels, so bilinear filtering averages them. It is what
// two 2x reductions give, without the pass and the half-size target between them.
float4 fetch0Box4(float2 uv) {
    float2 t = u_texel0.xy;
    return 0.25 * (fetch0(uv + float2(-t.x, -t.y)) + fetch0(uv + float2(t.x, -t.y)) +
                   fetch0(uv + float2(-t.x, t.y)) + fetch0(uv + float2(t.x, t.y)));
}

float4 main(PSInput input) : SV_Target0 {
    float4 a;
    if (u_flags & FX_BOX4) {
        a = fetch0Box4(input.coord);
    } else if (u_flags & FX_BICUBIC) {
        a = fetch0BSpline(input.coord);
    } else {
        a = fetch0(input.coord);
    }

    if (u_flags & FX_TINT) {
        a = u_tint * a.a;
    }

    [loop] for (int s = 0; s < CF_MAX_STAGES; s++) {
        int type = u_cfTypes[s];
        if (type != CF_NONE) {
            a = applyColorFilterStage(type, a, u_cf[s * 5 + 0], u_cf[s * 5 + 1], u_cf[s * 5 + 2], u_cf[s * 5 + 3], u_cf[s * 5 + 4]);
        }
    }

    if (u_flags & FX_XFORM) {
        float4 u = unpremul(a);
        float3 lin = toLinear(u.rgb, u_srcTf0, u_srcTf1);
        lin = float3(dot(u_gamut[0].xyz, lin), dot(u_gamut[1].xyz, lin), dot(u_gamut[2].xyz, lin)) * u_gamut[0].w;
        u.rgb = fromLinear(lin, u_dstTf0, u_dstTf1);
        a = premul(u);
    }

    if (u_flags & FX_SRC1) {
        float2 uv1 = input.coord * u_xform1.xy + u_xform1.zw;
        float inside1 = 1.0;
        uv1.x = tileCoord(uv1.x, u_rect1.x, u_rect1.z, TILE_DECAL, 0.0, inside1);
        uv1.y = tileCoord(uv1.y, u_rect1.y, u_rect1.w, TILE_DECAL, 0.0, inside1);
        float4 b = s_src1.SampleLevel(s_src1_sampler, uv1, 0.0) * step(0.5, inside1);
        a = blendPremul(u_blendMode, a, b);
    }

    if (u_flags & FX_DITHER) {
        a = OrderedDither8x8(a, input.position.xy, u_ditherScale);
    }
    return a;
}
