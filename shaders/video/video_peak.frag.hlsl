// Mode 0 averages 8x8 source blocks, mode 1 reduces 8x8 texels, mode 2 smooths over time.
// Texel: r = peak (PQ), g = average (PQ), b = history valid, a = coverage.

#include "video_common.hlsl"

[[vk::binding(1, 0)]] cbuffer PeakUBO : register(b0) {
  int4 u_mode;        // x = mode, y = input light space, z = transfer, w = reset history
  float4 u_src_size;  // xy = size, zw = 1 / size
  float4 u_region;    // mode 0: measured source region in px (x0, y0, x1, y1)
  float4 u_transfer;  // TransferParams.p
  float4 u_lum;       // xyz = luminance coefficients
  float4 u_temporal;  // x = smoothing coefficient, y = scene threshold low (dB), z = high (dB)
  float4 u_src_to_dst[3]; // linear source RGB -> linear target RGB
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> u_src : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState u_src_sampler : register(s0);
[[vk::binding(3, 0), vk::combinedImageSampler]] Texture2D<float4> u_prev : register(t1);
[[vk::binding(3, 0), vk::combinedImageSampler]] SamplerState u_prev_sampler : register(s1);

struct PSInput {
  float4 position : SV_Position;
  float2 coord : TEXCOORD0;
};

float4 measure(float2 p) {
  TransferParams tp;
  tp.trc = u_mode.z;
  tp.p = u_transfer;
  tp.lum = u_lum.xyz;

  float2 origin = u_region.xy + floor(p) * 8.0;
  float sum = 0.0;
  float count = 0.0;
  [loop] for (int j = 0; j < 8; j++) {
    [loop] for (int i = 0; i < 8; i++) {
      float2 c = origin + float2(float(i), float(j)) + 0.5;
      if (c.x < u_region.z && c.y < u_region.w) {
        float4 v = unpremultiply(u_src.SampleLevel(u_src_sampler, c * u_src_size.zw, 0.0));
        // Transparent texels (letterboxing inside a plane) are not part of the picture.
        if (v.a > 0.0) {
          // The brightest target channel, which is what the tone curve is driven by: the
          // luminance of a saturated colour is far below the channel that has to fit.
          float3 lin = mul3(u_src_to_dst[0], u_src_to_dst[1], u_src_to_dst[2], spaceToLinear(v.rgb, u_mode.y, tp));
          float m = max(max(max(lin.r, lin.g), lin.b), 0.0);
          sum += nitsToPq(m * SDR_WHITE);
          count += 1.0;
        }
      }
    }
  }
  float avg = count > 0.0 ? sum / count : 0.0;
  return float4(avg, avg, 0.0, count / 64.0);
}

float4 reduce(float2 p) {
  float2 origin = floor(p) * 8.0;
  float peak = 0.0;
  float wsum = 0.0;
  float asum = 0.0;
  [loop] for (int j = 0; j < 8; j++) {
    [loop] for (int i = 0; i < 8; i++) {
      float2 c = origin + float2(float(i), float(j)) + 0.5;
      if (c.x < u_src_size.x && c.y < u_src_size.y) {
        float4 v = u_src.SampleLevel(u_src_sampler, c * u_src_size.zw, 0.0);
        if (v.a > 0.0) {
          peak = max(peak, v.r);
          wsum += v.g * v.a;
          asum += v.a;
        }
      }
    }
  }
  return float4(peak, asum > 0.0 ? wsum / asum : 0.0, 0.0, asum / 64.0);
}

float4 temporal() {
  float4 cur = u_src.SampleLevel(u_src_sampler, float2(0.5, 0.5), 0.0);
  float4 prev = u_prev.SampleLevel(u_prev_sampler, float2(0.5, 0.5), 0.0);
  if (u_mode.w != 0 || prev.b < 0.5) {
    return float4(cur.r, cur.g, 1.0, 1.0);
  }
  float cur_n = max(pqToNits(cur.g), 1e-3);
  float prev_n = max(pqToNits(prev.g), 1e-3);
  float db = abs(10.0 * log10(cur_n / prev_n));
  float t = saturate((db - u_temporal.y) / max(u_temporal.z - u_temporal.y, 1e-3));
  float coeff = lerp(u_temporal.x, 1.0, t);
  return float4(lerp(prev.rg, cur.rg, coeff), 1.0, 1.0);
}

float4 main(PSInput input) : SV_Target0 {
  if (u_mode.x == 0) return measure(input.coord);
  if (u_mode.x == 1) return reduce(input.coord);
  return temporal();
}
