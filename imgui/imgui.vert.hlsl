struct VSInput {
    float2 aPos : TEXCOORD0;
    float2 aUV : TEXCOORD1;
    float4 aColor : TEXCOORD2;
};

[[vk::binding(0, 0)]] cbuffer UBO : register(b0) {
    float2 uScale;
    float2 uTranslate;
};

struct VSOutput {
    float4 position : SV_Position;
    float4 Color : TEXCOORD0;
    float2 UV : TEXCOORD1;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.Color = input.aColor;
    output.UV = input.aUV;
    output.position = float4(input.aPos * uScale + uTranslate, 0.0, 1.0);
    return output;
}
