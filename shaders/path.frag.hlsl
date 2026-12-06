// Path rasterizer, fragment stage: analytic signed winding area over this pixel.
// The CPU resolves complex winding into a single filled layer before integration.
//
// A tile instance carries the winding number at the tile's top-left corner (backdrop) and a
// range of texels of s_segments (RGBA16UI), two points each: the line pieces of the path
// clipped to the tile, as chains. Consecutive points are the two ends of a piece, oriented
// along the path, unless the second one has its "pen up" bit set: it starts the next chain
// (as the first point of a tile does) or pads the last texel.
//
//     R / B: x * 2047, tile-relative pixels; bit 15: pen up
//     G / A: y * 2047;                       bit 15: this end is a left-edge crossing
//
// The signed area accumulated at a pixel is
//
//     backdrop
//   + sum over pieces of (height of the piece inside the pixel row)
//                      * (mean fraction of the pixel to the right of the piece)
//   + sum over pieces crossing the tile's left edge of -+(part of the pixel row below the
//     crossing): the winding the left edge picks up between the corner and this row.
//
// There is no intermediate coverage buffer: the result is blended straight into the target.
//
// Keep in sync with regfx::pathr::packPieces (src/path_raster.cpp), which writes the points,
// and regfx::pathr::coveragePacked (tests/support/path_coverage.hpp), the CPU twin of this for tests.

#include <dithering.hlsl>
#include <clip_mask.hlsl>
#ifdef PATH_DUAL_SOURCE
#include <color.hlsl>
#endif

#define FM_SOLID 0
#define FM_LINEAR 1
#define FM_RADIAL 2
#define FM_TEXTURE 3
// With FM_LINEAR / FM_RADIAL: the colors are a row of the gradient ramp texture, bound as
// s_texture, instead of a lerp of u_stopColors (see sdf_fill.hlsl).
#define FM_LUT 4

#define PATH_SEG_TEX_SHIFT 11
#define PATH_SEG_TEX_MASK 2047
#define PATH_POINT_SCALE (1.0 / 2047.0)

[[vk::binding(1, 0)]] cbuffer FragmentUBO : register(b0) {
    int u_fillMode;
    int u_useMask;
    float u_ditherScale;
    int u_pdBlendMode;      // regfx::BlendMode, only read by the dual-source variant
    float4 u_stopColors[2]; // unpremultiplied: the two ends of a gradient without FM_LUT
    float4 u_texClamp;      // FM_TEXTURE: uv rect that may be sampled; FM_LUT: ramp u = t * x + y, v = z
};

// s_segments sits on a binding no other regfx program uses: it needs a nearest sampler
// (an integer texture cannot be filtered), and sampler bindings are sticky within a pass.
[[vk::binding(3, 0), vk::combinedImageSampler]] Texture2D<float4> s_mask : register(t0);
[[vk::binding(3, 0), vk::combinedImageSampler]] SamplerState s_mask_sampler : register(s0);
[[vk::binding(4, 0), vk::combinedImageSampler]] Texture2D<float4> s_texture : register(t1);
[[vk::binding(4, 0), vk::combinedImageSampler]] SamplerState s_texture_sampler : register(s1);
[[vk::binding(5, 0), vk::combinedImageSampler]] Texture2D<uint4> s_segments : register(t2);
[[vk::binding(5, 0), vk::combinedImageSampler]] SamplerState s_segments_sampler : register(s2);

struct PSInput {
    float4 position : SV_Position;
    float2 tilepos : TEXCOORD0;
    float4 maskuv : TEXCOORD1;
    float2 fillpos : TEXCOORD2;
    nointerpolation float4 color : TEXCOORD3;
    nointerpolation int3 data : TEXCOORD4;   // first texel, count | flags, backdrop
};

// One point of a chain: adds the piece that ends at it to `area`, unless it is a pen-up
// point, and makes it the start of the next piece. `a0`: that start relative to the pixel,
// `e0`: its crossing term (the winding the tile's left edge picks up above this row if the
// path crosses it there), `y0c`: its y clamped to the row.
//
// Every pixel of a tile walks the same points, so the branch goes the same way for all of
// them: a chain start costs a fetch, not a piece.
void PathPoint(uint2 q, float2 px, inout float2 a0, inout float e0, inout float y0c, inout float area) {
    float2 a1 = float2(q & 0x7FFFu) * PATH_POINT_SCALE - px;
    float e1 = (q.y & 0x8000u) != 0u ? saturate(1.0 - a1.y) : 0.0;
    float y1c = saturate(a1.y);
    if ((q.x & 0x8000u) == 0u) {
        // The piece inside the row, and where it starts and ends in x.
        float dy = a1.y - a0.y;
        float slope = dy != 0.0 ? (a1.x - a0.x) / dy : 0.0;
        float xa = a0.x + (y0c - a0.y) * slope;
        float xb = a0.x + (y1c - a0.y) * slope;
        // Integrate the clipped ramp as a rectangle plus a trapezoid. Avoid subtracting
        // nearly equal antiderivatives (and an artificial epsilon) on vertical edges.
        float lo = min(xa, xb);
        float hi = max(xa, xb);
        float span = hi - lo;
        float l = saturate(lo), r = saturate(hi);
        float left = max(min(hi, 0.0) - lo, 0.0);
        float integral = left + (r - l) * (1.0 - 0.5 * (l + r));
        float a = span > 1e-7 ? integral / span : 1.0 - saturate(0.5 * (lo + hi));
        area += e1 - e0 + a * (y1c - y0c);
    }
    a0 = a1;
    e0 = e1;
    y0c = y1c;
}

float PathCoverage(float2 px, int first, int count, float backdrop, bool even_odd) {
    float area = backdrop;
    float2 a0 = float2(0.0, 0.0);
    float e0 = 0.0;
    float y0c = 0.0;
    for (int i = 0; i < count; i++) {
        int index = first + i;
        uint4 t = s_segments.Load(int3(index & PATH_SEG_TEX_MASK, index >> PATH_SEG_TEX_SHIFT, 0));
        PathPoint(t.xy, px, a0, e0, y0c, area);
        PathPoint(t.zw, px, a0, e0, y0c, area);
    }
    if (even_odd) {
        return abs(area - 2.0 * round(0.5 * area));
    }
    return saturate(abs(area));
}

float4 PathGradient(float t) {
    t = saturate(t);
    [branch] if ((u_fillMode & FM_LUT) != 0) {
        return s_texture.SampleLevel(s_texture_sampler, float2(t * u_texClamp.x + u_texClamp.y, u_texClamp.z), 0.0);
    }
    return lerp(u_stopColors[0], u_stopColors[1], t);
}

#ifdef PATH_DUAL_SOURCE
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
    // Derivatives are taken in uniform control flow, before the segment loop.
    float2 fill_dx = ddx(input.fillpos);
    float2 fill_dy = ddy(input.fillpos);

    int count = input.data.y & 0x7FFFFFFF;
    const bool even_odd = input.data.y < 0;
    float coverage = PathCoverage(floor(input.tilepos), input.data.x, count, float(input.data.z), even_odd);

    if (u_useMask != 0) {
        coverage *= s_mask.SampleLevel(s_mask_sampler, ClipMaskUV(input.maskuv), 0.0).r;
    }

    float4 fill = input.color;
    int gradient_mode = u_fillMode & ~FM_LUT;
    if (gradient_mode == FM_LINEAR || gradient_mode == FM_RADIAL) {
        float t = (gradient_mode == FM_LINEAR) ? input.fillpos.x : length(input.fillpos);
        fill = PathGradient(t);
        fill.a *= input.color.a;
        if (u_ditherScale != 0.0) {
            // Dither works on premultiplied values.
            float4 p = OrderedDither8x8(float4(fill.rgb * fill.a, fill.a), input.position.xy, u_ditherScale);
            fill = fill.a > 0.0 ? float4(p.rgb / fill.a, fill.a) : fill;
        }
    } else if (u_fillMode == FM_TEXTURE) {
        float2 uv = clamp(input.fillpos, u_texClamp.xy, u_texClamp.zw);
        fill = s_texture.SampleGrad(s_texture_sampler, uv, fill_dx, fill_dy) * input.color;
    }

#ifdef PATH_DUAL_SOURCE
    const float4 src_premul = float4(fill.rgb * fill.a, fill.a);
    PSOutput output;
    output.color = src_premul * coverage;
    output.blend = dualSourceFactor(u_pdBlendMode, src_premul, coverage);
    return output;
#else
    fill.a *= coverage;
    fill.rgb *= fill.a;
    return fill;
#endif
}
