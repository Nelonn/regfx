// One direction of a separable Gaussian. Taps are pre-merged pairs placed between texels so
// bilinear filtering evaluates two weights per fetch (offsets/weights from the CPU).
#include <color.hlsl>
#include <dithering.hlsl>

#define MAX_TAPS 48

[[vk::binding(1, 0)]] cbuffer FragmentUBO : register(b0) {
    float4 u_rect;   // content uv rect: lo.xy, hi.zw
    float4 u_texel;  // 1/w, 1/h, tile mode, tap count
    float4 u_params; // x: dither scale (one LSB of the target, 0: none)
    float4 u_taps[MAX_TAPS]; // xy = uv offset, z = weight
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> s_src : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState s_src_sampler : register(s0);

struct PSInput {
    float4 position : SV_Position;
    float2 coord : TEXCOORD0;
};

float4 main(PSInput input) : SV_Target0 {
    int tile = int(u_texel.z);
    int count = int(u_texel.w);
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    [loop] for (int i = 0; i < count; i++) {
        float2 uv = input.coord + u_taps[i].xy;
        float inside = 1.0;
        uv.x = tileCoord(uv.x, u_rect.x, u_rect.z, tile, 0.5 * u_texel.x, inside);
        uv.y = tileCoord(uv.y, u_rect.y, u_rect.w, tile, 0.5 * u_texel.y, inside);
        sum += u_taps[i].z * inside * s_src.SampleLevel(s_src_sampler, uv, 0.0);
    }
    // The last pass of a blur that is kept in 8 bits (see blurImage): what the sum knows
    // beyond them goes into the dither instead of into bands.
    return OrderedDither8x8(sum, input.position.xy, u_params.x);
}
