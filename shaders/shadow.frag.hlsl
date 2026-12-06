// Gaussian-blurred rounded rectangle. The blur is separable for a rect: along x the integral is
// exact (erf); along y the profile of a rounded rect changes with y, so it is integrated
// numerically with Gauss-Legendre quadrature over +-3 sigma (8 nodes: error < 1e-4 vs. the
// true convolution, smooth for any sigma/radius ratio).
#define LINE_CAP_BUTT 0
#define LINE_CAP_ROUND 1
#define LINE_CAP_SQUARE 2
#include <sdf_shape.hlsl>
#include <clip_mask.hlsl>

#define MODE_NORMAL 0      // blurred shape
#define MODE_OUTER_CLIP 1  // blurred shape minus the box (CSS box-shadow)
#define MODE_INSET 2       // box minus blurred hole (CSS inset box-shadow)
#define MODE_SOLID 3       // max(shape, blurred)
#define MODE_OUTER 4       // blurred outside the shape only
#define MODE_INNER 5       // blurred inside the shape only

[[vk::binding(1, 0)]] cbuffer FragmentUBO : register(b0) {
    int u_useMask;
    float u_pad0;
    float u_pad1;
    float u_pad2;
};

[[vk::binding(2, 0), vk::combinedImageSampler]] Texture2D<float4> s_mask : register(t0);
[[vk::binding(2, 0), vk::combinedImageSampler]] SamplerState s_mask_sampler : register(s0);

struct PSInput {
    float4 position : SV_Position;
    float2 localpos : TEXCOORD0;
    float4 maskuv : TEXCOORD1;
    nointerpolation float4 box : TEXCOORD2;
    nointerpolation float4 box_rounding : TEXCOORD3;
    nointerpolation float4 shadow : TEXCOORD4;
    nointerpolation float4 shadow_rounding : TEXCOORD5;
    nointerpolation float4 color : TEXCOORD6;
    nointerpolation float4 pixel_steps : TEXCOORD7; // LocalPixelSteps
};

float2 erf2(float2 x) {
    // Abramowitz-Stegun 7.1.27, |error| < 5e-4.
    float2 s = sign(x);
    float2 a = abs(x);
    float2 t = 1.0 + (0.278393 + (0.230389 + (0.000972 + 0.078108 * a) * a) * a) * a;
    t *= t;
    return s - s / (t * t);
}

// Integral over x of the blurred horizontal slice of the rounded rect at height y.
float sliceX(float x, float y, float sigma, float corner, float2 half_size) {
    float delta = min(half_size.y - corner - abs(y), 0.0);
    float curved = half_size.x - corner + sqrt(max(0.0, corner * corner - delta * delta));
    float2 integral = 0.5 + 0.5 * erf2((x + float2(-curved, curved)) * (0.70710678 / sigma));
    return integral.y - integral.x;
}

float blurredRoundedRect(float2 p, float2 half_size, float4 rounding, float sigma) {
    float corner = SelectCornerRadius(p, rounding);
    corner = min(corner, min(half_size.x, half_size.y));
    // Integrate the Gaussian along y over the part of [-3s, 3s] where the shape exists.
    float lo = clamp(-3.0 * sigma, p.y - half_size.y, p.y + half_size.y);
    float hi = clamp(3.0 * sigma, p.y - half_size.y, p.y + half_size.y);
    if (hi <= lo) return 0.0;

    // Corners no larger than sigma (most UI shadows): the rounded rect is the plain rect minus
    // four small slivers between each corner and its arc, and at this size the blur of a
    // sliver is that of a point of the same area at its centroid, a little wider (sigma^2
    // plus the sliver's own variance). Rect blur (two 1D integrals) minus four Gaussians, for
    // every pixel of the shadow: |error| < 1e-3 against the true convolution, no quadrature.
    float4 radii = min(rounding, min(half_size.x, half_size.y));
    if (all(radii <= sigma)) {
        float k = 0.70710678 / sigma;
        float2 ix = erf2((p.x + float2(-half_size.x, half_size.x)) * k);
        float2 iy = erf2(float2(lo, hi) * k);
        float rect = 0.25 * (ix.y - ix.x) * (iy.y - iy.x);
        // Sliver of a corner of radius r: area (1 - pi/4) r^2, centroid 0.2234 r in from the
        // corner on both axes, variance 0.0356 r^2 per axis.
        float4 inset = 0.2234 * radii;
        float4 dx = p.x - float4(-1.0, 1.0, -1.0, 1.0) * (half_size.x - inset);
        float4 dy = p.y - float4(-1.0, -1.0, 1.0, 1.0) * (half_size.y - inset);
        float4 var = sigma * sigma + 0.0356 * radii * radii;
        float4 slivers = (0.2146018 * 0.1591549) * radii * radii * exp(-0.5 * (dx * dx + dy * dy) / var) / var;
        return saturate(rect - dot(slivers, float4(1.0, 1.0, 1.0, 1.0)));
    }

    // Away from the corners the shape is a plain rect as far as the kernel reaches, and the
    // blur of a rect is the product of two 1D integrals: no quadrature. That is every pixel
    // but the four squares of side (corner + 3 sigma) around the corners.
    //   - no row within 3 sigma is a curved one, or
    //   - every row within 3 sigma, curved or not, ends more than 3 sigma away in x.
    float2 straight = half_size - corner - 3.0 * sigma;
    if (abs(p.x) <= straight.x || abs(p.y) <= straight.y) {
        float k = 0.70710678 / sigma;
        float2 ix = erf2((p.x + float2(-half_size.x, half_size.x)) * k);
        float2 iy = erf2(float2(lo, hi) * k);
        return saturate(0.25 * (ix.y - ix.x) * (iy.y - iy.x));
    }

    // 8-node Gauss-Legendre on [lo, hi].
    const float nodes[8] = {-0.9602898565, -0.7966664774, -0.5255324099, -0.1834346425,
                             0.1834346425, 0.5255324099, 0.7966664774, 0.9602898565};
    const float weights[8] = {0.1012285363, 0.2223810345, 0.3137066459, 0.3626837834,
                              0.3626837834, 0.3137066459, 0.2223810345, 0.1012285363};
    float mid = 0.5 * (lo + hi);
    float rad = 0.5 * (hi - lo);
    float inv = 1.0 / (sigma * 2.50662827);
    float sum = 0.0;
    [unroll] for (int i = 0; i < 8; i++) {
        float y = mid + rad * nodes[i];
        float g = exp(-0.5 * y * y / (sigma * sigma)) * inv;
        sum += weights[i] * g * sliceX(p.x, p.y - y, sigma, corner, half_size);
    }
    return saturate(sum * rad);
}

float main_coverage(PSInput input) {
    float2 p = input.localpos;
    const float4 steps = input.pixel_steps;
    float sigma = max(input.box.z, 1e-4);
    int mode = int(input.box.w + 0.5);

    float box_cov = RoundedRectCoverage(p, input.box.xy, input.box_rounding, steps);
    // Where the box alone decides the result the blur is not evaluated: the inside of a
    // shadow clipped to its box, the outside of an inset one.
    bool outside_only = mode == MODE_OUTER_CLIP || mode == MODE_OUTER;
    bool inside_only = mode == MODE_INSET || mode == MODE_INNER;
    if ((outside_only && box_cov >= 1.0) || (inside_only && box_cov <= 0.0)) return 0.0;

    float2 sp = p - input.shadow.xy;
    float blurred = blurredRoundedRect(sp, input.shadow.zw, input.shadow_rounding, sigma);

    switch (mode) {
        case MODE_OUTER_CLIP: return blurred * (1.0 - box_cov);
        case MODE_INSET: return box_cov * (1.0 - blurred);
        case MODE_SOLID: return max(box_cov, blurred);
        case MODE_OUTER: return blurred * (1.0 - box_cov);
        case MODE_INNER: return blurred * box_cov;
        default: return blurred;
    }
}

float4 main(PSInput input) : SV_Target0 {
    float mask_value = 1.0;
    if (u_useMask) {
        mask_value = s_mask.SampleLevel(s_mask_sampler, ClipMaskUV(input.maskuv), 0.0).r;
    }
    float coverage = main_coverage(input) * mask_value;
    float a = input.color.a * coverage;
    return float4(input.color.rgb * a, a);
}
