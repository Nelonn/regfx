#ifndef VIDEO_COMMON_HLSL_
#define VIDEO_COMMON_HLSL_

// Mirrors src/video/color_math.cpp. Linear light unit: 1.0 == 203 nits.
// The PQ / HLG curves are shared with the 2D pipeline, see ../transfer.hlsl.

#include "../transfer.hlsl"

// regfx::video::Transfer
#define TRC_UNKNOWN 0
#define TRC_BT1886 1
#define TRC_SRGB 2
#define TRC_LINEAR 3
#define TRC_GAMMA18 4
#define TRC_GAMMA20 5
#define TRC_GAMMA22 6
#define TRC_GAMMA24 7
#define TRC_GAMMA26 8
#define TRC_GAMMA28 9
#define TRC_PROPHOTO 10
#define TRC_ST428 11
#define TRC_PQ 12
#define TRC_HLG 13
#define TRC_VLOG 14
#define TRC_SLOG1 15
#define TRC_SLOG2 16

#define SPACE_NONLINEAR 0
#define SPACE_LINEAR 1
#define SPACE_SIGMOID 2

static const float SDR_WHITE = TF_SDR_WHITE_NITS;
static const float PQ_MAX = TF_PQ_MAX_NITS;

static const float VLOG_B = 0.00873;
static const float VLOG_C = 0.241514;
static const float VLOG_D = 0.598206;

static const float SLOG_A = 0.432699;
static const float SLOG_B = 0.037584;
static const float SLOG_C = 0.646596;

// p: x = HLG peak / 203, y = HLG system gamma, z = sigmoid center, w = sigmoid slope
struct TransferParams {
  int trc;
  float4 p;
  float3 lum; // For the HLG OOTF
};

float3 mul3(float4 r0, float4 r1, float4 r2, float3 v) {
  return float3(dot(r0.xyz, v), dot(r1.xyz, v), dot(r2.xyz, v));
}

float3 affine3(float4 r0, float4 r1, float4 r2, float3 v) {
  return float3(dot(r0.xyz, v) + r0.w, dot(r1.xyz, v) + r1.w, dot(r2.xyz, v) + r2.w);
}


// The video module works in "nits / 10000" (pqToLinear) or absolute nits (pqToNits).
float3 pqToLinear(float3 e) { return pqEotf(e); }
float3 linearToPq(float3 y) { return pqInvEotf(y); }
float pqToNits(float e) { return pqEotf1(e) * PQ_MAX; }
float nitsToPq(float n) { return pqInvEotf1(n * (1.0 / PQ_MAX)); }


float gammaOf(int trc) {
  if (trc == TRC_GAMMA18) return 1.8;
  if (trc == TRC_GAMMA20) return 2.0;
  if (trc == TRC_GAMMA22) return 2.2;
  if (trc == TRC_GAMMA26) return 2.6;
  if (trc == TRC_GAMMA28) return 2.8;
  return 2.4;
}

// Includes the HLG OOTF.
float3 eotf(float3 v, TransferParams tp) {
  int trc = tp.trc;
  if (trc == TRC_LINEAR) {
    return v;
  } else if (trc == TRC_SRGB) {
    return srgbToLinear(max(v, 0.0));
  } else if (trc == TRC_PROPHOTO) {
    v = max(v, 0.0);
    return lerp(v / 16.0, pow(v, 1.8), step(16.0 / 512.0, v));
  } else if (trc == TRC_ST428) {
    return pow(max(v, 0.0), 2.6) * (52.37 / 48.0);
  } else if (trc == TRC_PQ) {
    return pqToLinear(v) * (PQ_MAX / SDR_WHITE);
  } else if (trc == TRC_HLG) {
    float3 e = hlgInvOetf(v);
    float ys = max(dot(tp.lum, e), 1e-6);
    return e * pow(ys, tp.p.y - 1.0) * tp.p.x;
  } else if (trc == TRC_VLOG) {
    return lerp((v - 0.125) / 5.6, pow(10.0, (v - VLOG_D) / VLOG_C) - VLOG_B, step(0.181, v));
  } else if (trc == TRC_SLOG1) {
    return pow(10.0, (v - SLOG_C) / SLOG_A) - SLOG_B;
  } else if (trc == TRC_SLOG2) {
    return (pow(10.0, (v - SLOG_C) / SLOG_A) - SLOG_B) * (219.0 / 155.0);
  }
  return pow(max(v, 0.0), gammaOf(trc));
}

// Includes the inverse HLG OOTF.
float3 oetf(float3 l, TransferParams tp) {
  int trc = tp.trc;
  if (trc == TRC_LINEAR) {
    return l;
  } else if (trc == TRC_SRGB) {
    return linearToSrgb(max(l, 0.0));
  } else if (trc == TRC_PROPHOTO) {
    l = max(l, 0.0);
    return lerp(l * 16.0, pow(l, 1.0 / 1.8), step(1.0 / 512.0, l));
  } else if (trc == TRC_ST428) {
    return pow(max(l, 0.0) * (48.0 / 52.37), 1.0 / 2.6);
  } else if (trc == TRC_PQ) {
    return linearToPq(l * (SDR_WHITE / PQ_MAX));
  } else if (trc == TRC_HLG) {
    float3 f = max(l / tp.p.x, 0.0);
    float yd = max(dot(tp.lum, f), 1e-6);
    float3 e = f * pow(yd, (1.0 - tp.p.y) / tp.p.y);
    return hlgOetf(e);
  } else if (trc == TRC_VLOG) {
    return lerp(5.6 * l + 0.125, VLOG_C * log10(max(l + VLOG_B, 1e-6)) + VLOG_D, step(0.01, l));
  } else if (trc == TRC_SLOG1) {
    return SLOG_A * log10(max(l + SLOG_B, 1e-6)) + SLOG_C;
  } else if (trc == TRC_SLOG2) {
    return SLOG_A * log10(max(l * (155.0 / 219.0) + SLOG_B, 1e-6)) + SLOG_C;
  }
  return pow(max(l, 0.0), 1.0 / gammaOf(trc));
}


float3 sigmoidize(float3 x, float center, float slope) {
  float offset = 1.0 / (1.0 + exp(slope * center));
  float scale = 1.0 / (1.0 + exp(slope * (center - 1.0))) - offset;
  float3 v = saturate(x) * scale + offset;
  return center - log(1.0 / v - 1.0) / slope;
}

float3 unsigmoidize(float3 x, float center, float slope) {
  float offset = 1.0 / (1.0 + exp(slope * center));
  float scale = 1.0 / (1.0 + exp(slope * (center - 1.0))) - offset;
  return (1.0 / (1.0 + exp(slope * (center - x))) - offset) / scale;
}


float3 spaceToLinear(float3 c, int space, TransferParams tp) {
  if (space == SPACE_NONLINEAR) return eotf(c, tp);
  if (space == SPACE_SIGMOID) return unsigmoidize(c, tp.p.z, tp.p.w);
  return c;
}

float3 linearToSpace(float3 c, int space, TransferParams tp) {
  if (space == SPACE_NONLINEAR) return oetf(c, tp);
  if (space == SPACE_SIGMOID) return sigmoidize(c, tp.p.z, tp.p.w);
  return c;
}

float4 unpremultiply(float4 c) {
  return c.a > 1e-6 ? float4(c.rgb / c.a, c.a) : float4(0.0, 0.0, 0.0, 0.0);
}

// Ordered dither value in [-0.5, 0.5)
float bayer8(float2 pixel) {
  uint x = uint(pixel.x) % 8u;
  uint y = uint(pixel.y) % 8u;
  y ^= x;
  uint m = (y & 1u) << 5 | (x & 1u) << 4 | (y & 2u) << 2 | (x & 2u) << 1 | (y & 4u) >> 1 | (x & 4u) >> 2;
  return (float(m) + 0.5) / 64.0 - 0.5;
}

#endif
