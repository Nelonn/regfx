#pragma once

#include <regfx/canvas.hpp>
#include <span>

namespace regfx {

enum class FillRule : uint8_t {
  NonZero,
  EvenOdd,
};

enum class PathVerb : uint8_t {
  Move,  // 1 point
  Line,  // 1 point
  Quad,  // 2 points
  Conic, // 2 points + 1 weight
  Cubic, // 3 points
  Close, // 0 points
};

class PathData;

/// Vector path: a list of contours made of lines, quadratic / rational quadratic (conic) /
/// cubic Bezier curves. Copies are cheap (copy-on-write).
///
/// Canvas::drawPath rasterizes with exact-area coverage anti-aliasing on the GPU (see
/// src/path_raster.hpp). The flattened + tiled form of a path is cached by
/// (generation id, matrix, stroke), so drawing the same Path object again (even translated by
/// whole pixels) costs no CPU geometry work: keep Path objects alive instead of rebuilding them
/// every frame.
class REGFX_API Path {
private:
  Arc<PathData> data;
  FillRule fill_rule = FillRule::NonZero;

  auto mut() -> PathData&;

public:
  Path();
  Path(const Path& other);
  Path(Path&& other) noexcept;
  auto operator=(const Path& other) -> Path&;
  auto operator=(Path&& other) noexcept -> Path&;
  ~Path();

  void moveTo(Point p);
  void lineTo(Point p);
  void quadTo(Point control, Point end);
  /// Rational quadratic; weight sqrt(2)/2 with a right-angle control polygon is a circular arc.
  void conicTo(Point control, Point end, float weight);
  void cubicTo(Point control1, Point control2, Point end);
  /// SVG elliptical arc from the current point (`rotation` in radians).
  void arcTo(float rx, float ry, float rotation, bool large_arc, bool sweep, Point end);
  void close();
  void reset();

  void moveTo(float x, float y) { moveTo(Point {x, y}); }
  void lineTo(float x, float y) { lineTo(Point {x, y}); }
  void quadTo(float cx, float cy, float x, float y) { quadTo(Point {cx, cy}, Point {x, y}); }
  void cubicTo(float c1x, float c1y, float c2x, float c2y, float x, float y) {
    cubicTo(Point {c1x, c1y}, Point {c2x, c2y}, Point {x, y});
  }

  void addRect(const Rect& rect);
  void addRRect(const RRect& rrect);
  void addOval(const Rect& bounds);
  void addCircle(Point center, float radius);
  void addPolygon(std::span<const Point> points, bool close_contour = true);
  void addPath(const Path& other, const Matrix2D* matrix = nullptr);

  void setFillRule(FillRule rule) { fill_rule = rule; }
  auto getFillRule() const -> FillRule { return fill_rule; }

  /// Maps every point through `matrix` in place.
  void transform(const Matrix2D& matrix);
  auto transformed(const Matrix2D& matrix) const -> Path;

  auto isEmpty() const -> bool;
  /// Bounds of the control points (cheap, cached; may be larger than the curve).
  auto getBounds() const -> Rect;
  /// Bounds of the curve itself.
  auto getTightBounds() const -> Rect;

  auto verbs() const -> std::span<const PathVerb>;
  auto points() const -> std::span<const Point>;
  auto conicWeights() const -> std::span<const float>;

  /// Identifies the geometry: changes on every edit, shared by copies. Never 0 for a
  /// non-empty path.
  auto getGenerationId() const -> uint64_t;

  /// Internal (src/path_internal.hpp).
  auto getData() const -> const PathData* { return data.get(); }
};

} // namespace regfx
