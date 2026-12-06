#ifndef REGFX_CLIP_MASK_HLSL
#define REGFX_CLIP_MASK_HLSL

// Where a fragment reads the clip mask. `m` is the varying the vertex stage fills from
// u_maskMatrix0 / u_maskMatrix1: xy is their affine map of the device position, zw their w.
//
// w == 0: xy is the mask UV as is.
//
// w >= 0.5 (a "folded" mask, see ClipMaskCache::getOrCreateFoldMask): the texture holds only
// the four corners of a rounded rect, pushed together. xy is the position relative to the
// center of the clip rect in units of the texture size, and w - 1 the half-size of the
// straight middle that the texture leaves out, in the same units. Taking the middle out
// maps every point of the rect onto the texture: one small mask serves a clip of any size.
float2 ClipMaskUV(float4 m) {
    float2 folded = 0.5 + sign(m.xy) * max(abs(m.xy) - (m.zw - 1.0), 0.0);
    return (m.z >= 0.5) ? folded : m.xy;
}

#endif
