#ifndef DITHERING_HLSL_
#define DITHERING_HLSL_

// Bayer 8x8 threshold in [-0.5, 0.5).
float BayerThreshold8x8(float2 dest) {
    uint x = uint(dest.x) % 8;
    uint y = uint(dest.y);
    y ^= x;

    uint m = (y & 1) << 5 |
             (x & 1) << 4 |
             (y & 2) << 2 |
             (x & 2) << 1 |
             (y & 4) >> 1 |
             (x & 4) >> 2;

    return float(m) * (1.0 / 64.0) - (63.0 / 128.0);
}

// `scale` is one LSB of the target: 1/255 for 8-bit, 1/1023 for 10-bit, 0 for float targets.
// A negative scale means the target stores linear values in an sRGB-encoded format
// (*_SRGB): the dither is applied in the encoded domain so it stays one LSB everywhere.
float4 OrderedDither8x8(float4 color, float2 dest, float scale) {
    if (scale == 0.0) return color;
    float t = BayerThreshold8x8(dest);
    if (scale > 0.0) {
        color.rgb += t * scale * color.a;
        return color;
    }
    // Premultiplied linear -> encoded, dither, back.
    if (color.a <= 0.0) return color;
    float3 c = color.rgb / color.a;
    float3 enc = lerp(1.055 * pow(abs(c), 1.0 / 2.4) - 0.055, c * 12.92, float3(c <= 0.0031308));
    enc += t * (-scale);
    float3 lin = lerp(pow((abs(enc) + 0.055) / 1.055, 2.4), enc / 12.92, float3(enc <= 0.04045));
    color.rgb = lin * color.a;
    return color;
}

#endif
