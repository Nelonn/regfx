#ifndef SDF_FILL_HLSL_
#define SDF_FILL_HLSL_

#include <dithering.hlsl>

// With FM_LINEAR / FM_RADIAL: the colors are a row of the gradient ramp texture instead of a
// lerp of two (a gradient of more than two stops, or of stops that are not at 0 and 1). Only
// set for the programs that have the texture; GradientT() takes the mode without it.
#define FM_LUT 4

// Solid / linear / radial fill shared by the SDF and glyph shaders.
// gradient_data: xy = start, zw = direction (end - start), in centerpos space.
float GradientT(uint fill_mode, float4 gradient_data, float2 pos) {
    float2 rel = pos - gradient_data.xy;
    float2 dir = gradient_data.zw;
    float dir_len2 = dot(dir, dir);
    if (dir_len2 <= 0.0) return 0.0;
    if (fill_mode == FM_LINEAR) {
        return dot(rel, dir) / dir_len2;
    }
    // Radial: |rel| / |dir| == sqrt(dot(rel, rel) / dot(dir, dir)), one sqrt instead of two.
    return sqrt(dot(rel, rel) / dir_len2);
}

// Dithers an unpremultiplied color. `dither_scale` is one LSB of the target (see
// OrderedDither8x8), 0 for none.
float4 DitherFill(float4 c, float2 frag_coord, float dither_scale) {
    if (dither_scale == 0.0) return c;
    // Dither works on premultiplied values; the caller premultiplies after coverage.
    float4 p = OrderedDither8x8(float4(c.rgb * c.a, c.a), frag_coord, dither_scale);
    return c.a > 0.0 ? float4(p.rgb / c.a, c.a) : c;
}

// Unpremultiplied result. `dither_scale` is one LSB of the target (see OrderedDither8x8).
float4 ComputeFill(uint fill_mode, float4 color, float4 gradient_color, float4 gradient_data, float2 pos, float2 frag_coord, float dither_scale) {
    if (fill_mode == FM_SOLID) {
        return color;
    }
    if (fill_mode == FM_LINEAR || fill_mode == FM_RADIAL) {
        float t = saturate(GradientT(fill_mode, gradient_data, pos));
        float4 c = lerp(color, gradient_color, t);
        return DitherFill(c, frag_coord, dither_scale);
    }
    return float4(0.0, 0.0, 0.0, 0.0);
}

// Same as ComputeFill but without dithering (glyph coverage is already the dominant noise source).
float4 ComputeFillNoDither(uint fill_mode, float4 color, float4 gradient_color, float4 gradient_data, float2 pos) {
    if (fill_mode == FM_SOLID) {
        return color;
    }
    if (fill_mode == FM_LINEAR || fill_mode == FM_RADIAL) {
        return lerp(color, gradient_color, saturate(GradientT(fill_mode, gradient_data, pos)));
    }
    return float4(0.0, 0.0, 0.0, 0.0);
}

#endif
