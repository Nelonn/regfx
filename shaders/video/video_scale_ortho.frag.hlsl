// One axis per pass. LUT row = phase, 4 taps per texel, tap i at base - (taps/2 - 1) + i.

[[vk::binding(1, 0)]] cbuffer OrthoUBO : register(b0) {
  float4 u_src_size; // xy = size, zw = 1 / size
  float4 u_xform;    // x = src px per dst px, y = src offset (along axis), z = LUT rows, w = LUT width (texels)
  int4 u_params;     // x = taps, y = axis (0 = horizontal, 1 = vertical)
  float4 u_antiring; // x = strength
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> u_src : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState u_src_sampler : register(s0);
[[vk::binding(3, 0), vk::combinedImageSampler]] Texture2D<float4> u_lut : register(t1);
[[vk::binding(3, 0), vk::combinedImageSampler]] SamplerState u_lut_sampler : register(s1);

struct PSInput {
  float4 position : SV_Position;
  float2 coord : TEXCOORD0;
};

static const int MAX_TAPS = 64;

float4 main(PSInput input) : SV_Target0 {
  int taps = u_params.x;
  bool vertical = u_params.y != 0;
  float2 p = input.coord;

  float along = vertical ? p.y : p.x;
  float across = vertical ? p.x : p.y;

  float s = along * u_xform.x + u_xform.y - 0.5;
  float base = floor(s);
  float f = s - base;
  float first = base - float(taps / 2 - 1);

  float rows = u_xform.z;
  float lut_v = (f * (rows - 1.0) + 0.5) / rows;
  float lut_w = u_xform.w;

  float4 sum = float4(0.0, 0.0, 0.0, 0.0);
  float wsum = 0.0;
  float4 lo = float4(1e9, 1e9, 1e9, 1e9);
  float4 hi = float4(-1e9, -1e9, -1e9, -1e9);
  int center = taps / 2 - 1;

  // Tap i lives at uv0 + i * uv_step: one MAD per tap instead of select + multiply.
  float2 uv0 = (vertical ? float2(across, first + 0.5) : float2(first + 0.5, across)) * u_src_size.zw;
  float2 uv_step = vertical ? float2(0.0, u_src_size.w) : float2(u_src_size.z, 0.0);
  float inv_lut_w = 1.0 / lut_w;

  [loop] for (int g = 0; g < MAX_TAPS / 4; g++) {
    if (g * 4 >= taps) break;
    float4 w4 = u_lut.SampleLevel(u_lut_sampler, float2((float(g) + 0.5) * inv_lut_w, lut_v), 0.0);
    [unroll] for (int k = 0; k < 4; k++) {
      int i = g * 4 + k;
      if (i < taps) {
        float4 c = u_src.SampleLevel(u_src_sampler, uv0 + float(i) * uv_step, 0.0);
        sum += w4[k] * c;
        wsum += w4[k];
        if (i == center || i == center + 1) {
          lo = min(lo, c);
          hi = max(hi, c);
        }
      }
    }
  }

  float4 result = sum / max(wsum, 1e-6);
  if (u_antiring.x > 0.0) {
    result = lerp(result, clamp(result, lo, hi), u_antiring.x);
  }
  return result;
}
