// CPU tests compare shader-equivalent coverage against geometric filled area,
// using an independent double-precision sweep over the original untiled edges.

#include <regfx/path.hpp>
#include "path_raster.hpp"

#include "support/check.hpp"
#include "support/path_coverage.hpp"
#include "support/svg_scene.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include <limits>

using namespace regfx;
using namespace regfx::pathr;

namespace {

// Independent double-precision scanline oracle on original (untiled) geometry.
// Split at endpoints, intersections and pixel sides, then integrate the fill predicate.
auto referenceCoverage(const std::vector<float>& lines, int px, int py, bool even_odd) -> double {
  struct Edge { double x, y, slope, lo, hi; int direction; };
  std::vector<Edge> edges;
  std::vector<double> cuts {double(py), double(py + 1)};
  for (size_t i = 0; i < lines.size(); i += 4) {
    const double x = lines[i], y = lines[i + 1], bx = lines[i + 2], by = lines[i + 3];
    if (y == by || std::max(y, by) <= py || std::min(y, by) >= py + 1) continue;
    Edge e {x, y, (bx - x) / (by - y), std::max(std::min(y, by), double(py)),
            std::min(std::max(y, by), double(py + 1)), by > y ? 1 : -1};
    cuts.push_back(e.lo); cuts.push_back(e.hi);
    if (e.slope != 0) {
      for (double xx : {double(px), double(px + 1)}) {
      const double yy = y + (xx - x) / e.slope;
      if (yy > e.lo && yy < e.hi) {
          cuts.push_back(yy);
        }
      }
    }
    edges.push_back(e);
  }
  for (size_t i = 0; i < edges.size(); ++i) {
    for (size_t j = 0; j < i; ++j) {
    const auto& a = edges[i]; const auto& b = edges[j];
    if (a.slope == b.slope) continue;
    const double y = (b.x - b.y * b.slope - a.x + a.y * a.slope) / (a.slope - b.slope);
    if (y > std::max(a.lo, b.lo) && y < std::min(a.hi, b.hi)) {
        cuts.push_back(y);
      }
    }
  }
  std::sort(cuts.begin(), cuts.end());
  double area = 0;
  std::vector<std::pair<double, int>> hits;
  for (size_t i = 1; i < cuts.size(); ++i) {
    const double y = (cuts[i - 1] + cuts[i]) * 0.5;
    hits.clear();
    for (const auto& e : edges) {
      if (y > e.lo && y < e.hi) {
        hits.emplace_back(e.x + (y - e.y) * e.slope, e.direction);
      }
    }
    std::sort(hits.begin(), hits.end());
    int winding = 0;
    double prev = px, width = 0;
    for (auto [x, delta] : hits) {
      const double clipped = std::clamp(x, double(px), double(px + 1));
      if (even_odd ? winding % 2 != 0 : winding != 0) {
        width += clipped - prev;
      }
      winding += delta; prev = clipped;
    }
    area += width * (cuts[i] - cuts[i - 1]);
  }
  return area;
}

struct Compare {
  double max_err = 0.0;
  int worst_x = 0, worst_y = 0;
  /// The same for the form the GPU gets (packed points, see pathr::packPieces), and how far
  /// that is from the float pieces it was packed from.
  double max_packed_err = 0.0;
  double max_pack_diff = 0.0;
  int pack_x = 0, pack_y = 0;
};

/// Largest difference packing may make to the coverage of a pixel: a point moves by at most
/// half a step of 1 / 2047 px in x and y, and a pixel of these tests is crossed by a handful
/// of pieces. A winding number that leaked would show as an error of 1.
constexpr double PACK_TOLERANCE = 1.5e-3;

auto compare(const std::vector<float>& lines, const Mesh& mesh, bool even_odd, int x0, int y0, int x1, int y1) -> Compare {
  Compare c;
  const PackedMesh packed = pack(mesh);
  CHECK_MSG(packed.points.size() <= mesh.segments.size() * 2, "a piece packs into at most one texel");
  const int stride = std::max(1, int(std::sqrt(std::max(0.0, double(x1 - x0) * double(y1 - y0)) / 512.0)));
  for (int y = y0; y < y1; y += stride) {
    for (int x = x0; x < x1; x += stride) {
      const double ref = referenceCoverage(lines, x, y, even_odd);
      const double got = coverage(mesh, x - mesh.origin_x, y - mesh.origin_y);
      const double err = std::abs(ref - got);
      if (err > c.max_err) {
        c.max_err = err;
        c.worst_x = x;
        c.worst_y = y;
      }
      const double got_packed = coveragePacked(packed, x - mesh.origin_x, y - mesh.origin_y);
      c.max_packed_err = std::max(c.max_packed_err, std::abs(ref - got_packed));
      if (std::abs(got - got_packed) > c.max_pack_diff) {
        c.max_pack_diff = std::abs(got - got_packed);
        c.pack_x = x;
        c.pack_y = y;
      }
    }
  }
  return c;
}

void closePolygon(std::vector<float>& lines, const std::vector<Point>& pts) {
  for (size_t i = 0; i < pts.size(); i++) {
    const Point a = pts[i], b = pts[(i + 1) % pts.size()];
    lines.insert(lines.end(), {a.x, a.y, b.x, b.y});
  }
}

// Independent geometric oracle: intersection of an axis-aligned rectangle with a pixel.
void testSubpixelRectangles() {
  Builder builder;
  for (float x : {-16.25f, -0.25f, 0.0f, 15.75f}) {
    for (float width : {0.00001f, 0.01f, 0.25f, 0.75f, 0.99999f, 1.0f, 17.25f}) {
      const float y = x + 0.125f, height = 1.75f;
      std::vector<float> lines;
      closePolygon(lines, {{x, y}, {x + width, y}, {x + width, y + height}, {x, y + height}});
      Mesh mesh;
      builder.buildFromLines(lines, {}, mesh);
      for (int py = int(std::floor(y)) - 1; py <= int(std::ceil(y + height)); ++py) {
        for (int px = int(std::floor(x)) - 1; px <= int(std::ceil(x + width)); ++px) {
          const double exact = std::max(0.0, std::min(double(x + width), double(px + 1)) - std::max(double(x), double(px))) *
                               std::max(0.0, std::min(double(y + height), double(py + 1)) - std::max(double(y), double(py)));
          const double got = coverage(mesh, px - mesh.origin_x, py - mesh.origin_y);
          CHECK_MSG(std::abs(got - exact) < 2e-6, "rectangle coverage %.9f != %.9f", got, exact);
        }
      }
    }
  }
}

void testRandomPolygons() {
  std::mt19937 rng(1234);
  Builder builder;
  double worst = 0.0, worst_packed = 0.0, worst_pack = 0.0;
  for (int iter = 0; iter < 400; iter++) {
    const bool even_odd = (iter & 1) != 0;
    // Mix of sub-pixel, grid-snapped and large coordinates.
    const int mode = iter % 4;
    std::uniform_real_distribution<float> coord(-10.0f, 150.0f);
    std::uniform_int_distribution<int> snapped(0, 9);
    std::uniform_int_distribution<int> count(3, 9);
    std::vector<float> lines;
    const int contours = 1 + iter % 3;
    for (int k = 0; k < contours; k++) {
      std::vector<Point> pts;
      const int n = count(rng);
      for (int i = 0; i < n; i++) {
        Point p {coord(rng), coord(rng)};
        if (mode == 1) {
          p = {static_cast<float>(snapped(rng) * 16), static_cast<float>(snapped(rng) * 16)};
        }
        if (mode == 2) {
          p = {std::round(p.x), std::round(p.y)};
        }
        if (mode == 3 && (i & 1)) {
          p = {static_cast<float>(snapped(rng) * 16), p.y};
        }
        pts.push_back(p);
      }
      closePolygon(lines, pts);
    }
    BuildParams params;
    params.fill_rule = even_odd ? FillRule::EvenOdd : FillRule::NonZero;
    Mesh mesh;
    builder.buildFromLines(lines, params, mesh);
    const Compare c = compare(lines, mesh, even_odd, -14, -14, 156, 156);
    worst = std::max(worst, c.max_err);
    worst_packed = std::max(worst_packed, c.max_packed_err);
    worst_pack = std::max(worst_pack, c.max_pack_diff);
    CHECK_MSG(c.max_err < 2e-3, "polygon %d mode %d even_odd %d: error %.5f at (%d, %d)", iter, mode, even_odd, c.max_err, c.worst_x, c.worst_y);
    CHECK_MSG(c.max_pack_diff < PACK_TOLERANCE, "polygon %d mode %d even_odd %d: packing changes coverage by %.5f at (%d, %d)", iter, mode,
          even_odd, c.max_pack_diff, c.pack_x, c.pack_y);
  }
  std::printf("random polygons: worst error %.6f; as packed for the GPU %.6f (packing alone %.6f)\n", worst, worst_packed, worst_pack);
}

void testClipped() {
  std::mt19937 rng(99);
  Builder builder;
  double worst = 0.0;
  for (int iter = 0; iter < 400; iter++) {
    const bool even_odd = (iter & 1) != 0;
    std::uniform_real_distribution<float> coord(-200.0f, 400.0f);
    std::uniform_int_distribution<int> snapped(-4, 20);
    std::uniform_int_distribution<int> count(3, 8);
    std::vector<float> lines;
    for (int k = 0; k < 2; k++) {
      std::vector<Point> pts;
      const int n = count(rng);
      for (int i = 0; i < n; i++) {
        Point p {coord(rng), coord(rng)};
        if (iter % 3 == 1) {
          p = {static_cast<float>(snapped(rng) * 16), static_cast<float>(snapped(rng) * 16)};
        }
        pts.push_back(p);
      }
      closePolygon(lines, pts);
    }
    std::uniform_int_distribution<int> clip_pos(-20, 150);
    std::uniform_int_distribution<int> clip_size(1, 120);
    BuildParams params;
    params.fill_rule = even_odd ? FillRule::EvenOdd : FillRule::NonZero;
    params.has_clip = true;
    params.clip_l = clip_pos(rng);
    params.clip_t = clip_pos(rng);
    params.clip_r = params.clip_l + clip_size(rng);
    params.clip_b = params.clip_t + clip_size(rng);
    if (iter % 5 == 0) {
      params.clip_l = 16 * (params.clip_l / 16);
      params.clip_t = 16 * (params.clip_t / 16);
    }
    Mesh mesh;
    builder.buildFromLines(lines, params, mesh);
    const Compare c = compare(lines, mesh, even_odd, params.clip_l, params.clip_t, params.clip_r, params.clip_b);
    worst = std::max(worst, c.max_err);
    CHECK_MSG(c.max_err < 2e-3, "clipped %d: error %.5f at (%d, %d), clip %d %d %d %d", iter, c.max_err, c.worst_x, c.worst_y,
          params.clip_l, params.clip_t, params.clip_r, params.clip_b);
    CHECK_MSG(c.max_pack_diff < PACK_TOLERANCE, "clipped %d: packing changes coverage by %.5f at (%d, %d)", iter, c.max_pack_diff, c.pack_x, c.pack_y);
  }
  std::printf("clipped polygons: worst error %.6f\n", worst);
}

auto meshArea(const Mesh& mesh) -> double {
  double sum = 0.0;
  for (int y = 0; y < mesh.grid_h * TILE; y++) {
    for (int x = 0; x < mesh.grid_w * TILE; x++) {
      sum += coverage(mesh, x, y);
    }
  }
  return sum;
}

void testShapes() {
  Builder builder;
  const double pi = 3.14159265358979323846;
  {
    // Pixel-aligned rect: exact, with crisp edges.
    Path p;
    p.addRect({16.0f, 32.0f, 80.0f, 64.0f});
    Mesh mesh;
    BuildParams params;
    CHECK_MSG(builder.build(p, params, mesh), "rect did not build");
    CHECK_MSG(std::abs(meshArea(mesh) - 64.0 * 32.0) < 1e-3, "rect area %.4f", meshArea(mesh));
    CHECK_MSG(coverage(mesh, 16 - mesh.origin_x, 32 - mesh.origin_y) == 1.0f, "rect corner pixel");
    CHECK_MSG(coverage(mesh, 15 - mesh.origin_x, 32 - mesh.origin_y) == 0.0f, "rect outside pixel");
  }
  {
    // Half-pixel offset rect: 50% edge pixels.
    Path p;
    p.addRect({10.5f, 10.5f, 20.5f, 20.5f});
    Mesh mesh;
    BuildParams params;
    builder.build(p, params, mesh);
    CHECK_MSG(std::abs(coverage(mesh, 10 - mesh.origin_x, 15 - mesh.origin_y) - 0.5f) < 1e-4f, "half pixel edge");
    CHECK_MSG(std::abs(coverage(mesh, 10 - mesh.origin_x, 10 - mesh.origin_y) - 0.25f) < 1e-4f, "half pixel corner");
  }
  for (float radius : {3.3f, 40.0f, 300.0f}) {
    Path p;
    p.addCircle({radius + 7.3f, radius + 5.1f}, radius);
    Mesh mesh;
    BuildParams params;
    builder.build(p, params, mesh);
    const double want = pi * radius * radius;
    // Flattening tolerance 0.2 px: the polygon is inside the circle by at most that.
    CHECK_MSG(std::abs(meshArea(mesh) - want) < 0.2 * 2.0 * pi * radius + 0.05, "circle r=%.1f area %.3f want %.3f", radius, meshArea(mesh), want);
  }
  {
    // Matrix: the same circle scaled 3x is 9x the area.
    Path p;
    p.addCircle({20.0f, 20.0f}, 10.0f);
    Mesh mesh;
    BuildParams params;
    params.matrix.scale(3.0f, 3.0f);
    builder.build(p, params, mesh);
    CHECK_MSG(std::abs(meshArea(mesh) - pi * 900.0) < 40.0, "scaled circle area %.3f", meshArea(mesh));
  }
  {
    // Even-odd donut from two same-direction circles; non-zero fills the hole.
    Path p;
    p.addCircle({50.0f, 50.0f}, 40.0f);
    p.addCircle({50.0f, 50.0f}, 20.0f);
    Mesh mesh;
    BuildParams params;
    params.fill_rule = FillRule::EvenOdd;
    builder.build(p, params, mesh);
    CHECK_MSG(coverage(mesh, 50 - mesh.origin_x, 50 - mesh.origin_y) == 0.0f, "even-odd hole");
    CHECK_MSG(coverage(mesh, 20 - mesh.origin_x, 50 - mesh.origin_y) == 1.0f, "even-odd ring");
    params.fill_rule = FillRule::NonZero;
    builder.build(p, params, mesh);
    CHECK_MSG(coverage(mesh, 50 - mesh.origin_x, 50 - mesh.origin_y) == 1.0f, "non-zero center");
  }
  {
    // Strokes: area = length * width (+ caps), joins must not leave holes or double cover.
    Stroke stroke;
    stroke.width = 6.0f;
    Path line;
    line.moveTo(20.0f, 30.5f);
    line.lineTo(120.0f, 30.5f);
    Mesh mesh;
    BuildParams params;
    params.stroke = &stroke;
    builder.build(line, params, mesh);
    CHECK_MSG(std::abs(meshArea(mesh) - 600.0) < 1e-2, "butt line area %.4f", meshArea(mesh));
    stroke.cap = Cap::Square;
    builder.build(line, params, mesh);
    CHECK_MSG(std::abs(meshArea(mesh) - 636.0) < 1e-2, "square cap area %.4f", meshArea(mesh));
    stroke.cap = Cap::Round;
    builder.build(line, params, mesh);
    CHECK_MSG(std::abs(meshArea(mesh) - (600.0 + pi * 9.0)) < 1.5, "round cap area %.4f", meshArea(mesh));

    stroke.cap = Cap::Butt;
    Path ring;
    ring.addCircle({100.0f, 100.0f}, 60.0f);
    builder.build(ring, params, mesh);
    CHECK_MSG(std::abs(meshArea(mesh) - 2.0 * pi * 60.0 * 6.0) < 12.0, "ring area %.3f", meshArea(mesh));
    CHECK_MSG(coverage(mesh, 100 - mesh.origin_x, 100 - mesh.origin_y) == 0.0f, "ring center");
    CHECK_MSG(coverage(mesh, 160 - mesh.origin_x, 100 - mesh.origin_y) == 1.0f, "ring body");

    // Closed square, miter joins: outer 106^2 minus inner 94^2.
    stroke.join = Join::Miter;
    Path sq;
    sq.addRect({20.0f, 20.0f, 120.0f, 120.0f});
    builder.build(sq, params, mesh);
    CHECK_MSG(std::abs(meshArea(mesh) - (106.0 * 106.0 - 94.0 * 94.0)) < 1e-2, "miter square area %.4f", meshArea(mesh));
    stroke.join = Join::Bevel;
    builder.build(sq, params, mesh);
    CHECK_MSG(std::abs(meshArea(mesh) - (106.0 * 106.0 - 94.0 * 94.0 - 4.0 * 4.5)) < 1e-2, "bevel square area %.4f", meshArea(mesh));
    stroke.join = Join::Round;
    builder.build(sq, params, mesh);
    CHECK_MSG(std::abs(meshArea(mesh) - (106.0 * 106.0 - 94.0 * 94.0 - 4.0 * 9.0 + pi * 9.0)) < 1.5, "round square area %.4f", meshArea(mesh));

    // Dashes: 100 long, 4 wide, 10 on / 10 off -> five 10 x 4 dashes; phase shifts them.
    {
      Stroke ds;
      ds.width = 4.0f;
      ds.dash = Dash(10.0f, 10.0f);
      BuildParams dp;
      dp.stroke = &ds;
      Mesh dm;
      builder.build(line, dp, dm);
      CHECK_MSG(std::abs(meshArea(dm) - 200.0) < 1e-2, "dash area %.4f", meshArea(dm));
      CHECK_MSG(coverage(dm, 25 - dm.origin_x, 30 - dm.origin_y) == 1.0f && coverage(dm, 35 - dm.origin_x, 30 - dm.origin_y) == 0.0f, "dash on/off");
      ds.dash.phase = 10.0f;
      builder.build(line, dp, dm);
      CHECK_MSG(coverage(dm, 25 - dm.origin_x, 30 - dm.origin_y) == 0.0f && coverage(dm, 35 - dm.origin_x, 30 - dm.origin_y) == 1.0f, "dash phase");
      // Round dots: zero-length dashes every 10 units, 11 dots of radius 2.
      ds.dash = Dash(0.0f, 10.0f);
      ds.cap = Cap::Round;
      builder.build(line, dp, dm);
      CHECK_MSG(std::abs(meshArea(dm) - 11.0 * pi * 4.0) < 3.0, "dots area %.4f", meshArea(dm));
      // Closed square 100 x 100, dash 50 / 50 starting mid-edge: the dash that wraps the
      // start point is one piece (2 dashes of 50 x 4, each around a corner or not).
      Path sq2;
      sq2.addRect({20.0f, 20.0f, 120.0f, 120.0f});
      ds.dash = Dash(50.0f, 50.0f, 25.0f);
      ds.cap = Cap::Butt;
      ds.join = Join::Miter;
      builder.build(sq2, dp, dm);
      // 4 dashes, each bends around one corner: two 25 x 4 legs whose 2 x 2 overlap inside
      // the corner is made up by the 2 x 2 miter tip outside it.
      CHECK_MSG(std::abs(meshArea(dm) - 800.0) < 1e-2, "closed dash area %.4f", meshArea(dm));
    }

    // Sharp zigzag with segments shorter than the stroke width: every pixel on the spine is
    // fully covered (the inner joins must not punch holes).
    stroke.width = 12.0f;
    stroke.join = Join::Round;
    Path zig;
    zig.moveTo(30.0f, 60.0f);
    for (int i = 1; i < 20; i++) {
      zig.lineTo(30.0f + 4.0f * static_cast<float>(i), (i & 1) ? 56.0f : 64.0f);
    }
    builder.build(zig, params, mesh);
    bool solid = true;
    for (int x = 34; x < 100; x++) {
      solid = solid && coverage(mesh, x - mesh.origin_x, 60 - mesh.origin_y) > 0.999f;
    }
    CHECK_MSG(solid, "zigzag stroke has holes");
  }
}

void testPathApi() {
  Path a;
  CHECK_MSG(a.isEmpty() && a.getGenerationId() == 0, "empty path");
  a.addRect({0, 0, 10, 10});
  const uint64_t id = a.getGenerationId();
  Path b = a;
  CHECK_MSG(b.getGenerationId() == id, "copies share the generation");
  b.lineTo(5, 5);
  CHECK_MSG(b.getGenerationId() != id && a.getGenerationId() == id, "copy-on-write");
  CHECK_MSG(a.verbs().size() == 5 && b.verbs().size() == 7, "verbs %zu %zu", a.verbs().size(), b.verbs().size());
  Path arc;
  arc.moveTo(10, 0);
  arc.arcTo(10, 10, 0, false, true, {0, 10});
  const Rect tb = arc.getTightBounds();
  CHECK_MSG(std::abs(tb.max_x - 10.0f) < 1e-3f && std::abs(tb.max_y - 10.0f) < 1e-3f && tb.min_x > -1e-3f, "arc bounds %f %f %f %f",
        tb.min_x, tb.min_y, tb.max_x, tb.max_y);
}

void bench() {
  // A busy "illustration": 200 blobs of 8 cubics each over 1024x1024.
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> pos(60.0f, 960.0f), rad(10.0f, 120.0f), jit(0.6f, 1.4f);
  std::vector<Path> paths;
  for (int i = 0; i < 200; i++) {
    const Point c {pos(rng), pos(rng)};
    const float r = rad(rng);
    Path p;
    Point prev {c.x + r, c.y};
    p.moveTo(prev);
    for (int k = 1; k <= 8; k++) {
      const float a0 = 6.2831853f * static_cast<float>(k - 1) / 8.0f, a1 = 6.2831853f * static_cast<float>(k) / 8.0f;
      const float r1 = r * jit(rng);
      const Point end = k == 8 ? Point {c.x + r, c.y} : Point {c.x + r1 * std::cos(a1), c.y + r1 * std::sin(a1)};
      const float h = r * 0.3f;
      p.cubicTo({prev.x - h * std::sin(a0), prev.y + h * std::cos(a0)}, {end.x + h * std::sin(a1), end.y - h * std::cos(a1)}, end);
      prev = end;
    }
    p.close();
    paths.push_back(std::move(p));
  }
  Builder builder;
  Mesh mesh;
  BuildParams params;
  size_t segs = 0, tiles = 0;
  const auto t0 = std::chrono::steady_clock::now();
  const int rounds = 20;
  for (int r = 0; r < rounds; r++) {
    segs = tiles = 0;
    for (const Path& p : paths) {
      builder.build(p, params, mesh);
      segs += mesh.segments.size();
      tiles += mesh.tiles.size();
    }
  }
  const auto t1 = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / rounds;
  std::printf("bench: 200 paths (1600 cubics) -> %zu segments, %zu tile quads in %.3f ms (%.1f us/path)\n", segs, tiles, ms, ms * 5.0);

  Stroke stroke;
  stroke.width = 3.0f;
  stroke.join = Join::Round;
  params.stroke = &stroke;
  const auto t2 = std::chrono::steady_clock::now();
  for (int r = 0; r < rounds; r++) {
    segs = tiles = 0;
    for (const Path& p : paths) {
      builder.build(p, params, mesh);
      segs += mesh.segments.size();
      tiles += mesh.tiles.size();
    }
  }
  const auto t3 = std::chrono::steady_clock::now();
  const double ms2 = std::chrono::duration<double, std::milli>(t3 - t2).count() / rounds;
  std::printf("bench: same, stroked 3px -> %zu segments, %zu tile quads in %.3f ms\n", segs, tiles, ms2);
}

} // namespace

/// Coordinates that are not numbers (from a hostile SVG, or inf - inf under a transform) draw
/// nothing. They used to index tiles out of bounds: this is for the sanitizers.
void testNonFinite() {
  Builder builder;
  Mesh mesh;
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  Stroke stroke;
  stroke.width = 3.0f;
  for (float bad : {nan, inf, -inf}) {
    Path p;
    p.moveTo({0, 0});
    p.lineTo({bad, 100});
    p.lineTo({50, 50});
    p.close();
    BuildParams params;
    CHECK_MSG(!builder.build(p, params, mesh), "fill with a non-finite point");
    params.stroke = &stroke;
    CHECK_MSG(!builder.build(p, params, mesh), "stroke with a non-finite point");
  }
  {
    // Finite points, finite matrix: x' = inf - inf.
    Path p;
    p.moveTo({0, 0});
    p.lineTo({100, 0});
    p.lineTo({3e38f, -3e38f});
    p.lineTo({0, 100});
    p.close();
    BuildParams params;
    params.matrix.a = 2;
    params.matrix.b = 1;
    params.matrix.c = 2.5f;
    params.matrix.d = 1;
    CHECK_MSG(!builder.build(p, params, mesh), "fill that overflows under its matrix");
    params.stroke = &stroke;
    builder.build(p, params, mesh); // (whatever it answers, it does not crash)
  }
  {
    Path p;
    p.moveTo({0, 0});
    p.arcTo(nan, 5, 0, false, true, {10, 10});
    p.arcTo(5, 5, inf, false, true, {20, 0});
    RRect rr;
    rr.rect = {0, 0, 10, 10};
    rr.rounding.tl = nan;
    rr.rounding.br = inf;
    p.addRRect(rr);
    BuildParams params;
    CHECK_MSG(builder.build(p, params, mesh), "arcs and radii that are not numbers fall back to lines and corners");
  }
}

int main(int argc, char** argv) {
  if (argc > 1 && std::string_view(argv[1]) == "--bench-only") { bench(); return 0; }
  if (argc > 1 && std::string_view(argv[1]) == "--aa-audit") {
    // Geometric truth is known directly for these unit-pixel rectangles, independently
    // of the general scanline oracle.
    auto report = [](const char* name, const std::vector<float>& lines, bool even_odd, double exact) {
      Builder builder;
      Mesh mesh;
      BuildParams params;
      params.fill_rule = even_odd ? FillRule::EvenOdd : FillRule::NonZero;
      builder.buildFromLines(lines, params, mesh);
      const float got = coverage(mesh, -mesh.origin_x, -mesh.origin_y);
      std::printf("%s: geometric coverage %.6f, renderer %.6f, error %.6f\n", name, exact, got, std::abs(exact - got));
      CHECK_MSG(std::abs(exact - got) < 2e-6, "fill predicate before integration");
    };
    std::vector<float> lines;
    closePolygon(lines, {{0, 0}, {0.75f, 0}, {0.75f, 1}, {0, 1}});
    report("single rectangle", lines, false, 0.75);
    const auto rectangle = lines;
    lines.insert(lines.end(), rectangle.begin(), rectangle.end());
    report("duplicate contours / nonzero", lines, false, 0.75);
    report("duplicate contours / evenodd", lines, true, 0.0);
    lines.clear();
    closePolygon(lines, {{0, 0}, {0.5f, 0}, {0.5f, 1}, {0, 1}});
    closePolygon(lines, {{0.5f, 0}, {0.5f, 1}, {1, 1}, {1, 0}});
    report("adjacent opposite contours / nonzero", lines, false, 1.0);
    return regfx_test::finish();
  }
  {
    svgscene::Shape shape;
    size_t segments = 0;
    svgscene::detail::pathData("M0 0 L10 0 Z 12 13", shape, segments);
    CHECK_MSG(shape.verbs.size() == 3 && segments == 1, "malformed closepath must terminate");
  }
  testSubpixelRectangles();
  testPathApi();
  testNonFinite();
  testRandomPolygons();
  testClipped();
  testShapes();
  bench();
  return regfx_test::finish();
}
