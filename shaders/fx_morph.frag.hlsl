// One direction of dilate (max) / erode (min) over a box of radius r texels.
#include <color.hlsl>

[[vk::binding(1, 0)]] cbuffer FragmentUBO : register(b0) {
    float4 u_rect;  // content uv rect
    float4 u_step;  // xy = uv step per texel, z = radius (texels), w = 1 dilate / 0 erode
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> s_src : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState s_src_sampler : register(s0);

struct PSInput {
    float4 position : SV_Position;
    float2 coord : TEXCOORD0;
};

float4 fetch(float2 uv) {
    float inside = 1.0;
    uv.x = tileCoord(uv.x, u_rect.x, u_rect.z, TILE_DECAL, 0.0, inside);
    uv.y = tileCoord(uv.y, u_rect.y, u_rect.w, TILE_DECAL, 0.0, inside);
    return s_src.SampleLevel(s_src_sampler, uv, 0.0) * step(0.5, inside);
}

float4 main(PSInput input) : SV_Target0 {
    int r = int(u_step.z);
    bool dilate = u_step.w > 0.5;
    float4 acc = dilate ? float4(0.0, 0.0, 0.0, 0.0) : float4(1.0, 1.0, 1.0, 1.0);
    [loop] for (int i = -r; i <= r; i++) {
        float4 c = fetch(input.coord + u_step.xy * float(i));
        acc = dilate ? max(acc, c) : min(acc, c);
    }
    return acc;
}
