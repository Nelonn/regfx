#ifndef VIDEO_TONEMAP_HLSL_
#define VIDEO_TONEMAP_HLSL_

#include "video_common.hlsl"

// regfx::video::ToneMapping. Curves map PQ intensity to PQ intensity.

#define TM_AUTO 0
#define TM_CLIP 1
#define TM_LINEAR 2
#define TM_SPLINE 3
#define TM_BT2390 4
#define TM_BT2446A 5
#define TM_REINHARD 6
#define TM_MOBIUS 7
#define TM_HABLE 8

struct ToneParams {
  float src_min;
  float src_max;
  float dst_min;
  float dst_max;
  float scene_avg; // 0 = unknown
  float param;
};

float tmClip(float x, ToneParams p) {
  return clamp(x, p.dst_min, p.dst_max);
}

float tmLinear(float x, ToneParams p) {
  float t = (x - p.src_min) / max(p.src_max - p.src_min, 1e-6);
  return p.dst_min + t * p.param * (p.dst_max - p.dst_min);
}

// Two quadratics joined at the scene average, C1 continuous and monotonic.
float tmSpline(float x, ToneParams p) {
  float pivot = p.scene_avg > 0.0 ? p.scene_avg : lerp(p.src_min, p.src_max, 0.3);
  pivot = clamp(pivot, p.src_min + 1e-4, p.src_max - 1e-4);
  // Mid-tones up to ~40 nits (0.75 of an SDR PQ range) are kept.
  float out_pivot = min(pivot, lerp(p.dst_min, p.dst_max, 0.75));
  out_pivot = max(out_pivot, p.dst_min + 1e-4);
  if (p.src_max < p.dst_max) {
    out_pivot = lerp(pivot, p.dst_min + (pivot - p.src_min) * (p.dst_max - p.dst_min) / max(p.src_max - p.src_min, 1e-6), 0.5);
  }

  float toe_len = max(pivot - p.src_min, 1e-6);
  float sh_len = max(p.src_max - pivot, 1e-6);
  float slope = 0.5 + p.param;
  slope = min(slope, 2.0 * (p.dst_max - out_pivot) / sh_len);
  slope = min(slope, 2.0 * (out_pivot - p.dst_min) / toe_len);
  slope = max(slope, 0.0);

  float d = x - pivot;
  if (d >= 0.0) {
    float a = (p.dst_max - out_pivot - slope * sh_len) / (sh_len * sh_len);
    d = min(d, sh_len);
    return out_pivot + slope * d + a * d * d;
  } else {
    float b = (p.dst_min - out_pivot + slope * toe_len) / (toe_len * toe_len);
    d = max(d, -toe_len);
    return out_pivot + slope * d + b * d * d;
  }
}

// ITU-R BT.2390 EETF
float tmBt2390(float x, ToneParams p) {
  float range = max(p.src_max - p.src_min, 1e-6);
  float e = saturate((x - p.src_min) / range);
  float max_lum = (p.dst_max - p.src_min) / range;
  float min_lum = (p.dst_min - p.src_min) / range;
  float offset = p.param;
  float ks = (1.0 + offset) * max_lum - offset;
  if (e > ks && ks < 1.0) {
    float t = (e - ks) / (1.0 - ks);
    float t2 = t * t;
    float t3 = t2 * t;
    e = (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) + (-2.0 * t3 + 3.0 * t2) * max_lum;
  }
  float inv = 1.0 - e;
  e += min_lum * inv * inv * inv * inv;
  return e * range + p.src_min;
}

// ITU-R BT.2446 method A
float tmBt2446a(float x, ToneParams p) {
  float lhdr = pqToNits(p.src_max);
  float lsdr = pqToNits(p.dst_max);
  float y = pqToNits(x) / lhdr;
  float rho_hdr = 1.0 + 32.0 * pow(lhdr / 10000.0, 1.0 / 2.4);
  float rho_sdr = 1.0 + 32.0 * pow(lsdr / 10000.0, 1.0 / 2.4);
  float yp = log(1.0 + (rho_hdr - 1.0) * pow(saturate(y), 1.0 / 2.4)) / log(rho_hdr);
  float yc;
  if (yp <= 0.7399) {
    yc = 1.0770 * yp;
  } else if (yp < 0.9909) {
    yc = -1.1510 * yp * yp + 2.7811 * yp - 0.6302;
  } else {
    yc = 0.5 * yp + 0.5;
  }
  float ysdr = (pow(rho_sdr, yc) - 1.0) / (rho_sdr - 1.0);
  return nitsToPq(pow(saturate(ysdr), 2.4) * lsdr);
}

float tmReinhard(float x, ToneParams p) {
  float dst = pqToNits(p.dst_max);
  float r = pqToNits(x) / dst;
  float peak = pqToNits(p.src_max) / dst;
  float offset = (1.0 - p.param) / p.param;
  float y = r / (r + offset) * (peak + offset) / peak;
  return nitsToPq(y * dst);
}

float tmMobius(float x, ToneParams p) {
  float dst = pqToNits(p.dst_max);
  float r = pqToNits(x) / dst;
  float peak = pqToNits(p.src_max) / dst;
  float j = p.param;
  if (r <= j || peak <= 1.0) return nitsToPq(min(r, 1.0) * dst);
  float a = -j * j * (peak - 1.0) / (j * j - 2.0 * j + peak);
  float b = (j * j - 2.0 * j * peak + peak) / max(peak - 1.0, 1e-6);
  float y = (b * b + 2.0 * b * j + j * j) / (b - a) * (r + a) / (r + b);
  return nitsToPq(y * dst);
}

float hableCurve(float x) {
  const float A = 0.15, B = 0.50, C = 0.10, D = 0.20, E = 0.02, F = 0.30;
  return (x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F) - E / F;
}

float tmHable(float x, ToneParams p) {
  float dst = pqToNits(p.dst_max);
  float r = pqToNits(x) / dst;
  float peak = pqToNits(p.src_max) / dst;
  return nitsToPq(hableCurve(r) / hableCurve(peak) * dst);
}

float toneMap(int fn, float x, ToneParams p) {
  if (fn == TM_LINEAR) return tmLinear(x, p);
  if (fn == TM_SPLINE) return tmSpline(x, p);
  if (fn == TM_BT2390) return tmBt2390(x, p);
  if (fn == TM_BT2446A) return tmBt2446a(x, p);
  if (fn == TM_REINHARD) return tmReinhard(x, p);
  if (fn == TM_MOBIUS) return tmMobius(x, p);
  if (fn == TM_HABLE) return tmHable(x, p);
  return tmClip(x, p);
}

#endif
