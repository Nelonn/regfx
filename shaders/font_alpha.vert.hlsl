#include <transfer.hlsl>

struct VSInput {
    float2 a_position : TEXCOORD0;
    float3 a_transform0 : TEXCOORD1;
    float3 a_transform1 : TEXCOORD2;
    float2 a_bounds : TEXCOORD3;
    float4 a_color : TEXCOORD4;
    float4 a_uv : TEXCOORD5;
};

[[vk::binding(0, 0)]] cbuffer VertexUBO : register(b0) {
    float4 u_rtMatrix;
    float4 u_maskMatrix0;
    float4 u_maskMatrix1;
    // x: text contrast (u_textContrast of the fragment stage), y: 1 for a solid fill.
    float4 u_textParams;
};

struct VSOutput {
    float4 position : SV_Position;
    float2 centerpos : TEXCOORD0;
    float2 texuv : TEXCOORD1;
    float4 maskuv : TEXCOORD2;
    nointerpolation float4 color : TEXCOORD3;
    // TextCoverage() of a solid colour, everything that does not depend on the coverage:
    // x = contrast * lin_dst, y = lin_dst, z = lin_src - lin_dst, w = 1 / (src - dst), or 0
    // for mid-gray text. See font_alpha.frag.hlsl.
    nointerpolation float4 text : TEXCOORD4;
    nointerpolation float text_dst : TEXCOORD5;
};

VSOutput main(VSInput input) {
    VSOutput output;
    float2 half_bounds = input.a_bounds * 0.5;
    float2 localpos = input.a_position * input.a_bounds;
    float2 screenpos = float2(
        input.a_transform0.x * localpos.x + input.a_transform0.y * localpos.y + input.a_transform0.z,
        input.a_transform1.x * localpos.x + input.a_transform1.y * localpos.y + input.a_transform1.z
    );

    output.centerpos = localpos - half_bounds;
    output.texuv = lerp(input.a_uv.xy, input.a_uv.zw, input.a_position);
    output.maskuv.x = screenpos.x * u_maskMatrix0.x + screenpos.y * u_maskMatrix0.y + u_maskMatrix0.z;
    output.maskuv.y = screenpos.x * u_maskMatrix1.x + screenpos.y * u_maskMatrix1.y + u_maskMatrix1.z;
    output.maskuv.zw = float2(u_maskMatrix0.w, u_maskMatrix1.w);
    output.color = input.a_color;
    output.text = float4(0.0, 0.0, 0.0, 0.0);
    output.text_dst = 0.0;
    if (u_textParams.x >= 0.0 && u_textParams.y > 0.5) {
        float lin_src = dot(srgbToLinear(saturate(input.a_color.rgb)), float3(0.2126, 0.7152, 0.0722));
        float src = linearToSrgb(float3(lin_src, lin_src, lin_src)).x;
        float dst = 1.0 - src;
        float lin_dst = srgbToLinear(float3(dst, dst, dst)).x;
        float span = src - dst;
        output.text = float4(u_textParams.x * lin_dst, lin_dst, lin_src - lin_dst,
                             abs(span) < 1.0 / 256.0 ? 0.0 : 1.0 / span);
        output.text_dst = dst;
    }
    output.position = float4(screenpos * u_rtMatrix.xy + u_rtMatrix.zw, 0.0, 1.0);
    return output;
}
