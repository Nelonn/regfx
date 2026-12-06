# regfx: Rendering Techniques

## Abstract

regfx is a 2D renderer for user interfaces. It draws every primitive as a single instanced quad
and evaluates all geometry analytically in the fragment stage: there is no tessellation, no
stencil, no MSAA and no compute. This document describes the techniques that make that approach
fast and exact: order-preserving batching of non-adjacent draws, anisotropic anti-aliasing of
signed-distance shapes, a cost model for fragment work and the CPU-side geometry splitting that
follows from it, closed-form box shadows, linear-light text coverage, a hierarchy of clip
representations, and sparse-tile path coverage. It closes with the invariants these techniques
depend on, their known limitations, and the alternatives that were measured and rejected.

All figures were taken on an RTX 5060 under Direct3D 12 in November 2026.

## Contents

1. [Overview](#1-overview)
2. [Batching](#2-batching)
3. [Anti-aliased shapes](#3-anti-aliased-shapes)
4. [Fragment cost model](#4-fragment-cost-model)
5. [Shadows](#5-shadows)
6. [Text](#6-text)
7. [Clipping](#7-clipping)
8. [Paths](#8-paths)
9. [Invariants](#9-invariants)
10. [Limitations](#10-limitations)
11. [Rejected alternatives](#11-rejected-alternatives)

---

## 1. Overview

Rendering a frame has two phases.

```
record                          encode
------                          ------
draw calls  ->  commands   ->   segments  ->  batches  ->  instanced draws in render passes
                + instance      (one pass     (one draw
                + clip           each)         each)
```

**Recording** draws nothing. Every draw call becomes a command: a kind of content (which
program, which textures and uniforms) plus one instance (a transform and the parameters of the
shape). **Encoding** reorders the recorded commands into as few instanced draws as possible and
emits them.

Two properties hold throughout and the rest of the document builds on them:

- **One primitive is one quad.** A rounded rect, a glyph, a shadow or a tile of a path is four
  vertices and one instance. Everything that gives it a shape is computed per pixel.
- **The same shading code runs everywhere.** The techniques need only instancing and ordinary
  blending, so they run unchanged on Direct3D 12, Vulkan, Metal and OpenGL 3.3 / GLES 3.0.

---

## 2. Batching

A UI frame is thousands of small draws that mostly differ in position and colour. Its cost is
dominated by the number of draw calls and state changes, not by pixels. Because the whole frame
is recorded before anything is drawn, it can be reordered: draws that bind the same state are
collected into one instanced draw **even when they are not adjacent in the recording**, as long
as that cannot change the picture.

A grid of cards, each a background, an icon from one atlas and a line of text, is recorded as
interleaved background / icon / text draws. Cards that do not touch each other end up in the
same three batches, however many of them there are.

### 2.1 Recording

- **Commands are small where they can be.** Only the state common to all kinds is stored in
  every command; what a specific kind binds follows it, so a rectangle does not carry the room
  an image needs. Commands never move once recorded and are referred to by address.
- **A run of glyphs is one command.** The glyphs of one text draw that share an atlas page are a
  single command holding a range of instances. A page of text is thousands of glyphs that differ
  in nothing but the instance. A colour glyph ends the run, because what was drawn before it
  must stay under it.
- **Culling happens while recording.** A command outside the clip bounds, or one the clip masks
  remove entirely, is never stored. A run of draws under the same clip shares one description of
  it instead of copying it.

### 2.2 Segments

A **layer** is a render target: the surface or an offscreen layer. A layer's commands are
divided into **segments**. A segment is a run of draws that may be reordered freely and is
encoded as exactly one render pass.

A new segment is needed only when order matters against something outside the pass, which is
when the target itself is read:

- a **destination copy**, for blend modes that read what is underneath, or
- the **backdrop** of a child layer.

A read must see the target as it is at that point in the recording, and reads execute before
the pass of their segment.

Each segment tracks the regions it has written (up to 64 rects, then "everything"). A read joins
the current segment if nothing has been written under the region it reads; otherwise it opens a
new one. Reads that do not overlap earlier draws therefore cost no extra pass: several backdrops
in a row, such as a toolbar and a tab bar over one page, end the parent's pass once rather than
once each.

### 2.3 Batch formation

Within a segment, commands are assigned to batches in recording order under one rule:

> A command may join a batch only if no batch drawn **after** that batch contains a command it
> overlaps.

Inside a batch, instances are drawn in recording order, so sharing a batch with an overlapped
command is safe. Joining an earlier batch would put the command underneath something it should
cover.

**Overlap grid.** Finding the latest batch a command overlaps must not be a search over earlier
commands. The surface is divided into cells (32 px by default, at most 512 × 512 of them), and
each cell stores the highest batch index that has drawn into it. For a command:

1. Take the maximum over the cells its bounds touch. That is the oldest batch it may join.
2. After assignment, raise those cells to its batch.

The test is conservative. Sharing a cell counts as overlap, which can cost a batch but never
correctness. Cells carry a frame stamp, so resetting the grid for the next segment is O(1)
rather than a clear. Batch indices in the grid are 16-bit; past 65 535 batches a cell saturates
to "somewhere from here on", and a command may then only join the newest batch or open its own.

**Candidate lookup.** Among the batches a command is allowed to join, it takes the newest
compatible one. Walking every batch would make a scene of thousands of unique textures
quadratic. Batches are therefore chained by a hash of what can never differ within a batch
(kind, blend mode, primary texture, clip mask texture; 1024 slots). The search walks only the
chain of the command's own slot, newest first, and stops at the oldest allowed batch. Commands
in different slots can never share a batch; a hash collision only lengthens a walk.

**Compatibility.** Two commands are compatible when everything a batch binds once is equal.
Whatever varies per instance is ignored:

| Kind | Must match | Free per instance |
|---|---|---|
| SDF shape | Fill mode, gradient (if any) | Colour, shape, size, radii, stroke width, transform |
| Textured SDF shape | Texture, sampler, fill | As above |
| Image | Texture, sampler, destination copy, colour pipeline | Transform, UVs, rounding |
| Glyphs | Atlas page | Glyph, colour, position |
| Shadow | Nothing but the clip | Everything |
| Path | Segment data, fill texture | Colour, fill rule, geometry |

The kind, the blend mode and the clip must also be equal. In practice all solid fills of a
segment share a batch regardless of shape, and so do all solid paths.

**Scissors.** Commands with different scissors can still share a batch, which is then drawn
under the union of their clip bounds. The merge is refused whenever the union would uncover
pixels that either scissor had cut away. A command whose scissor *is* its shape never merges
across scissors ([INV-7](#recording)).

### 2.4 Instance data

Batches are formed in two passes over the segment, with no per-batch containers:

1. **Assign.** Each command gets a batch index, and each batch accumulates the byte size of its
   instances.
2. **Write.** Batch offsets are a prefix sum. Instances are then written into one contiguous
   buffer, batch after batch.

A glyph run expands into its range of instances. A path batch stores no instances of its own,
only ranges into the tile instances produced by the path rasteriser; consecutive paths form one
contiguous range and therefore one draw.

The buffer is uploaded to the GPU in long writes covering many neighbouring batches (up to
256 KiB each), and every batch receives a view into the upload. Upload memory is write-combined:
one long write is far cheaper than many short ones, each of which is a flush of its own.

### 2.5 Pass encoding

Each segment becomes one render pass. Three things keep it small:

- **Redundant binds are elided.** The encoder remembers what the pass has bound. A batch hands
  over only what differs from the previous one, usually a texture and its instance range,
  instead of a pipeline, three textures, two samplers and two uniform blocks.
- **Uniform blocks are deduplicated.** Consecutive batches mostly carry identical blocks (the
  same target matrix, the same kind of fill). An identical block is not written again, and the
  bind that would follow is recognised as already in place.
- **The render area is minimal.** A pass that preserves the target declares the union of its
  batch scissors, so a tile-based GPU loads and stores only those tiles. A pass with nothing to
  draw and nothing to clear is not emitted.

### 2.6 Steady state

Recording and encoding a frame that resembles the previous one allocates nothing. Command
storage, segment lists, the instance buffer, the grid and the hash chains keep their capacity,
and layers are pooled. Retention is bounded, so one unusually large frame does not pin memory
indefinitely.

---

## 3. Anti-aliased shapes

### 3.1 Distance and normal

A rounded rect is one quad. The fragment stage computes the signed distance `d` from the pixel
to the boundary of the shape and converts it into coverage.

The naive conversion, `coverage = saturate(0.5 - d / pixel)`, is correct only under uniform
scale without rotation. Stretch the shape along one axis and the edge becomes blurry on one side
and aliased on the other: "one pixel" in the shape's local space is a different length in
different directions.

The distance function therefore also returns the **boundary normal at that point**, and from
it how much the distance changes over one device pixel along each device axis:

```hlsl
float2 q      = abs(p) - half_b + r;          // relative to the corner arc centre
float2 q_pos  = max(q, 0.0);
d             = min(max(q.x, q.y), 0.0) + length(q_pos) - r;

float2 n = all(q > 0) ? q_pos / length(q_pos)                   // corner arc: radial
         : (q.x > q.y) ? float2(1, 0) : float2(0, 1);           // straight side: axial

g        = float2(dot(n, steps.xy), dot(n, steps.zw));   // change of d per device pixel, x and y
coverage = EdgeCoverage(d, g);
```

- `steps` are the local steps of one device pixel along device x (`xy`) and device y (`zw`):
  the columns of the inverse of the instance transform. Rotation and skew are in them, so the
  edge of a turned shape is as wide as it is on screen, not as wide as it is in the shape's
  own axes.
- The normal is the gradient of the distance: axial on a straight side, radial on an arc. The
  two meet without a jump, so the width of the edge does not jump where a side meets an arc,
  stretched shapes included.
- **The coverage is the area of the pixel inside the edge.** Over the pixel the distance is
  `d + g.x X + g.y Y` with `X`, `Y` uniform in `[-1/2, 1/2]`; that sum has a trapezoid for its
  density, and the coverage is its distribution function at 0: a parabola at either end of the
  edge, `min(|g.x|, |g.y|)` wide, and a line between them. It is exactly what a box filter of
  one pixel gives for a straight edge. A `smoothstep` of `d / (|g.x| + |g.y|)` has the same
  support but the wrong shape: up to 0.096 of coverage off, 22 levels of 255 at full contrast.
- **An arc is not a straight edge.** Along its tangent the distance grows by `t² / (2ρ)` at an
  offset `t` from the pixel centre, `ρ` the distance from the centre of the arc; over the pixel
  that is `E[t²] / (2ρ)` on average, `E[t²] = |gt|² / 12` for `gt` the change of `t` over a
  device pixel. On an arc the distance is moved out by that much before it becomes a coverage,
  which halves what a straight edge is off on a small arc: against a 64×64-sample reference, 7
  levels of 255 at most at radius 4 and 4 at radius 8 without it, 3 and 2 with it (on the GPU,
bordered rects of radius 4 against a reference drawn 16 times larger: 8 levels at most without
it, 4 with it; square-cornered rects the same bit for bit). It holds for
  every edge of the field (the inner edge of a stroke has its own, smaller radius, and `ρ` is
  that radius near it); `ρ` is held at half a pixel at least, below which the series stops being
  one. On a side, and at a square corner, the shift is 0: nothing changes off the arcs.
- A square corner (`r == 0`) is the intersection of two slabs, and its coverage the product of
  theirs, each the difference of its two edges: exact without rotation, within 6/255 with it.
  Measured as the distance to the corner point, it would be a round corner a pixel across.
- There is no supersampling and no separate branch for corners and sides of a rounded rect.
- **A pixel pays for the part of this it needs.** One half the ramp or more away from the edge is
  all inside or all outside, and returns before the reciprocal the ramp needs. A band (a stroke,
  the side of a slab) at least as wide as its ramp has one of its edges in a pixel at most, and
  evaluates that one.

A stroke lies inside the rect: the band between the edge and the edge moved in by its width.
Its coverage is `EdgeCoverage(d, g) - EdgeCoverage(d + width, g)`, exact for a band thinner than
a pixel too.

Against `smoothstep` the coverage costs nothing on a pixel inside a shape (the steps are read
only where a coverage is worked out) and up to a quarter more on an edge pixel: on an RTX 5060,
a full-screen fill is a quarter faster than it was with `smoothstep`, rings and turned frames,
nearly all edge, 11 % and 26 % slower. Taking the steps as derivatives in the fragment stage
instead would cost an edge pixel a third more again.

### 3.2 Pixel steps per instance

The obvious source of `steps` is screen-space derivatives of the local position. regfx
instead computes them once per instance in the vertex stage and passes them down uninterpolated.
The instance transform is affine, so the derivatives are constant over the primitive and the
result is mathematically the same: the columns of the inverse 2×2 matrix.

The gain is more than two derivatives per pixel. Derivatives at the edge of a primitive are
taken from helper pixels and are inaccurate there; the per-instance value is the same
everywhere.

The price is a constraint on the instance transform ([INV-1](#shading)).

### 3.3 A fill with a border

A bordered box is a fill and a stroke of the same rect, and the stroke lies inside it: the two
share their outer edge. Drawn as two shapes, each anti-aliased by its own coverage and blended
over what is under it, a pixel the edge cuts in half becomes `0.5 border + 0.25 fill + 0.25
page` instead of `0.5 border + 0.5 page`. The fill shows through the border's edge: a fringe of
its colour around every bordered box, up to 52 levels of 255 for an orange border on a navy
fill, whatever the width of the border.

The fill and its border are drawn as one shape instead. From the one distance `d` and the one
ramp of the pixel (§3.1), `co` is the coverage of the outer edge and `ci` that of the edge moved
in by the width, `EdgeCoverage(d + width)`; the pixel is

```hlsl
fill * ci + (border over fill) * (co - ci)        // premultiplied, alpha co for opaque colours
```

the fill where the border leaves it and the border over the fill on the band between the two
edges. The shares add up to the coverage of the shape, so there is no fringe at any width, a
border thinner than a pixel and a translucent one included; drawn over the page it is exactly
what the two would give with exact coverage. A square-cornered rect does the same with slabs
(`SharpRectCoverage` of the rect and of the rect moved in by the width). Against a reference
drawn 16 times larger and box-filtered down, a merged fill and border is 4 levels off at most
(rounded rects of radius 4, off whole pixels), 1 or 2 elsewhere; the same draws as two shapes
are 44 to 52 off (on Vulkan, Radeon 890M).

Nothing is asked of the caller. A stroke that comes right after a fill **merges** with it when:

- both are rects (round, rounded or square-cornered) with the same transform, size and corner
  radii;
- both are solid colours and source-over, without layers (an image filter, an advanced blend
  mode) between them and the target;
- nothing was recorded in between, on the same layer and segment, under the same clip (the
  same masks of the clip stack and the same clip rect).

The commands of the fill are taken back from the end of the segment and the two go out as one
shape: a program of its own (`sdf_border`), whose instance carries the border colour on top of
what an SDF instance has, with the border width as its thickness. The common SDF instance and
program stay as they were. A large one is split as a stroke is (§4.1): the inside, inset by the
width as well, is reached by the fill alone and goes to the ordinary program; the four edge
strips go to `sdf_border`. Anything else is drawn as two shapes, as before: a gradient or a
texture on either, a border of other geometry, a draw in between, a resource bundle made
before the program (it is optional). Those keep the fringe ([LIM-5](#10-limitations)).

---

## 4. Fragment cost model

On a current discrete GPU a simple pixel costs 7–9 picoseconds. At that level **every operation
and every interpolated value is measurable.**

| Technique | Effect |
|---|---|
| Early exit on a condition that is uniform for the draw | Works: nothing below it executes |
| Branch on an uninterpolated value that is constant over the primitive | Works equally well |
| Branch or discard on a condition that varies per pixel | Almost no gain |
| Removing an interpolated value | Helps |
| Moving a computation to the vertex stage | Helps, if the result is constant over the primitive |

The principle that follows, and that the rest of this section applies: **do not ask the shader
to decide per pixel; cut the geometry on the CPU** so that every primitive has a single answer.

### 4.1 Split fills

Most pixels of a large rect lie deep inside it, where coverage is 1. Computing a distance and a
normal for them is the bulk of the shading work, and it is wasted.

A fill whose interior is at least 4096 pixels is emitted as five instances of one batch: the
interior and four edge strips. The interior is flagged per instance, and the shader skips
coverage for it entirely. The interior is the rect inscribed between the corner arcs (inset
`0.2929 r`, which is `1 − 1/√2`), a further two pixels in.

Each part is the full shape restricted to a sub-rectangle: the vertex stage clamps the quad to
it. All five parts therefore evaluate the same function, and the picture is the same as if the
shape had been drawn whole.

A stroke (a border, which lies inside its rect) covers nothing within its inner edge, yet its
quad is the whole rect: a 1 px border of a 240×160 card shades 38,400 pixels to draw about 800.
A stroke whose hole is at least 4096 pixels is emitted as the four edge strips alone, and the
hole is not drawn at all. The hole is the rect inscribed between the corner arcs of the inner
edge, `0.2929 r + width` in, a further two pixels in. A fill merged with its border (§3.3) is
split the same way, with its inside where the stroke's hole would be. On 800 such cards (10 layers at
2560×1440) that is 77% less GPU time, for three more commands a stroke on the CPU (about
0.14 µs). The strips rasterize with interpolants a bit off the whole quad's, so a pixel can
differ by a level.

### 4.2 Pixel-aligned images

A rectangular image whose edges lie on whole pixels has nothing to anti-alias. It is drawn
exactly over its pixels and flagged as all interior. This covers every layer composite, every
compositor plane and every unrounded 1:1 image.

### 4.3 Replacing rects

A rect that replaces what is under it (source or clear blending, or an opaque source-over fill)
needs no blending at all:

- If it covers the whole target it becomes the clear of the pass, and everything recorded before
  it is discarded.
- If it is partial and lies on whole pixels, it is drawn without blending under an exact
  scissor, which avoids dual-source blending.

---

## 5. Shadows

A box shadow is the Gaussian blur of a rounded rect. regfx evaluates it analytically per pixel,
with no intermediate textures and no blur passes.

| Region | Method |
|---|---|
| Straight sections | The blur of a rect is the product of two 1-D integrals (`erf`). Exact and cheap. |
| Corners, general case | The profile of a rounded rect varies with height, so the integral does not separate. 8-node Gauss–Legendre quadrature. |
| Corners, radius ≤ sigma | Closed-form approximation, below. |
| Clipped-out centre | A shadow clipped to its own box (the CSS semantics of an opaque card) contributes nothing inside the box. A frame of four strips is drawn instead of one quad. |

**Small-corner approximation.** A rounded rect is a rect minus four slivers, one between each
corner and its arc. When the radius is at most sigma, the blur of a sliver is indistinguishable
from the blur of a point of the same area placed at its centroid and slightly widened: the
sliver's own variance is added to `sigma²`. The shadow is then two `erf` terms minus four
Gaussians, for every pixel, with no quadrature. The error against the exact convolution is below
1e-3. For a sliver of radius `r`:

| Quantity | Value |
|---|---|
| Area | `(1 − π/4) r²` |
| Centroid distance from the corner | `0.2234 r` |
| Variance | `0.0356 r²` |

On scenes with shadows this is the largest lead over Skia. The comparison draws Skia's shadows
the way toolkits built on it do: a rounded rect blurred by a mask filter, with the box clipped
out.

---

## 6. Text

Glyphs are rasterised on the CPU into an atlas and drawn one quad per glyph.

**Coverage correction.** Glyph coverage is blended in the surface's encoded (gamma) space, while
light adds linearly. Uncorrected, the edges of light text come out too dark and dark text comes
out too bold. The coverage is adjusted so that blending it in encoded space gives the result
that blending in linear light would. This is what Skia's preblend does, computed exactly rather
than through quantised tables.

**Cost.** For a solid colour, every term that does not depend on coverage is constant over the
glyph and is computed in the vertex stage. One `pow` per pixel remains instead of five. For
gradient text the formula is evaluated in full per pixel.

---

## 7. Clipping

A clip is not necessarily a mask. regfx chooses the cheapest representation that is exact for
the clip at hand:

| # | Representation | Used for | Notes |
|---|---|---|---|
| 1 | **Scissor** | Axis-aligned rect on whole pixels | Free. |
| 2 | **Folded mask** | Rounded rect | A small texture holds only the four corners, pushed together. The shader removes the straight middle from the lookup coordinates, so one small texture serves a clip of any size. |
| 3 | **Dedicated mask** | Rotated and other non-standard clips | A single-channel texture for the specific clip. Large ones (from 65 536 pixels) are rendered on the GPU in a pass of their own. |
| 4 | **Coverage mask** | Path clips, difference | A single-channel layer into which the shape itself is drawn. Nested clips fold into it. |

A command that lies entirely within the solid part of a mask does not sample the mask.

---

## 8. Paths

Arbitrary paths use sparse-tile analytic coverage. The CPU cuts the path into line segments per
16×16 tile once, with a cache that is invariant under whole-pixel translation. The GPU then
computes exact area coverage per pixel in a single instanced draw over the occupied tiles.
Because this needs no compute, stencil or MSAA, it runs on the same minimum feature level as
everything else.

---

## 9. Invariants

The techniques above rely on the following conditions and do not check them. Violating one
produces wrong pixels without any error.

### Shading

**INV-1. The instance transform maps to target texels, and it is affine.**
The width of the anti-aliased edge is derived from the transform alone ([§3.2](#32-pixel-steps-per-instance)).
If a scale is applied anywhere after it, in the target projection or the viewport, every edge
becomes wider or narrower by that factor. This has happened once: a pass that rendered large
clip masks kept its scale in the projection, and clip edges blurred under any scale other
than 1. Perspective transforms would require per-pixel derivatives again, because pixel size
then varies over the primitive.

**INV-2. The interior inset is tied to the coverage function.**
The interior of a split fill ([§4.1](#41-split-fills)) is where coverage is **exactly** 1. If
the anti-aliasing changes (a wider edge, feathering, a different corner shape), the inset must
change with it, or a visible step appears along the interior boundary. The shadow cut-out
([§5](#5-shadows)) depends in the same way on the shadow being exactly 0 inside the box.

**INV-3. Seams between parts are exact only for axis-aligned transforms.**
The parts of a split shape meet on shared lines. The coordinates of a shared edge must be
produced by clamping or selection, **never by interpolation**: an interpolation with weight 1 is
not guaranteed to return its endpoint bit for bit, and the seam would then drop or double-blend
a row of pixels. Under rotation T-junctions are not exact in principle, so splitting applies
only to transforms without rotation or skew. The parts of a fill with a border are drawn by two
programs (§3.3); both compute the corners of a quad with `precise`, so that neither compiler
contracts the transform into fused multiply-adds the other does not.

**INV-4. Uninterpolated values must agree across a primitive.**
Direct3D and Vulkan take a flat value from the first vertex of a triangle, OpenGL from the
last. Today all vertices of an instance carry the same value, so the difference is invisible.
Geometry whose vertices carry different flat values would render differently per backend.

**INV-5. The shadow corner approximation is valid only for radius ≤ sigma.**
At `r = 1.5 sigma` the error is already about 0.002, and at `2 sigma` about 0.005. The threshold
must not be relaxed.

### Recording

**INV-6. A replacing rect discards what was recorded before it.**
Turning an opaque full-target rect into a clear ([§4.3](#43-replacing-rects)) is correct only
while earlier commands matter solely through the pixels they produce. A command with another
effect, such as a read of the target, must not be discarded this way.

**INV-7. A scissor that is a shape's boundary must be exact.**
A batch may draw commands with different scissors under their union ([§2.3](#23-batch-formation)).
A draw that writes every pixel its quad reaches, covered or not, would then write outside its
rect. Such a draw must be marked so that it never merges across scissors.

**INV-8. A command's bounds cover every pixel it writes.**
The overlap grid and the written-region tracking of a segment both work from the bounds of a
command. A command that writes outside them can be reordered above or below a neighbour, or let
a destination copy read stale pixels. Bounds may be loose, but they must include the
anti-aliased edge.

**INV-9. A fold mask has an odd number of texels to a device pixel.**
A texel holds the coverage of a device pixel centred on it, and the coverage has a kink half a
pixel from an edge. A clip on whole pixels puts pixel centres on texels only when the density is
odd; between two texels the kink costs a few levels along every edge of such a clip. More than
one texel a pixel at all is what keeps a clip off whole pixels right: at one, its corners were
read up to 47 levels off ([§7](#7-clipping)).

---

## 10. Limitations

**LIM-1. Fractional scale defeats the pixel-aligned fast paths.**
"On whole pixels" is tested exactly. At scale 1.25 or 1.33, image rects and replacing rects
usually miss whole pixels and take the general path: correct, but slower
([§4.2](#42-pixel-aligned-images), [§4.3](#43-replacing-rects)). When layout is rounded to
device pixels, the fast paths apply.

**LIM-2. Splitting costs CPU.**
A split fill is five commands instead of one. That pays off for large fills and not for rounded
images ([§11](#11-rejected-alternatives)). Anything else considered for splitting has to be
weighed against recording time.

**LIM-3. High-quality downscaling is expensive.**
Minifying an image through its mip chain with the high-quality filter costs about 200 ps per
pixel, 20 times an ordinary fetch. It is a deliberate trade for quality.

**LIM-4. The overlap test is cell-granular.**
Two draws that share a grid cell are treated as overlapping even when they do not
([§2.3](#23-batch-formation)). Densely packed content that alternates between kinds therefore
batches less well than its true overlap would allow.

**LIM-5. Shapes that share an edge are anti-aliased apart.**
Each draw is blended over what is under it with its own coverage. Two shapes with a common
edge, one over the other, let the first show through the edge of the second: a fringe of its
colour, up to about 50 levels at full contrast. A fill and the border drawn right after it
merge into one shape and have none ([§3.3](#33-a-fill-with-a-border)); a fill and a border that
do not merge (a gradient on either, other geometry, a draw in between) keep it, as do any other
shapes that meet edge to edge (a path over a fill, a fill over the same fill).

---

## 11. Rejected alternatives

**Depth testing.** Drawing opaque content front to back with depth writes, and the rest with a
depth test, would save on the order of 0.02 ms out of 0.17 on UI-like scenes: pixels are already
at the cost floor, and overdraw in a UI is moderate. It would require a depth buffer per target
and a second variant of every pipeline on every backend. Not worth it on desktop; worth
revisiting if mobile tile-based GPUs become a target.

**Splitting rounded images.** Cutting a rounded image into an interior and edge strips, as is
done for fills, was measured at −12 % GPU time against +60 % CPU recording time. Rounded images
are drawn whole.

**One texel a device pixel for rounded clips.** Read between texels, a clip off whole pixels
was up to 47 levels off at its corners ([INV-9](#9-invariants)).
