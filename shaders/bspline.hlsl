#ifndef BSPLINE_HLSL_
#define BSPLINE_HLSL_

// Cubic B-spline reconstruction through 4 bilinear fetches (smooth and non-negative: ideal for
// upsampling the low-resolution levels of a blur pyramid without the diamond pattern of plain
// bilinear). This header holds the weights and tap positions; the fetches stay in the shader,
// which knows how to sample its own texture (tiling, clamping, decal fade).
//
//   BSpline4 b = bspline4(uv, texel);
//   float4 c = b.g0.y * (b.g0.x * FETCH(float2(b.h0.x, b.h0.y)) + b.g1.x * FETCH(float2(b.h1.x, b.h0.y)))
//            + b.g1.y * (b.g0.x * FETCH(float2(b.h0.x, b.h1.y)) + b.g1.x * FETCH(float2(b.h1.x, b.h1.y)));

struct BSpline4 {
    float2 h0; // uv of the first tap (x and y)
    float2 h1; // uv of the second tap
    float2 g0; // weight of the first tap
    float2 g1; // weight of the second tap
};

// `texel` is 1/texture_size.
BSpline4 bspline4(float2 uv, float2 texel) {
    float2 p = uv / texel - 0.5;
    float2 i = floor(p);
    float2 f = p - i;
    float2 f2 = f * f;
    float2 f3 = f2 * f;
    float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    float2 w3 = f3 / 6.0;
    BSpline4 r;
    r.g0 = w0 + w1;
    r.g1 = w2 + w3;
    r.h0 = (i - 1.0 + w1 / r.g0 + 0.5) * texel;
    r.h1 = (i + 1.0 + w3 / r.g1 + 0.5) * texel;
    return r;
}

#endif
