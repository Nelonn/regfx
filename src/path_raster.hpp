#pragma once

// Sparse-tile analytic path rasterizer ("fine rasterization in the fragment shader").
//
//   CPU (once per path + matrix, cached):  flatten -> stroke -> bin line segments into 16x16
//                                          tiles, clipped to their tile; winding number at
//                                          every tile's top-left corner ("backdrop")
//   GPU (per frame, one instanced draw):   one quad per tile that an edge crosses and one quad
//                                          per run of fully covered tiles; the fragment shader
//                                          integrates the signed winding area of the tile's
//                                          segments over the pixel and blends straight into
//                                          the target
//
// Complex tile winding is resolved on the CPU before area integration.
// There is no compute pass, no stencil, no MSAA and no intermediate coverage mask: the only
// GPU inputs are an instance buffer and an RGBA32F texture of segments, so it runs on
// OpenGL 3.3 / GLES 3.0 / WebGL 2 as well as on Vulkan, D3D12 and Metal.
//
// Why it is watertight. Every point belongs to the tile floor(p / 16). A segment is walked
// through the grid as a chain of tiles; a change of tile is an *event*:
//   - crossing a horizontal grid line adds +-1 to the backdrop of every tile to the right in
//     the row below the line (prefix sum over the row);
//   - crossing a vertical grid line marks the piece in the right-hand tile ("left-edge
//     crossing"): the shader adds +-1 to the pixel rows below the crossing, which is the
//     winding the tile's left edge accumulates between the corner and that row.
// Coverage only depends on these integer events plus the pieces inside the tile, so rounding
// in an intersection moves an edge by ~1e-6 px but can never leak winding into a row or tile.

#include <regfx/path.hpp>
#include <cstdint>
#include <vector>

namespace regfx::pathr {

constexpr int TILE_SHIFT = 4;
constexpr int TILE = 1 << TILE_SHIFT;

/// Added to y0 / y1 when that end of the piece is a left-edge crossing (see path.frag.hlsl).
constexpr float EDGE_FLAG = 32.0f;

/// One texel of the segment texture: a line piece clipped to its tile, tile-relative pixels,
/// oriented along the path. x(y) = x0 + (y - y0) * slope.
struct Segment {
  float x0;
  float y0;
  float y1;
  float slope;
};
static_assert(sizeof(Segment) == 16);

/// A quad to draw, in pixels relative to the mesh origin.
///   seg_count == 0: a run of fully covered tiles, `w` wide and TILE high.
///   seg_count != 0: the part of one tile that can have coverage: `w & 0xFF` wide and `w >> 8`
///                   high. The tile it belongs to starts at (x & ~15, y & ~15); the quad is
///                   only smaller than the tile where the winding number outside is zero.
struct Tile {
  int16_t x;
  int16_t y;
  uint16_t w;
  int16_t backdrop;
  uint32_t seg_offset;
  uint32_t seg_count;
};
static_assert(sizeof(Tile) == 16);

struct Mesh {
  std::vector<Segment> segments;
  std::vector<Tile> tiles;
  /// Device position of the grid origin, relative to the integer part of the matrix
  /// translation the mesh was built with (meshes are translation invariant by whole pixels).
  int32_t origin_x = 0;
  int32_t origin_y = 0;
  int32_t grid_w = 0; // tiles
  int32_t grid_h = 0;
  bool even_odd = false;

  auto empty() const -> bool { return tiles.empty(); }
  auto bytes() const -> size_t { return segments.capacity() * sizeof(Segment) + tiles.capacity() * sizeof(Tile); }
};

// GPU form of a tile's pieces: chains of points, 4 bytes per point, two points per RGBA16UI
// texel. The pieces of a contour inside a tile follow each other, and the end of one is the
// start of the next: stored once. A piece of a chain of n costs 4 * (n + 1) / n bytes instead
// of the 16 of a Segment, and the fragment shader fetches half a texel per point.
//
//   R / B: x * POINT_SCALE, bit 15: "pen up" - no piece ends at this point (a chain starts)
//   G / A: y * POINT_SCALE, bit 15: this end of its piece is a left-edge crossing
//
// The first point of a tile has the pen-up bit; an odd number of points is padded with a
// point that has it too.
//
// Coordinates are in [0, TILE], so a step is 1 / 2047 px: the coverage of a pixel moves by
// less than 0.05% of full scale. Tile and pixel boundaries are whole multiples of the scale,
// and a shared end point is one value, so the integer winding events stay exact. (A crossing
// flag on a point inside a chain would count once for each of its two pieces with opposite
// signs: chains are only joined where both ends agree on it.)
constexpr float POINT_SCALE = 2047.0f;
constexpr uint32_t POINT_COORD_MASK = 0x7FFFu;
constexpr uint32_t POINT_MOVE = 0x8000u;     // in the low (x) half
constexpr uint32_t POINT_EDGE = 0x80000000u; // bit 15 of the high (y) half

/// Packs the pieces of one tile. `out` has room for 2 * count points (x in the low half of
/// each); returns the number of texels - pairs of points - written (at least 1 for count > 0).
auto packPieces(const Segment* segs, uint32_t count, uint32_t* out) -> uint32_t;

struct BuildParams {
  Matrix2D matrix;                // local -> device
  const Stroke* stroke = nullptr; // null: fill
  FillRule fill_rule = FillRule::NonZero;
  float tolerance = 0.25f;        // flattening error, device px
  /// Device-space region outside of which nothing needs to be generated (optional).
  bool has_clip = false;
  int32_t clip_l = 0, clip_t = 0, clip_r = 0, clip_b = 0;
};

/// Flattens, strokes and tiles paths. Keeps its scratch buffers between builds; not thread-safe.
class Builder {
public:
  /// Returns false (and an empty mesh) if nothing would be drawn.
  auto build(const Path& path, const BuildParams& params, Mesh& out) -> bool;

  /// Tiles raw device-space line segments (4 floats each: ax, ay, bx, by) forming closed
  /// contours. Used by build() and by tests.
  auto buildFromLines(std::span<const float> lines, const BuildParams& params, Mesh& out) -> bool;

  /// Bytes of scratch memory held.
  auto bytes() const -> size_t;

private:
  struct Piece {
    uint32_t tile;
    Segment seg;
  };

  /// Per tile: pixel box of everything that passes through it (horizontal lines included,
  /// which are not stored as pieces) and the net number of left-edge crossings.
  struct TileBox {
    uint8_t l = 255, t = 255, r = 0, b = 0;
    int16_t crossings = 0;
  };

  struct FillEdge { double x, y0, y1, slope; int delta, m0, m1; };
  struct FillHit { double x; size_t edge; };
  std::vector<FillEdge> fill_edges_;
  std::vector<double> fill_cuts_;
  std::vector<FillHit> fill_hits_;
  std::vector<size_t> fill_last_;
  std::vector<Segment> fill_repaired_, fill_result_;
  void resolveFill(Mesh& mesh);
  /// Set while tiling the fill of a path that is known to be a single layer (classifyFill).
  bool skip_resolve_ = false;

  void grow(uint32_t tile, float x0, float y0, float x1, float y1);

  auto openGrid(float x0, float y0, float x1, float y1, const BuildParams& params, int32_t& l, int32_t& t) -> bool;
  auto buildFill(const Path& path, const BuildParams& params, Mesh& out) -> bool;
  void begin(int w, int h);
  void line(float ax, float ay, float bx, float by);
  void lineClipped(float ax, float ay, float bx, float by);
  void lineInside(float ax, float ay, float bx, float by);
  void horizontal(float ax, float bx, float y);
  void span(int row, float xs, float ys, float xe, float ye, bool down, float dxdy);
  void emit(int row, int col, float gx0, float gy0, float gx1, float gy1, bool down, float dxdy, int touch);
  void finish(bool even_odd, Mesh& out);

  int w_ = 0, h_ = 0;
  float max_x_ = 0.0f, max_y_ = 0.0f;
  bool clip_ = false;
  std::vector<int32_t> backdrop_;
  std::vector<uint32_t> counts_;
  std::vector<TileBox> boxes_;
  std::vector<Piece> pieces_;
  std::vector<float> lines_;
  std::vector<Point> dev_points_;
  std::vector<Point> scratch_points_;
  std::vector<uint8_t> scratch_flags_;
  std::vector<Point> scratch_tin_;
  std::vector<Point> scratch_tout_;
  std::vector<Point> scratch_fwd_;
  std::vector<Point> scratch_bwd_;
};

} // namespace regfx::pathr
