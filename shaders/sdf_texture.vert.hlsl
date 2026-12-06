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
    float4 a_uv : TEXCOORD7;
    int a_shape : TEXCOORD8;
};

[[vk::binding(0, 0)]] cbuffer VertexUBO : register(b0) {
    float4 u_rtMatrix;
    float4 u_maskMatrix0;
    float4 u_maskMatrix1;
};

struct VSOutput {
    float4 position : SV_Position;
    float2 centerpos : TEXCOORD0;
    float2 texuv : TEXCOORD1;
    float4 maskuv : TEXCOORD2;
    nointerpolation float2 half_bounds : TEXCOORD3;
    nointerpolation float half_thickness : TEXCOORD4;
    nointerpolation float4 rounding : TEXCOORD5;
    nointerpolation float4 color : TEXCOORD6;
};

VSOutput main(VSInput input) {
    VSOutput output;
    float2 geometry_expansion = float2(input.a_thickness, input.a_thickness);
    if (input.a_shape == SHAPE_LINE) {
        geometry_expansion.x = 0.0;
    }

    // total_local_expansion = (geometry_expansion * scale + 2) / scale
    //                       = geometry_expansion + 2 / scale
    float2 inv_scale = rsqrt(float2(
        dot(float2(input.a_transform0.x, input.a_transform1.x), float2(input.a_transform0.x, input.a_transform1.x)),
        dot(float2(input.a_transform0.y, input.a_transform1.y), float2(input.a_transform0.y, input.a_transform1.y))));
    float2 total_local_expansion = geometry_expansion + 2.0 * inv_scale;
    float2 expanded_bounds = input.a_bounds + total_local_expansion;
    float2 localpos = input.a_position * expanded_bounds;
    localpos -= total_local_expansion * 0.5;
    float2 screenpos = float2(
        input.a_transform0.x * localpos.x + input.a_transform0.y * localpos.y + input.a_transform0.z,
        input.a_transform1.x * localpos.x + input.a_transform1.y * localpos.y + input.a_transform1.z
    );
    float2 half_bounds = input.a_bounds * 0.5;

    output.centerpos = localpos - half_bounds;
    output.texuv = lerp(input.a_uv.xy, input.a_uv.zw, localpos / input.a_bounds);
    output.maskuv.x = screenpos.x * u_maskMatrix0.x + screenpos.y * u_maskMatrix0.y + u_maskMatrix0.z;
    output.maskuv.y = screenpos.x * u_maskMatrix1.x + screenpos.y * u_maskMatrix1.y + u_maskMatrix1.z;
    output.maskuv.zw = float2(u_maskMatrix0.w, u_maskMatrix1.w);
    output.half_bounds = half_bounds;
    output.half_thickness = input.a_thickness * 0.5;
    output.rounding = input.a_rounding;
    output.color = input.a_color;
    output.position = float4(screenpos * u_rtMatrix.xy + u_rtMatrix.zw, 0.0, 1.0);
    return output;
}
