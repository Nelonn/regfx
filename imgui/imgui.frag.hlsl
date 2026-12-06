[[vk::binding(1, 0), vk::combinedImageSampler]] Texture2D<float4> sTexture : register(t0);
[[vk::binding(1, 0), vk::combinedImageSampler]] SamplerState sTexture_sampler : register(s0);

struct PSInput {
    float4 position : SV_Position;
    float4 Color : TEXCOORD0;
    float2 UV : TEXCOORD1;
};

float4 main(PSInput input) : SV_Target0 {
    return input.Color * sTexture.Sample(sTexture_sampler, input.UV);
}
