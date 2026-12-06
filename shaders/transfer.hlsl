#ifndef TRANSFER_HLSL_
#define TRANSFER_HLSL_

// HDR transfer functions shared by the 2D pipeline (color.hlsl) and the video module
// (video/video_common.hlsl). The C++ counterparts live in src/color_math.hpp.
//
// Linear light unit of both pipelines: 1.0 == SDR reference white == 203 nits (BT.2408).
// The PQ helpers work in "normalized nits": 1.0 == 10000 nits, the peak of the curve.

#define TF_PQ_MAX_NITS 10000.0
#define TF_SDR_WHITE_NITS 203.0

static const float TF_PQ_M1 = 2610.0 / 16384.0;
static const float TF_PQ_M2 = 2523.0 / 4096.0 * 128.0;
static const float TF_PQ_C1 = 3424.0 / 4096.0;
static const float TF_PQ_C2 = 2413.0 / 4096.0 * 32.0;
static const float TF_PQ_C3 = 2392.0 / 4096.0 * 32.0;

static const float TF_HLG_A = 0.17883277;
static const float TF_HLG_B = 0.28466892;
static const float TF_HLG_C = 0.55991073;

// PQ (SMPTE ST 2084) signal -> light, as a fraction of 10000 nits.
float3 pqEotf(float3 e) {
    float3 p = pow(saturate(e), 1.0 / TF_PQ_M2);
    return pow(max(p - TF_PQ_C1, 0.0) / (TF_PQ_C2 - TF_PQ_C3 * p), 1.0 / TF_PQ_M1);
}

float3 pqInvEotf(float3 y) {
    float3 ym = pow(max(y, 0.0), TF_PQ_M1);
    return pow((TF_PQ_C1 + TF_PQ_C2 * ym) / (1.0 + TF_PQ_C3 * ym), TF_PQ_M2);
}

// Scalar variants: half of the tone curves and the peak detector work on one channel only.
float pqEotf1(float e) {
    float p = pow(saturate(e), 1.0 / TF_PQ_M2);
    return pow(max(p - TF_PQ_C1, 0.0) / (TF_PQ_C2 - TF_PQ_C3 * p), 1.0 / TF_PQ_M1);
}

float pqInvEotf1(float y) {
    float ym = pow(max(y, 0.0), TF_PQ_M1);
    return pow((TF_PQ_C1 + TF_PQ_C2 * ym) / (1.0 + TF_PQ_C3 * ym), TF_PQ_M2);
}

// HLG (ARIB STD-B67) signal <-> scene light in [0, 1]; the OOTF is applied by the caller.
float3 hlgInvOetf(float3 e) {
    e = max(e, 0.0);
    float3 lo = e * e / 3.0;
    float3 hi = (exp((e - TF_HLG_C) / TF_HLG_A) + TF_HLG_B) / 12.0;
    return lerp(lo, hi, step(0.5, e));
}

float3 hlgOetf(float3 l) {
    l = max(l, 0.0);
    float3 lo = sqrt(3.0 * l);
    float3 hi = TF_HLG_A * log(max(12.0 * l - TF_HLG_B, 1e-6)) + TF_HLG_C;
    return lerp(lo, hi, step(1.0 / 12.0, l));
}

// sRGB / IEC 61966-2-1, extended to negative values by symmetry (wide-gamut sources can go
// outside [0, 1] once converted to a narrower space).
float3 srgbToLinear(float3 c) {
    float3 s = sign(c);
    c = abs(c);
    return s * lerp(pow((c + 0.055) / 1.055, 2.4), c / 12.92, float3(c <= 0.04045));
}

float3 linearToSrgb(float3 c) {
    float3 s = sign(c);
    c = abs(c);
    return s * lerp(1.055 * pow(c, 1.0 / 2.4) - 0.055, c * 12.92, float3(c <= 0.0031308));
}

#endif
