[[vk::binding(1, 0)]] cbuffer PolarUBO : register(b0) {
  float4 u_src_size; // xy = size, zw = 1 / size
  float4 u_xform;    // src px = dst px * xy + zw
  float4 u_support;  // xy = 1 / (radius * stretch), z = LUT size, w = antiring
  int4 u_extent;     // xy = texel half extent per axis
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> u_src : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState u_src_sampler : register(s0);
[[vk::binding(3, 0), vk::combinedImageSampler]] Texture2D<float4> u_lut : register(t1);
[[vk::binding(3, 0), vk::combinedImageSampler]] SamplerState u_lut_sampler : register(s1);

struct PSInput {
  float4 position : SV_Position;
  float2 coord : TEXCOORD0;
};

static const int MAX_EXTENT = 12;

float4 main(PSInput input) : SV_Target0 {
  float2 s = input.coord * u_xform.xy + u_xform.zw - 0.5;
  float2 base = floor(s);
  float2 f = s - base;

  int ex = u_extent.x;
  int ey = u_extent.y;
  float lut_size = u_support.z;
  float lut_scale = (lut_size - 1.0) / lut_size;
  float lut_bias = 0.5 / lut_size;

  float4 sum = float4(0.0, 0.0, 0.0, 0.0);
  float wsum = 0.0;
  float4 lo = float4(1e9, 1e9, 1e9, 1e9);
  float4 hi = float4(-1e9, -1e9, -1e9, -1e9);

  [loop] for (int j = 0; j < 2 * MAX_EXTENT; j++) {
    if (j >= 2 * ey) break;
    int y = j + 1 - ey;
    [loop] for (int i = 0; i < 2 * MAX_EXTENT; i++) {
      if (i >= 2 * ex) break;
      int x = i + 1 - ex;
      float2 d = (float2(float(x), float(y)) - f) * u_support.xy;
      float r2 = dot(d, d);
      if (r2 < 1.0) {
        // sqrt only for taps inside the support; LUT address folded to one MAD.
        float r = sqrt(r2);
        float w = u_lut.SampleLevel(u_lut_sampler, float2(r * lut_scale + lut_bias, 0.5), 0.0).r;
        float4 c = u_src.SampleLevel(u_src_sampler, (base + float2(float(x), float(y)) + 0.5) * u_src_size.zw, 0.0);
        sum += w * c;
        wsum += w;
        if (x >= 0 && x <= 1 && y >= 0 && y <= 1) {
          lo = min(lo, c);
          hi = max(hi, c);
        }
      }
    }
  }

  float4 result = sum / max(wsum, 1e-6);
  if (u_support.w > 0.0) {
    result = lerp(result, clamp(result, lo, hi), u_support.w);
  }
  return result;
}
