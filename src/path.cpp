#include <regfx/path.hpp>
#include "path_internal.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>

namespace regfx {

namespace {

std::atomic<uint64_t> g_next_generation {1};

constexpr float CIRCLE_WEIGHT = 0.70710678118654752440f;

struct BoundsAcc {
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  void add(Point p) {
    x0 = std::min(x0, p.x);
    y0 = std::min(y0, p.y);
    x1 = std::max(x1, p.x);
    y1 = std::max(y1, p.y);
  }
  auto rect() const -> Rect { return x0 > x1 ? Rect {} : Rect {x0, y0, x1, y1}; }
};

auto lerp(Point a, Point b, float t) -> Point {
  return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}

auto quadAt(Point p0, Point p1, Point p2, float t) -> Point {
  return lerp(lerp(p0, p1, t), lerp(p1, p2, t), t);
}

auto cubicAt(Point p0, Point p1, Point p2, Point p3, float t) -> Point {
  const Point a = lerp(p0, p1, t), b = lerp(p1, p2, t), c = lerp(p2, p3, t);
  return lerp(lerp(a, b, t), lerp(b, c, t), t);
}

auto conicAt(Point p0, Point p1, Point p2, float w, float t) -> Point {
  const float s = 1.0f - t;
  const float b0 = s * s, b1 = 2.0f * s * t * w, b2 = t * t;
  const float d = b0 + b1 + b2;
  return {(p0.x * b0 + p1.x * b1 + p2.x * b2) / d, (p0.y * b0 + p1.y * b1 + p2.y * b2) / d};
}

} // namespace

auto PathData::generation() const -> uint64_t {
  uint64_t id = generation_id.load(std::memory_order_acquire);
  if (id == 0) {
    uint64_t fresh = g_next_generation.fetch_add(1, std::memory_order_relaxed);
    if (generation_id.compare_exchange_strong(id, fresh, std::memory_order_acq_rel)) return fresh;
  }
  return id;
}

Path::Path() = default;
Path::Path(const Path& other) = default;
Path::Path(Path&& other) noexcept = default;
auto Path::operator=(const Path& other) -> Path& = default;
auto Path::operator=(Path&& other) noexcept -> Path& = default;
Path::~Path() = default;

auto Path::mut() -> PathData& {
  if (!data) {
    data = std::make_shared<PathData>();
  } else if (data.use_count() > 1) {
    auto copy = std::make_shared<PathData>();
    copy->verbs = data->verbs;
    copy->points = data->points;
    copy->weights = data->weights;
    copy->contour_start = data->contour_start;
    copy->needs_move = data->needs_move;
    data = std::move(copy);
  }
  data->generation_id.store(0, std::memory_order_release);
  data->bounds_state.store(0, std::memory_order_release);
  data->fill_layers.store(0, std::memory_order_release);
  data->setMesh(nullptr);
  return *data;
}

namespace {

/// A drawing verb after close() (or on an empty path) starts a new contour at the last
/// contour's start, like SVG and Skia.
void ensureMove(PathData& d) {
  if (!d.needs_move) return;
  d.verbs.push_back(PathVerb::Move);
  d.points.push_back(d.contour_start);
  d.needs_move = false;
}

} // namespace

void Path::moveTo(Point p) {
  PathData& d = mut();
  // Consecutive moves collapse into the last one.
  if (!d.verbs.empty() && d.verbs.back() == PathVerb::Move) {
    d.points.back() = p;
  } else {
    d.verbs.push_back(PathVerb::Move);
    d.points.push_back(p);
  }
  d.contour_start = p;
  d.needs_move = false;
}

void Path::lineTo(Point p) {
  PathData& d = mut();
  ensureMove(d);
  d.verbs.push_back(PathVerb::Line);
  d.points.push_back(p);
}

void Path::quadTo(Point control, Point end) {
  PathData& d = mut();
  ensureMove(d);
  d.verbs.push_back(PathVerb::Quad);
  d.points.push_back(control);
  d.points.push_back(end);
}

void Path::conicTo(Point control, Point end, float weight) {
  if (!(weight > 0.0f) || !std::isfinite(weight)) {
    lineTo(end);
    return;
  }
  if (weight == 1.0f) {
    quadTo(control, end);
    return;
  }
  PathData& d = mut();
  ensureMove(d);
  d.verbs.push_back(PathVerb::Conic);
  d.points.push_back(control);
  d.points.push_back(end);
  d.weights.push_back(weight);
}

void Path::cubicTo(Point control1, Point control2, Point end) {
  PathData& d = mut();
  ensureMove(d);
  d.verbs.push_back(PathVerb::Cubic);
  d.points.push_back(control1);
  d.points.push_back(control2);
  d.points.push_back(end);
}

void Path::close() {
  PathData& d = mut();
  if (d.verbs.empty() || d.verbs.back() == PathVerb::Close) return;
  d.verbs.push_back(PathVerb::Close);
  d.needs_move = true;
}

void Path::reset() {
  data.reset();
}

void Path::arcTo(float rx, float ry, float rotation, bool large_arc, bool sweep, Point end) {
  PathData& d = mut();
  ensureMove(d);
  const Point start = d.points.back();
  rx = std::abs(rx);
  ry = std::abs(ry);
  if (!std::isfinite(rx) || !std::isfinite(ry) || !std::isfinite(rotation) || !std::isfinite(end.x) || !std::isfinite(end.y)) {
    // No such arc. (A point that is not finite makes the path draw nothing.)
    lineTo(end);
    return;
  }
  if (start.x == end.x && start.y == end.y) return;
  if (rx == 0.0f || ry == 0.0f) {
    lineTo(end);
    return;
  }

  // SVG implementation notes F.6.5: endpoint -> center parameterization.
  const double cos_r = std::cos(static_cast<double>(rotation));
  const double sin_r = std::sin(static_cast<double>(rotation));
  const double hx = (static_cast<double>(start.x) - end.x) * 0.5;
  const double hy = (static_cast<double>(start.y) - end.y) * 0.5;
  const double x1 = cos_r * hx + sin_r * hy;
  const double y1 = -sin_r * hx + cos_r * hy;
  double drx = rx, dry = ry;
  const double lambda = (x1 * x1) / (drx * drx) + (y1 * y1) / (dry * dry);
  if (lambda > 1.0) {
    const double s = std::sqrt(lambda);
    drx *= s;
    dry *= s;
  }
  const double num = drx * drx * dry * dry - drx * drx * y1 * y1 - dry * dry * x1 * x1;
  const double den = drx * drx * y1 * y1 + dry * dry * x1 * x1;
  double coef = den > 0.0 ? std::sqrt(std::max(num / den, 0.0)) : 0.0;
  if (large_arc == sweep) {
    coef = -coef;
  }
  const double cxp = coef * (drx * y1 / dry);
  const double cyp = coef * -(dry * x1 / drx);
  const double cx = cos_r * cxp - sin_r * cyp + (static_cast<double>(start.x) + end.x) * 0.5;
  const double cy = sin_r * cxp + cos_r * cyp + (static_cast<double>(start.y) + end.y) * 0.5;

  const double ux = (x1 - cxp) / drx, uy = (y1 - cyp) / dry;
  const double vx = (-x1 - cxp) / drx, vy = (-y1 - cyp) / dry;
  const double theta0 = std::atan2(uy, ux);
  double delta = std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
  const double two_pi = 6.283185307179586;
  if (sweep && delta < 0.0) {
    delta += two_pi;
  }
  if (!sweep && delta > 0.0) {
    delta -= two_pi;
  }

  // Unit-circle conics of at most 90 degrees, mapped through the ellipse matrix (affine maps
  // keep conic weights).
  const int n = std::max(1, static_cast<int>(std::ceil(std::abs(delta) / (1.5707963267948966 + 1e-9))));
  const double step = delta / n;
  const double w = std::cos(step * 0.5);
  const double k = std::tan(step * 0.5);
  auto map = [&](double ex, double ey) -> Point {
    const double sx = ex * drx, sy = ey * dry;
    return {static_cast<float>(cos_r * sx - sin_r * sy + cx), static_cast<float>(sin_r * sx + cos_r * sy + cy)};
  };
  for (int i = 0; i < n; i++) {
    const double a0 = theta0 + step * i;
    const double a1 = a0 + step;
    const double c0 = std::cos(a0), s0 = std::sin(a0);
    const Point ctrl = map(c0 - k * s0, s0 + k * c0);
    const Point to = (i == n - 1) ? end : map(std::cos(a1), std::sin(a1));
    conicTo(ctrl, to, static_cast<float>(w));
  }
}

void Path::addRect(const Rect& r) {
  moveTo({r.min_x, r.min_y});
  lineTo({r.max_x, r.min_y});
  lineTo({r.max_x, r.max_y});
  lineTo({r.min_x, r.max_y});
  close();
}

void Path::addRRect(const RRect& rr) {
  const Rect& r = rr.rect;
  const float w = r.width(), h = r.height();
  if (w <= 0.0f || h <= 0.0f) return;
  // CSS-style: radii shrink together so adjacent corners never overlap.
  const auto radius = [](float v) { return v > 0.0f && std::isfinite(v) ? v : 0.0f; }; // 0 for NaN
  float tl = radius(rr.rounding.tl), tr = radius(rr.rounding.tr);
  float bl = radius(rr.rounding.bl), br = radius(rr.rounding.br);
  float k = 1.0f;
  auto fit = [&](float a, float b, float len) {
    if (a + b > len && a + b > 0.0f) {
      k = std::min(k, len / (a + b));
    }
  };
  fit(tl, tr, w);
  fit(bl, br, w);
  fit(tl, bl, h);
  fit(tr, br, h);
  tl *= k;
  tr *= k;
  bl *= k;
  br *= k;
  if (tl + tr + bl + br == 0.0f) {
    addRect(r);
    return;
  }
  moveTo({r.min_x + tl, r.min_y});
  lineTo({r.max_x - tr, r.min_y});
  if (tr > 0.0f) {
    conicTo({r.max_x, r.min_y}, {r.max_x, r.min_y + tr}, CIRCLE_WEIGHT);
  }
  lineTo({r.max_x, r.max_y - br});
  if (br > 0.0f) {
    conicTo({r.max_x, r.max_y}, {r.max_x - br, r.max_y}, CIRCLE_WEIGHT);
  }
  lineTo({r.min_x + bl, r.max_y});
  if (bl > 0.0f) {
    conicTo({r.min_x, r.max_y}, {r.min_x, r.max_y - bl}, CIRCLE_WEIGHT);
  }
  lineTo({r.min_x, r.min_y + tl});
  if (tl > 0.0f) {
    conicTo({r.min_x, r.min_y}, {r.min_x + tl, r.min_y}, CIRCLE_WEIGHT);
  }
  close();
}

void Path::addOval(const Rect& b) {
  const Point c = b.center();
  moveTo({b.max_x, c.y});
  conicTo({b.max_x, b.max_y}, {c.x, b.max_y}, CIRCLE_WEIGHT);
  conicTo({b.min_x, b.max_y}, {b.min_x, c.y}, CIRCLE_WEIGHT);
  conicTo({b.min_x, b.min_y}, {c.x, b.min_y}, CIRCLE_WEIGHT);
  conicTo({b.max_x, b.min_y}, {b.max_x, c.y}, CIRCLE_WEIGHT);
  close();
}

void Path::addCircle(Point center, float radius) {
  addOval({center.x - radius, center.y - radius, center.x + radius, center.y + radius});
}

void Path::addPolygon(std::span<const Point> pts, bool close_contour) {
  if (pts.empty()) return;
  moveTo(pts[0]);
  for (size_t i = 1; i < pts.size(); i++) {
    lineTo(pts[i]);
  }
  if (close_contour) {
    close();
  }
}

void Path::addPath(const Path& other, const Matrix2D* matrix) {
  if (!other.data || other.data->verbs.empty()) return;
  // `other` may alias *this: take a reference that survives mut().
  const Arc<PathData> src = other.data;
  PathData& d = mut();
  const size_t first_point = d.points.size();
  d.verbs.insert(d.verbs.end(), src->verbs.begin(), src->verbs.end());
  d.points.insert(d.points.end(), src->points.begin(), src->points.end());
  d.weights.insert(d.weights.end(), src->weights.begin(), src->weights.end());
  if (matrix) {
    for (size_t i = first_point; i < d.points.size(); i++) {
      d.points[i] = matrix->mapPoint(d.points[i]);
    }
  }
  d.contour_start = matrix ? matrix->mapPoint(src->contour_start) : src->contour_start;
  d.needs_move = src->needs_move;
}

void Path::transform(const Matrix2D& matrix) {
  if (!data || data->points.empty()) return;
  PathData& d = mut();
  for (Point& p : d.points) {
    p = matrix.mapPoint(p);
  }
  d.contour_start = matrix.mapPoint(d.contour_start);
}

auto Path::transformed(const Matrix2D& matrix) const -> Path {
  Path p = *this;
  p.transform(matrix);
  return p;
}

auto Path::isEmpty() const -> bool {
  return !data || data->verbs.empty();
}

auto Path::getBounds() const -> Rect {
  if (!data || data->points.empty()) return {};
  if (data->bounds_state.load(std::memory_order_acquire) == 2) return data->bounds;
  BoundsAcc acc;
  for (const Point& p : data->points) {
    acc.add(p);
  }
  const Rect bounds = acc.rect();
  // One thread stores it; another that asks meanwhile uses what it worked out itself.
  uint8_t expected = 0;
  if (data->bounds_state.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
    data->bounds = bounds;
    data->bounds_state.store(2, std::memory_order_release);
  }
  return bounds;
}

auto Path::getTightBounds() const -> Rect {
  if (!data || data->points.empty()) return {};
  BoundsAcc acc;
  const Point* pts = data->points.data();
  const float* weights = data->weights.data();
  Point cur {};
  // Extrema of one coordinate of a quadratic / cubic lie at the roots of its derivative.
  auto quad_extrema = [&](Point p0, Point p1, Point p2) {
    for (int axis = 0; axis < 2; axis++) {
      const float a = axis ? p0.y : p0.x, b = axis ? p1.y : p1.x, c = axis ? p2.y : p2.x;
      const float den = a - 2.0f * b + c;
      if (den == 0.0f) continue;
      const float t = (a - b) / den;
      if (t > 0.0f && t < 1.0f) {
        acc.add(quadAt(p0, p1, p2, t));
      }
    }
  };
  auto cubic_extrema = [&](Point p0, Point p1, Point p2, Point p3) {
    for (int axis = 0; axis < 2; axis++) {
      const float v0 = axis ? p0.y : p0.x, v1 = axis ? p1.y : p1.x, v2 = axis ? p2.y : p2.x, v3 = axis ? p3.y : p3.x;
      const float a = -v0 + 3.0f * v1 - 3.0f * v2 + v3;
      const float b = 2.0f * (v0 - 2.0f * v1 + v2);
      const float c = v1 - v0;
      float roots[2];
      int n = 0;
      if (std::abs(a) < 1e-12f) {
        if (b != 0.0f) {
          roots[n++] = -c / b;
        }
      } else {
        const float disc = b * b - 4.0f * a * c;
        if (disc >= 0.0f) {
          const float s = std::sqrt(disc);
          roots[n++] = (-b + s) / (2.0f * a);
          roots[n++] = (-b - s) / (2.0f * a);
        }
      }
      for (int i = 0; i < n; i++) {
        if (roots[i] > 0.0f && roots[i] < 1.0f) {
          acc.add(cubicAt(p0, p1, p2, p3, roots[i]));
        }
      }
    }
  };
  for (PathVerb verb : data->verbs) {
    switch (verb) {
      case PathVerb::Move:
      case PathVerb::Line:
        cur = *pts++;
        acc.add(cur);
        break;
      case PathVerb::Quad:
        quad_extrema(cur, pts[0], pts[1]);
        cur = pts[1];
        acc.add(cur);
        pts += 2;
        break;
      case PathVerb::Conic: {
        // No closed form worth its weight: sample densely (bounds are a hint, not geometry).
        const float w = *weights++;
        for (int i = 1; i < 16; i++) {
          acc.add(conicAt(cur, pts[0], pts[1], w, static_cast<float>(i) / 16.0f));
        }
        cur = pts[1];
        acc.add(cur);
        pts += 2;
        break;
      }
      case PathVerb::Cubic:
        cubic_extrema(cur, pts[0], pts[1], pts[2]);
        cur = pts[2];
        acc.add(cur);
        pts += 3;
        break;
      case PathVerb::Close: break;
    }
  }
  return acc.rect();
}

auto Path::verbs() const -> std::span<const PathVerb> {
  return data ? std::span<const PathVerb>(data->verbs) : std::span<const PathVerb>();
}

auto Path::points() const -> std::span<const Point> {
  return data ? std::span<const Point>(data->points) : std::span<const Point>();
}

auto Path::conicWeights() const -> std::span<const float> {
  return data ? std::span<const float>(data->weights) : std::span<const float>();
}

auto Path::getGenerationId() const -> uint64_t {
  return data && !data->verbs.empty() ? data->generation() : 0;
}

} // namespace regfx
