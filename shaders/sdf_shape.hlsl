#ifndef SDF_SHAPE_HLSL_
#define SDF_SHAPE_HLSL_

// `steps` everywhere below are the local steps of one device pixel along the device x and y
// axes (LocalPixelSteps). The vertex stage works them out once per instance; the fragment
// stage only reads them where it works out a coverage, so that a pixel inside a shape pays
// nothing for them.

float sdRoundedBox(float2 p, float2 b, float4 r) {
    r.xy = (p.x > 0.0) ? r.xy : r.zw;
    r.x = (p.y > 0.0) ? r.x : r.y;
    float2 q = abs(p) - b + r.x;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r.x;
}

float sdCircle(float2 p, float r) {
    return length(p) - r;
}

float sdLine(float2 p, float2 a, float2 b, float half_thickness, uint capType) {
    float2 pa = p - a;
    float2 ba = b - a;
    float h = clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0);
    float dist = length(pa - ba * h);
    float lineDist = dist - half_thickness;

    if (capType == LINE_CAP_BUTT) {
        if (h <= 0.0 || h >= 1.0) return length(p - (h <= 0.0 ? a : b)) - half_thickness;
    } else if (capType == LINE_CAP_ROUND) {
        if (h <= 0.0) return length(p - a) - half_thickness;
        if (h >= 1.0) return length(p - b) - half_thickness;
    } else if (capType == LINE_CAP_SQUARE) {
        float2 dir = normalize(ba);
        float2 extendedA = a - dir * half_thickness;
        float2 extendedB = b + dir * half_thickness;
        float2 extendedBA = extendedB - extendedA;
        float extendedH = clamp(dot(p - extendedA, extendedBA) / dot(extendedBA, extendedBA), 0.0, 1.0);
        float2 extendedClosest = extendedA + extendedH * extendedBA;
        return length(p - extendedClosest) - half_thickness;
    }

    return lineDist;
}

float RectCoverage(float2 p, float2 half_b, float2 pixel_size) {
    float2 half_px = pixel_size * 0.5;
    float left = clamp((p.x + half_b.x + half_px.x) / pixel_size.x, 0.0, 1.0);
    float right = clamp((half_b.x - p.x + half_px.x) / pixel_size.x, 0.0, 1.0);
    float bottom = clamp((p.y + half_b.y + half_px.y) / pixel_size.y, 0.0, 1.0);
    float top = clamp((half_b.y - p.y + half_px.y) / pixel_size.y, 0.0, 1.0);
    return left * right * bottom * top;
}

// Corner radius for the quadrant that p lies in. Layout: x = tl, y = tr, z = bl, w = br.
float SelectCornerRadius(float2 p, float4 rounding) {
    float2 top_or_bottom = (p.y <= 0.0) ? rounding.xy : rounding.zw;
    return (p.x <= 0.0) ? top_or_bottom.x : top_or_bottom.y;
}

// The share of a pixel inside a straight edge, exactly: what a box filter of one pixel gives.
// `d` is the signed distance at the pixel centre (< 0 inside) and `g` how much it changes over
// one pixel along device x and along device y. Over the pixel the distance is
// d + g.x X + g.y Y with X, Y uniform in [-1/2, 1/2]; that sum has a trapezoid for its density,
// and the coverage is its distribution function at 0: a parabola over the shorter of |g.x|,
// |g.y| at either end, a line between them. Its support, |g.x| + |g.y| wide, is the width of
// the anti-aliased edge (the inside of a split fill and the shadow cut-out rely on where it
// ends, see PAPER.md INV-2).
//
// What depends on g alone is an EdgeRamp: two edges along the same direction (the sides of a
// slab, the two edges of a stroke) share one.
struct EdgeRamp {
    float span; // |g.x| + |g.y|
    float h;    // the shorter of them, kept a thousandth of the longer at least: an edge on the
                // axis is a line, and one reciprocal serves the parabola and the line
    float inv;  // 1 / (2 w h)
};

EdgeRamp MakeEdgeRamp(float2 g) {
    const float2 a = abs(g);
    const float w = max(max(a.x, a.y), 1e-12);
    EdgeRamp r;
    r.h = max(min(a.x, a.y), w * 1e-3);
    r.span = w + r.h;
    r.inv = rcp(2.0 * w * r.h);
    return r;
}

float EdgeCoverageOf(float d, EdgeRamp r) {
    // How far into the ramp, from its outer end, and from whichever end is nearer.
    const float t = clamp(0.5 * r.span - d, 0.0, r.span);
    const float s = min(t, r.span - t);
    // s^2 / (2wh) over the parabola, (s - h/2) / w = (2s - h) h / (2wh) along the line.
    const float low = (s < r.h ? s * s : (2.0 * s - r.h) * r.h) * r.inv;
    return (t < 0.5 * r.span) ? low : 1.0 - low;
}

float EdgeCoverage(float d, float2 g) {
    // A pixel half the ramp or more away from the edge is all on one side: no reciprocal for
    // it. Most pixels of a shape that is not split (a shadow, a small shape) are.
    [branch] if (abs(d) >= 0.5 * (abs(g.x) + abs(g.y))) {
        return d < 0.0 ? 1.0 : 0.0;
    }
    return EdgeCoverageOf(d, MakeEdgeRamp(g));
}

// The local steps of one device pixel along device x (xy) and along device y (zw): the
// columns of the inverse of the instance transform, what ddx(localpos), ddy(localpos) give in
// the fragment stage. The transform of an instance is affine, so they are the same for every
// pixel and the vertex stage works them out once (rows of the transform:
// device = (dot(t0.xy, local) + t0.z, dot(t1.xy, local) + t1.z)). Derivatives in the fragment
// stage would cost an edge pixel a third more; this asks the instance transform to map to
// target texels (PAPER.md INV-1).
float4 LocalPixelSteps(float3 t0, float3 t1) {
    const float det = t0.x * t1.y - t0.y * t1.x;
    const float inv_det = det / max(det * det, 1e-24);
    return float4(t1.y, -t1.x, -t0.y, t0.x) * inv_det;
}

// 1 / the larger of the lengths of the two steps: the larger size of a device pixel in local
// units, inverted.
float InvMaxPixel(float4 steps) {
    return rsqrt(max(max(dot(steps.xy, steps.xy), dot(steps.zw, steps.zw)), 1e-24));
}

// Signed distance to a rounded rect (< 0 inside) and how much it changes over one device
// pixel along x and along y (EdgeCoverage). The gradient of the distance is the normal of the
// edge it measures, radial on an arc and axial on a side, which meet without a jump; its
// change over a pixel is that normal against the steps of the pixel (LocalPixelSteps).
//
// EdgeCoverage takes the edge through a pixel for a straight line. On a side it is one; on an
// arc the distance grows along the tangent too, by t^2 / (2 rho) at a tangential offset t from
// the pixel centre, rho the distance from the centre of the arc. Over the pixel that is
// E[t^2] / (2 rho) on average, E[t^2] = |gt|^2 / 12 for gt the change of t over a device pixel
// along x and y: the distance is moved out by that much, and the coverage of the arc is what
// the straight edge gives there. It halves the error an arc of a few pixels has (radius 4: 7
// levels of 255 at most against a 64x64-sample reference, 3 with it; radius 8: 4 and 2), for
// any edge of the field (the inner edge of a stroke has its own, smaller radius, and rho is
// that radius near it). Below half a pixel rho is held at half a pixel, where the series stops
// being one. Nothing changes off the arcs: the shift is 0 on a side, and for a square corner,
// which is measured to its corner point and has no arc.
void RoundedRectDistance(float2 p, float2 half_b, float r, float4 steps, out float d, out float2 g) {
    const float2 q = abs(p) - half_b + r;
    const float2 q_pos = max(q, 0.0);
    const float q_len2 = dot(q_pos, q_pos);
    const float inv_q_len = rsqrt(max(q_len2, 1e-14));
    const float rho = q_len2 * inv_q_len;
    d = min(max(q.x, q.y), 0.0) + rho - r;
    const bool arc = q.x > 0.0 && q.y > 0.0;
    float2 n = arc ? q_pos * inv_q_len : ((q.x > q.y) ? float2(1.0, 0.0) : float2(0.0, 1.0));
    n *= float2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
    g = float2(dot(n, steps.xy), dot(n, steps.zw));
    [branch] if (arc && r > 0.0) {
        const float2 gt = float2(dot(float2(-n.y, n.x), steps.xy), dot(float2(-n.y, n.x), steps.zw));
        d += dot(gt, gt) / (24.0 * max(rho, 0.5 * (abs(g.x) + abs(g.y))));
    }
}

// The coverage of a band between the edge at d = 0 and the one at d = -width (a stroke: it
// lies inside its rect), d changing by g over a pixel. A pixel half the ramp or more away from
// both edges is all in or all out: no reciprocal for it. A band at least as wide as the ramp
// has one of its edges in a pixel at most, the nearer: one evaluation. A thinner one is the
// difference of the two, exact too.
float BandCoverage(float d, float width, float2 g) {
    const float half_span = 0.5 * (abs(g.x) + abs(g.y));
    const float from_middle = abs(d + 0.5 * width); // distance from the middle of the band
    [branch] if (from_middle >= 0.5 * width + half_span) return 0.0;
    [branch] if (from_middle <= 0.5 * width - half_span) return 1.0;
    const EdgeRamp ramp = MakeEdgeRamp(g);
    [branch] if (width >= ramp.span) {
        return EdgeCoverageOf(from_middle - 0.5 * width, ramp);
    }
    return EdgeCoverageOf(d, ramp) - EdgeCoverageOf(d + width, ramp);
}

// A rect with square corners is the intersection of two slabs, and its coverage the product
// of theirs: exact without rotation, where the two are independent, close with it. The
// distance to the corner point would make a square corner a round one a pixel across. A slab
// is a band across its axis (BandCoverage): local x changes by steps.xz over a device pixel,
// local y by steps.yw.
float SharpRectCoverage(float2 p, float2 half_b, float4 steps) {
    const float slab_x = BandCoverage(abs(p.x) - half_b.x, 2.0 * half_b.x, steps.xz);
    [branch] if (slab_x <= 0.0) return 0.0;
    const float slab_y = BandCoverage(abs(p.y) - half_b.y, 2.0 * half_b.y, steps.yw);
    return max(slab_x, 0.0) * max(slab_y, 0.0);
}

// Coverage of a rounded rect with the corner radii `rounding` (SelectCornerRadius), the same
// for the whole primitive. A rect with some square corners and some round ones measures its
// square ones as the distance to the corner point.
float RoundedRectCoverage(float2 p, float2 half_b, float4 rounding, float4 steps) {
    [branch] if (all(rounding <= 0.0)) {
        return SharpRectCoverage(p, half_b, steps);
    }
    float d;
    float2 g;
    RoundedRectDistance(p, half_b, SelectCornerRadius(p, rounding), steps, d, g);
    return EdgeCoverage(d, g);
}

// A stroke lies inside the rect: the band between the edge and the edge moved in by
// 2 * half_thickness.
float RoundedRectStrokeCoverage(float2 p, float2 half_b, float4 rounding, float half_thickness, float4 steps) {
    [branch] if (all(rounding <= 0.0)) {
        return SharpRectCoverage(p, half_b, steps) - SharpRectCoverage(p, half_b - 2.0 * half_thickness, steps);
    }
    float d;
    float2 g;
    RoundedRectDistance(p, half_b, SelectCornerRadius(p, rounding), steps, d, g);
    return BandCoverage(d, 2.0 * half_thickness, g);
}

// A fill and its border drawn as one shape (sdf_border.frag.hlsl): the coverage of the rounded
// rect (`outer`) and of the same rect moved in by `width` (`inner`, the part of the fill the
// border leaves), both from one distance and one ramp. inner <= outer, and outer - inner is
// what RoundedRectStrokeCoverage gives for the border alone. Square corners are slabs, the
// inner rect the outer one moved in by the width, as for a stroke.
void RoundedRectFillBorderCoverage(float2 p, float2 half_b, float4 rounding, float width, float4 steps,
                                   out float outer, out float inner) {
    [branch] if (all(rounding <= 0.0)) {
        outer = SharpRectCoverage(p, half_b, steps);
        inner = min(SharpRectCoverage(p, max(half_b - width, 0.0), steps), outer);
        return;
    }
    float d;
    float2 g;
    RoundedRectDistance(p, half_b, SelectCornerRadius(p, rounding), steps, d, g);
    const float half_span = 0.5 * (abs(g.x) + abs(g.y));
    // All of the pixel is inside the inner edge (most of an unsplit shape), or outside the outer
    // one: no reciprocal for it.
    [branch] if (d + width <= -half_span) {
        outer = 1.0;
        inner = 1.0;
        return;
    }
    [branch] if (d >= half_span) {
        outer = 0.0;
        inner = 0.0;
        return;
    }
    const EdgeRamp ramp = MakeEdgeRamp(g);
    outer = d <= -half_span ? 1.0 : EdgeCoverageOf(d, ramp);
    inner = d + width >= half_span ? 0.0 : EdgeCoverageOf(d + width, ramp);
}

// True where a rounded rect covers its pixel completely, so that the coverage is 1 without
// the distance math: at least a pixel inside of every edge and outside of the square each
// rounded corner lives in. `r` is the corner radius of the quadrant of p.
bool RoundedRectInterior(float2 p, float2 half_b, float r, float max_px) {
    float2 q = abs(p) - half_b;
    return max(q.x, q.y) <= -max_px && min(q.x, q.y) <= -r;
}


#endif
