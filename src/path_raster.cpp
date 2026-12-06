#include "trace.hpp"
#include "path_raster.hpp"
#include "path_internal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace regfx::pathr {

namespace {

constexpr float INV_TILE = 1.0f / static_cast<float>(TILE);
constexpr float TILE_F = static_cast<float>(TILE);
/// Pieces flatter than this contribute no area (they keep their crossing events).
constexpr float FLAT_EPS = 1e-5f;
constexpr int MAX_CURVE_SEGMENTS = 2048;
constexpr int64_t MAX_GRID_TILES = 1 << 22;

enum Touch : int {
  TOUCH_NONE = 0,
  TOUCH_TOP_ON_LEFT = 1,    // the upper end of the piece lies on the tile's left edge
  TOUCH_BOTTOM_ON_LEFT = 2, // the lower end does
};

// ---------------------------------------------------------------------------------------------
// Flattening
// ---------------------------------------------------------------------------------------------

auto segmentsFor(float deviation, float tolerance) -> int {
  if (!(deviation > 0.0f)) return 1;
  const float n = std::ceil(std::sqrt(deviation / tolerance));
  return static_cast<int>(std::clamp(n, 1.0f, static_cast<float>(MAX_CURVE_SEGMENTS)));
}

auto len(float x, float y) -> float {
  return std::sqrt(x * x + y * y);
}

/// `emit(point, smooth)`: `smooth` marks interior points of a curve (the stroker joins those
/// with an arc instead of the paint's join).
template<class F>
void flattenQuad(Point p0, Point p1, Point p2, float tol, F&& emit) {
  // Chord deviation of a uniform split in n: |p0 - 2 p1 + p2| / (4 n^2).
  const float dev = len(p0.x - 2.0f * p1.x + p2.x, p0.y - 2.0f * p1.y + p2.y) * 0.25f;
  const int n = segmentsFor(dev, tol);
  const float dt = 1.0f / static_cast<float>(n);
  for (int i = 1; i < n; i++) {
    const float t = dt * static_cast<float>(i);
    const float s = 1.0f - t;
    emit(Point {s * s * p0.x + 2.0f * s * t * p1.x + t * t * p2.x, s * s * p0.y + 2.0f * s * t * p1.y + t * t * p2.y}, true);
  }
  emit(p2, false);
}

template<class F>
void flattenConic(Point p0, Point p1, Point p2, float w, float tol, F&& emit) {
  const float dev = len(p0.x - 2.0f * p1.x + p2.x, p0.y - 2.0f * p1.y + p2.y) * 0.25f * std::max(w, 1.0f) * 1.25f;
  const int n = segmentsFor(dev, tol);
  const float dt = 1.0f / static_cast<float>(n);
  for (int i = 1; i < n; i++) {
    const float t = dt * static_cast<float>(i);
    const float s = 1.0f - t;
    const float b0 = s * s, b1 = 2.0f * s * t * w, b2 = t * t;
    const float inv = 1.0f / (b0 + b1 + b2);
    emit(Point {(b0 * p0.x + b1 * p1.x + b2 * p2.x) * inv, (b0 * p0.y + b1 * p1.y + b2 * p2.y) * inv}, true);
  }
  emit(p2, false);
}

template<class F>
void flattenCubic(Point p0, Point p1, Point p2, Point p3, float tol, F&& emit) {
  // Wang's formula for degree 3.
  const float d1 = len(p0.x - 2.0f * p1.x + p2.x, p0.y - 2.0f * p1.y + p2.y);
  const float d2 = len(p1.x - 2.0f * p2.x + p3.x, p1.y - 2.0f * p2.y + p3.y);
  const int n = segmentsFor(0.75f * std::max(d1, d2), tol);
  const float dt = 1.0f / static_cast<float>(n);
  for (int i = 1; i < n; i++) {
    const float t = dt * static_cast<float>(i);
    const float s = 1.0f - t;
    const float b0 = s * s * s, b1 = 3.0f * s * s * t, b2 = 3.0f * s * t * t, b3 = t * t * t;
    emit(Point {b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x, b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y}, true);
  }
  emit(p3, false);
}

/// Walks the path as polylines. `matrix` (optional) is applied to the control points first.
///   begin(point)            a contour starts
///   point(p, smooth)        next vertex
///   end(closed, drawn)      the contour is complete; `drawn` is false for a lone moveTo
/// Tangents of the path segment whose points are being emitted (see walkPath).
struct SegmentInfo {
  Point start_tangent {};
  Point end_tangent {};
  int id = 0;
};

/// First of the candidates that is not a null vector.
inline auto tangentOf(Point a, Point b, Point c) -> Point {
  if (a.x != 0.0f || a.y != 0.0f) return a;
  if (b.x != 0.0f || b.y != 0.0f) return b;
  return c;
}

/// `info` (optional) is updated before the points of every line / curve are emitted.
template<class Begin, class PointFn, class End>
void walkPath(const Path& path, const Matrix2D* matrix, float tol, Begin&& begin, PointFn&& point, End&& end,
              SegmentInfo* info = nullptr, const Point* points = nullptr) {
  const auto verbs = path.verbs();
  // `points`: the path's points, already mapped (then `matrix` is null).
  const Point* pts = points ? points : path.points().data();
  const float* weights = path.conicWeights().data();
  auto map = [&](Point p) { return matrix ? matrix->mapPoint(p) : p; };
  Point cur {};
  bool open = false;
  bool drawn = false;
  for (PathVerb verb : verbs) {
    switch (verb) {
      case PathVerb::Move:
        if (open) {
          end(false, drawn);
        }
        cur = map(*pts++);
        begin(cur);
        open = true;
        drawn = false;
        break;
      case PathVerb::Line: {
        const Point e = map(*pts++);
        if (info) {
          *info = {e - cur, e - cur, info->id + 1};
        }
        cur = e;
        point(cur, false);
        drawn = true;
        break;
      }
      case PathVerb::Quad: {
        const Point c = map(pts[0]), e = map(pts[1]);
        if (info) {
          *info = {tangentOf(c - cur, e - cur, {}), tangentOf(e - c, e - cur, {}), info->id + 1};
        }
        flattenQuad(cur, c, e, tol, point);
        cur = e;
        pts += 2;
        drawn = true;
        break;
      }
      case PathVerb::Conic: {
        const Point c = map(pts[0]), e = map(pts[1]);
        if (info) {
          *info = {tangentOf(c - cur, e - cur, {}), tangentOf(e - c, e - cur, {}), info->id + 1};
        }
        flattenConic(cur, c, e, *weights++, tol, point);
        cur = e;
        pts += 2;
        drawn = true;
        break;
      }
      case PathVerb::Cubic: {
        const Point c1 = map(pts[0]), c2 = map(pts[1]), e = map(pts[2]);
        if (info) {
          *info = {tangentOf(c1 - cur, c2 - cur, e - cur), tangentOf(e - c2, e - c1, e - cur), info->id + 1};
        }
        flattenCubic(cur, c1, c2, e, tol, point);
        cur = e;
        pts += 3;
        drawn = true;
        break;
      }
      case PathVerb::Close:
        if (open) {
          end(true, true);
        }
        open = false;
        break;
    }
  }
  if (open) {
    end(false, drawn);
  }
}

// ---------------------------------------------------------------------------------------------
// Stroker: polyline -> outline polygons (local space). Every outline winds the same way, so
// overlapping parts union under the non-zero rule.
// ---------------------------------------------------------------------------------------------

struct Stroker {
  float hw = 0.5f;       // half width
  float arc_step = 0.5f; // max angle between two points of a round join / cap
  float cos_arc_step = 0.87f;
  Cap cap = Cap::Butt;
  Join join = Join::Miter;
  float miter_limit = 4.0f;
  const Matrix2D* matrix = nullptr;
  std::vector<float>* lines = nullptr;
  std::vector<Point>* fwd = nullptr;
  std::vector<Point>* bwd = nullptr;

  void polygon(const Point* p, size_t n) const {
    if (n < 2) return;
    Point prev = matrix->mapPoint(p[n - 1]);
    for (size_t i = 0; i < n; i++) {
      const Point q = matrix->mapPoint(p[i]);
      lines->insert(lines->end(), {prev.x, prev.y, q.x, q.y});
      prev = q;
    }
  }

  /// Points strictly between c + from and c + to along the shorter arc.
  void arc(std::vector<Point>& out, Point c, Point from, Point to) const {
    const float cross = from.x * to.y - from.y * to.x;
    const float dot = from.x * to.x + from.y * to.y;
    const float angle = std::atan2(cross, dot);
    const int n = static_cast<int>(std::ceil(std::abs(angle) / arc_step));
    if (n < 2) return;
    const float step = angle / static_cast<float>(n);
    const float cs = std::cos(step), sn = std::sin(step);
    // Interior vertices sit slightly outside the circle so that the polygon has the area of
    // the arc it replaces (an inscribed one would make small dots and caps visibly thin).
    const float k = std::sqrt(std::abs(step) / std::max(std::abs(sn), 1e-6f));
    Point v = from;
    for (int i = 1; i < n; i++) {
      v = {v.x * cs - v.y * sn, v.x * sn + v.y * cs};
      out.push_back({c.x + v.x * k, c.y + v.y * k});
    }
  }

  /// Join at `p` between directions d0 -> d1 (unit); n0 / n1 are their left normals * hw.
  /// `min_len` is the length of the shorter adjacent segment.
  /// `miter_dot` is the cosine of the turning angle of the path itself at `p`: the chords of
  /// a flattened curve can be a few degrees off its end tangents, which would flip the miter
  /// limit test for corners close to the limit.
  /// `t0` / `t1` are the unit tangents of the path itself arriving at and leaving `p`.
  void joinAt(Point p, Point d0, Point d1, Point n0, Point n1, bool smooth, float min_len, Point t0, Point t1) const {
    const float miter_dot = t0.x * t1.x + t0.y * t1.y;
    const float cross = d0.x * d1.y - d0.y * d1.x;
    const float dot = d0.x * d1.x + d0.y * d1.y;
    if (std::abs(cross) < 1e-6f && dot > 0.0f) {
      fwd->push_back(p + n1);
      bwd->push_back(p - n1);
      return;
    }
    // Turning right (cross < 0) leaves the left side on the outside of the corner.
    const bool left_outer = cross < 0.0f;
    std::vector<Point>& outer = left_outer ? *fwd : *bwd;
    std::vector<Point>& inner = left_outer ? *bwd : *fwd;
    const float s = left_outer ? 1.0f : -1.0f;
    const Point a = n0 * s, b = n1 * s;

    // Where the two offset lines meet: p -+ tip.
    const float k_tip = 1.0f / (1.0f + dot);
    const Point tip {(a.x + b.x) * k_tip, (a.y + b.y) * k_tip};

    // Inside of the corner: the offset lines intersect at p - tip as long as both segments
    // reach that far. Otherwise go through the pivot, which keeps the outline's winding when
    // the segments are shorter than the stroke is wide.
    if (dot > -0.9f && hw * std::abs(cross) * k_tip <= min_len) {
      inner.push_back(p - tip);
    } else {
      inner.push_back(p - a);
      inner.push_back(p);
      inner.push_back(p - b);
    }

    const Join j = smooth ? Join::Round : join;
    const bool chords_are_tangents = t0.x == d0.x && t0.y == d0.y && t1.x == d1.x && t1.y == d1.y;
    if (chords_are_tangents) {
      if (j == Join::Round && dot >= cos_arc_step) {
        // An arc this short is one chord; its corner is as close to the arc as the chord is.
        outer.push_back(p + tip);
        return;
      }
      outer.push_back(p + a);
      if (j == Join::Round) {
        arc(outer, p, a, b);
      } else if (j == Join::Miter) {
        // Miter length / stroke width = 1 / cos(theta / 2) with theta the turning angle.
        const float cos_half_sq = (1.0f + dot) * 0.5f;
        if (cos_half_sq > 1e-6f && dot > -0.999f && 1.0f <= miter_limit * miter_limit * cos_half_sq) {
          outer.back() = p + tip;
          return; // the tip replaces both corner points
        }
      }
      outer.push_back(p + b);
      return;
    }

    // A curve ends or starts here. Its last chord can point well away from its tangent (a
    // tight hook at the end of a cubic), so the join is built between the offsets of the true
    // tangents, and the chord offsets on both sides lead into it.
    const Point ta {-t0.y * hw * s, t0.x * hw * s}, tb {-t1.y * hw * s, t1.x * hw * s};
    outer.push_back(p + a);
    outer.push_back(p + ta);
    if (j == Join::Round) {
      arc(outer, p, ta, tb);
    } else if (j == Join::Miter) {
      const float cos_half_sq = (1.0f + miter_dot) * 0.5f;
      if (cos_half_sq > 1e-6f && miter_dot > -0.999f && 1.0f <= miter_limit * miter_limit * cos_half_sq) {
        const float k = 1.0f / (1.0f + miter_dot);
        outer.push_back({p.x + (ta.x + tb.x) * k, p.y + (ta.y + tb.y) * k});
      }
    }
    outer.push_back(p + tb);
    outer.push_back(p + b);
  }

  void capAt(std::vector<Point>& out, Point p, Point d, Point n) const {
    // From p + n to p - n around the end that looks along d.
    const Point e = d * hw;
    if (cap == Cap::Square) {
      out.push_back(p + n + e);
      out.push_back(p - n + e);
    } else if (cap == Cap::Round) {
      arc(out, p, n, e);
      out.push_back(p + e);
      arc(out, p, e, -n);
    }
  }

  void dot(Point p) const {
    if (cap == Cap::Butt) return;
    std::vector<Point>& out = *fwd;
    out.clear();
    if (cap == Cap::Square) {
      out.insert(out.end(), {{p.x - hw, p.y - hw}, {p.x - hw, p.y + hw}, {p.x + hw, p.y + hw}, {p.x + hw, p.y - hw}});
    } else {
      // A regular polygon with the area of the disc.
      const int n = std::max(8, static_cast<int>(std::ceil(6.2831853f / arc_step)));
      const float step = 6.2831853f / static_cast<float>(n);
      const float cs = std::cos(step), sn = std::sin(step);
      const float r = hw * std::sqrt(step / sn);
      Point v {r, 0.0f};
      for (int i = 0; i < n; i++) {
        out.push_back(p + v);
        v = {v.x * cs - v.y * sn, v.x * sn + v.y * cs};
      }
    }
    polygon(out.data(), out.size());
  }

  /// `pts[i]` with `smooth[i]` telling whether vertex i is interior to a curve.
  /// `tin` / `tout` (optional): true tangent of the path arriving at / leaving vertex i, a
  /// null vector where the chord is to be used.
  void contour(const Point* pts, const uint8_t* smooth, size_t n, bool closed, const Point* tin = nullptr,
               const Point* tout = nullptr) const {
    if (n == 0) return;
    if (n == 1) {
      dot(pts[0]);
      return;
    }
    fwd->clear();
    bwd->clear();
    auto dir = [&](size_t i, size_t j, Point& d, Point& nrm) -> float {
      const float dx = pts[j].x - pts[i].x, dy = pts[j].y - pts[i].y;
      const float length = std::sqrt(dx * dx + dy * dy);
      const float inv = 1.0f / length;
      d = {dx * inv, dy * inv};
      nrm = {-d.y * hw, d.x * hw};
      return length;
    };
    // Unit tangent of the path at vertex i: the true one where it is known, else the chord.
    auto tangent = [&](const Point* t, size_t i, Point chord) -> Point {
      if (!t) return chord;
      const float l = t[i].x * t[i].x + t[i].y * t[i].y;
      return l > 0.0f ? t[i] * (1.0f / std::sqrt(l)) : chord;
    };
    const size_t seg_count = closed ? n : n - 1;
    Point d_prev, n_prev, d_first, n_first;
    const float len_first = dir(0, 1 % n, d_first, n_first);
    float len_prev = len_first;
    if (closed) {
      len_prev = dir(n - 1, 0, d_prev, n_prev);
      joinAt(pts[0], d_prev, d_first, n_prev, n_first, smooth[0] != 0, std::min(len_prev, len_first), tangent(tin, 0, d_prev), tangent(tout, 0, d_first));
      len_prev = len_first;
    } else {
      fwd->push_back(pts[0] + n_first);
      bwd->push_back(pts[0] - n_first);
    }
    d_prev = d_first;
    n_prev = n_first;
    for (size_t i = 1; i < seg_count; i++) {
      Point d, nrm;
      const float length = dir(i, (i + 1) % n, d, nrm);
      joinAt(pts[i], d_prev, d, n_prev, nrm, smooth[i] != 0, std::min(len_prev, length), tangent(tin, i, d_prev), tangent(tout, i, d));
      d_prev = d;
      n_prev = nrm;
      len_prev = length;
    }
    if (closed) {
      // Two loops: the left side forward and the right side backward wind the same way
      // around the band between them.
      polygon(fwd->data(), fwd->size());
      std::reverse(bwd->begin(), bwd->end());
      polygon(bwd->data(), bwd->size());
      return;
    }
    fwd->push_back(pts[n - 1] + n_prev);
    capAt(*fwd, pts[n - 1], d_prev, n_prev);
    bwd->push_back(pts[n - 1] - n_prev);
    for (size_t i = bwd->size(); i-- > 0;) {
      fwd->push_back((*bwd)[i]);
    }
    capAt(*fwd, pts[0], -d_first, -n_first);
    polygon(fwd->data(), fwd->size());
  }
};

/// Cuts a polyline into dashes by arc length and hands each one to `emit(points, flags, n,
/// closed)`. The pattern is already validated: `count` even, every length >= 0, total > 0.
struct Dasher {
  const float* pattern = nullptr;
  int count = 0;
  float total = 0.0f;
  float phase = 0.0f;
  /// Dashes left for the whole path, against degenerate patterns: a budget per contour lets a
  /// few bytes of path data (many long contours, a tiny pattern) ask for gigabytes of dashes.
  /// The rest of the path is then left without its stroke.
  int budget = 1 << 20;
  std::vector<Point> cur;
  std::vector<uint8_t> cur_flags;
  std::vector<Point> first;
  std::vector<uint8_t> first_flags;

  void push(Point p, uint8_t flag) {
    if (!cur.empty() && cur.back().x == p.x && cur.back().y == p.y) return;
    cur.push_back(p);
    cur_flags.push_back(flag);
  }

  template<class Emit>
  void run(const Point* pts, const uint8_t* flags, size_t n, bool closed, Emit&& emit) {
    if (n < 2) return;
    // Where in the pattern the contour starts.
    float offset = std::fmod(phase, total);
    if (offset < 0.0f) {
      offset += total;
    }
    int idx = 0;
    while (offset >= pattern[idx] && offset > 0.0f) {
      offset -= pattern[idx];
      idx = (idx + 1) % count;
    }
    float remaining = pattern[idx] - offset;
    bool on = (idx & 1) == 0;
    const bool starts_on = on;
    bool have_first = false; // the dash that began at the start of a closed contour is held back
    bool toggled = false;
    cur.clear();
    cur_flags.clear();

    auto finish = [&]() {
      if (cur.empty()) return;
      if (closed && starts_on && !toggled) {
        first.swap(cur);
        first_flags.swap(cur_flags);
        have_first = true;
      } else {
        emit(cur.data(), cur_flags.data(), cur.size(), false);
      }
      cur.clear();
      cur_flags.clear();
    };

    const size_t seg_count = closed ? n : n - 1;
    for (size_t i = 0; i < seg_count && budget > 0; i++) {
      const Point a = pts[i], b = pts[(i + 1) % n];
      const float length = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
      if (!(length > 0.0f)) continue;
      const uint8_t end_flag = flags[(i + 1) % n];
      float pos = 0.0f;
      if (on) {
        push(a, 0);
      }
      while (budget > 0) {
        if (remaining > length - pos) {
          // The interval runs past this segment.
          remaining -= length - pos;
          if (on) {
            push(b, end_flag);
          }
          break;
        }
        // The interval ends on this segment: switch between dash and gap there.
        pos += remaining;
        const float t = pos / length;
        const Point at = pos >= length ? b : Point {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
        if (on) {
          push(at, 0);
          finish();
        }
        toggled = true;
        budget--;
        idx = (idx + 1) % count;
        remaining = pattern[idx];
        on = !on;
        if (on) {
          push(at, 0);
        }
      }
    }

    if (closed && on && !toggled && !cur.empty()) {
      // Never interrupted: the whole contour is one dash.
      if (cur.size() > 1 && cur.back().x == cur.front().x && cur.back().y == cur.front().y) {
        cur.pop_back();
        cur_flags.pop_back();
      }
      cur_flags.front() = flags[0];
      emit(cur.data(), cur_flags.data(), cur.size(), cur.size() > 2);
      return;
    }
    if (have_first) {
      if (on && !cur.empty()) {
        // The last dash runs into the first one across the closing point.
        size_t from = 0;
        if (cur.back().x == first.front().x && cur.back().y == first.front().y) {
          cur_flags.back() = flags[0];
          from = 1;
        }
        cur.insert(cur.end(), first.begin() + static_cast<ptrdiff_t>(from), first.end());
        cur_flags.insert(cur_flags.end(), first_flags.begin() + static_cast<ptrdiff_t>(from), first_flags.end());
        emit(cur.data(), cur_flags.data(), cur.size(), false);
        return;
      }
      emit(first.data(), first_flags.data(), first.size(), false);
    }
    if (on && !cur.empty()) {
      emit(cur.data(), cur_flags.data(), cur.size(), false);
    }
  }
};

/// Largest singular value of the linear part: how much the matrix can stretch a length.
auto maxScale(const Matrix2D& m) -> float {
  const float s1 = m.a * m.a + m.b * m.b + m.c * m.c + m.d * m.d;
  const float s2 = std::sqrt((m.a * m.a + m.b * m.b - m.c * m.c - m.d * m.d) * (m.a * m.a + m.b * m.b - m.c * m.c - m.d * m.d) +
                             4.0f * (m.a * m.c + m.b * m.d) * (m.a * m.c + m.b * m.d));
  return std::sqrt(std::max((s1 + s2) * 0.5f, 0.0f));
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Tiler
// ---------------------------------------------------------------------------------------------

void Builder::begin(int w, int h) {
  w_ = w;
  h_ = h;
  max_x_ = static_cast<float>(w) * TILE_F;
  max_y_ = static_cast<float>(h) * TILE_F;
  backdrop_.assign(static_cast<size_t>(w + 1) * h, 0);
  counts_.assign(static_cast<size_t>(w) * h, 0);
  boxes_.assign(static_cast<size_t>(w) * h, TileBox {});
  pieces_.clear();
}

/// Tile-relative extent of something inside `tile` (any order of the two points).
void Builder::grow(uint32_t tile, float x0, float y0, float x1, float y1) {
  TileBox& box = boxes_[tile];
  constexpr float slack = 1e-3f; // intersections are only accurate to rounding
  // Values are within [0, TILE]: truncation is floor, and truncation + 1 is ceil.
  const auto lo = [](float v) { return static_cast<uint8_t>(static_cast<int>(std::max(v - slack, 0.0f))); };
  const auto hi = [](float v) { return static_cast<uint8_t>(std::min(static_cast<int>(v + slack) + 1, TILE)); };
  box.l = std::min(box.l, lo(std::min(x0, x1)));
  box.t = std::min(box.t, lo(std::min(y0, y1)));
  box.r = std::max(box.r, hi(std::max(x0, x1)));
  box.b = std::max(box.b, hi(std::max(y0, y1)));
}

void Builder::emit(int row, int col, float gx0, float gy0, float gx1, float gy1, bool down, float dxdy, int touch) {
  const float ox = static_cast<float>(col) * TILE_F;
  const float oy = static_cast<float>(row) * TILE_F;
  const bool flat = gy1 - gy0 < FLAT_EPS;
  const uint32_t tile = static_cast<uint32_t>(row * w_ + col);
  grow(tile, gx0 - ox, gy0 - oy, gx1 - ox, gy1 - oy);
  if (flat && touch == TOUCH_NONE) return;
  // Stored along the path: P0 is where the path enters the piece.
  float x0 = std::clamp((down ? gx0 : gx1) - ox, 0.0f, TILE_F);
  float y0 = std::clamp((down ? gy0 : gy1) - oy, 0.0f, TILE_F);
  float y1 = std::clamp((down ? gy1 : gy0) - oy, 0.0f, TILE_F);
  float slope = dxdy;
  if (flat) {
    // Only the crossing matters; make the area term exactly zero.
    slope = 0.0f;
    const float y = (touch == TOUCH_TOP_ON_LEFT) ? std::clamp(gy0 - oy, 0.0f, TILE_F) : std::clamp(gy1 - oy, 0.0f, TILE_F);
    y0 = y1 = y;
  }
  // The path enters through the left edge when its first point is the touching end.
  if (touch != TOUCH_NONE) {
    const bool top_is_p0 = down;
    const bool touch_at_p0 = (touch == TOUCH_TOP_ON_LEFT) == top_is_p0;
    if (touch_at_p0) {
      x0 = 0.0f;
      y0 += EDGE_FLAG;
      boxes_[tile].crossings--;
    } else {
      y1 += EDGE_FLAG;
      boxes_[tile].crossings++;
    }
  }
  counts_[tile]++;
  pieces_.push_back({tile, {x0, y0, y1, slope}});
}

void Builder::span(int row, float xs, float ys, float xe, float ye, bool down, float dxdy) {
  const int cs = std::min(static_cast<int>(xs * INV_TILE), w_ - 1);
  const int ce = std::min(static_cast<int>(xe * INV_TILE), w_ - 1);
  if (cs == ce) {
    emit(row, cs, xs, ys, xe, ye, down, dxdy, TOUCH_NONE);
    return;
  }
  const float dydx = (ye - ys) / (xe - xs);
  float px = xs, py = ys;
  if (ce > cs) {
    for (int c = cs; c < ce; c++) {
      const float gx = static_cast<float>(c + 1) * TILE_F;
      const float gy = std::clamp(ys + (gx - xs) * dydx, py, ye);
      emit(row, c, px, py, gx, gy, down, dxdy, c == cs ? TOUCH_NONE : TOUCH_TOP_ON_LEFT);
      px = gx;
      py = gy;
    }
    emit(row, ce, px, py, xe, ye, down, dxdy, TOUCH_TOP_ON_LEFT);
  } else {
    for (int c = cs; c > ce; c--) {
      const float gx = static_cast<float>(c) * TILE_F;
      const float gy = std::clamp(ys + (gx - xs) * dydx, py, ye);
      emit(row, c, px, py, gx, gy, down, dxdy, TOUCH_BOTTOM_ON_LEFT);
      px = gx;
      py = gy;
    }
    emit(row, ce, px, py, xe, ye, down, dxdy, TOUCH_NONE);
  }
}

void Builder::horizontal(float ax, float bx, float y) {
  // No area, but every vertical grid line it crosses is a left-edge crossing.
  const int row = std::min(static_cast<int>(y * INV_TILE), h_ - 1);
  const int cs = std::min(static_cast<int>(ax * INV_TILE), w_ - 1);
  const int ce = std::min(static_cast<int>(bx * INV_TILE), w_ - 1);
  const float yr = std::clamp(y - static_cast<float>(row) * TILE_F, 0.0f, TILE_F);
  // It separates two winding numbers, so it counts for the extent of every tile it is in.
  for (int c = std::min(cs, ce); c <= std::max(cs, ce); c++) {
    const float ox = static_cast<float>(c) * TILE_F;
    grow(static_cast<uint32_t>(row * w_ + c), std::clamp(std::min(ax, bx) - ox, 0.0f, TILE_F), yr,
         std::clamp(std::max(ax, bx) - ox, 0.0f, TILE_F), yr);
  }
  if (cs == ce) return;
  if (ce > cs) {
    for (int c = cs + 1; c <= ce; c++) {
      const uint32_t tile = static_cast<uint32_t>(row * w_ + c);
      counts_[tile]++;
      boxes_[tile].crossings--;
      pieces_.push_back({tile, {0.0f, yr + EDGE_FLAG, yr, 0.0f}}); // enters
    }
  } else {
    for (int c = cs; c > ce; c--) {
      const uint32_t tile = static_cast<uint32_t>(row * w_ + c);
      counts_[tile]++;
      boxes_[tile].crossings++;
      pieces_.push_back({tile, {0.0f, yr, yr + EDGE_FLAG, 0.0f}}); // leaves
    }
  }
}

void Builder::lineInside(float ax, float ay, float bx, float by) {
  if (ay == by) {
    horizontal(ax, bx, ay);
    return;
  }
  const bool down = by > ay;
  const float tx = down ? ax : bx, ty = down ? ay : by;
  const float ex = down ? bx : ax, ey = down ? by : ay;
  const float dxdy = (ex - tx) / (ey - ty);
  const float x_lo = std::min(ax, bx), x_hi = std::max(ax, bx);
  const int r0 = std::min(static_cast<int>(ty * INV_TILE), h_ - 1);
  const int r1 = std::min(static_cast<int>(ey * INV_TILE), h_ - 1);
  float xs = tx, ys = ty;
  for (int r = r0; r < r1; r++) {
    const float ye = static_cast<float>(r + 1) * TILE_F;
    const float xe = std::clamp(tx + (ye - ty) * dxdy, x_lo, x_hi);
    span(r, xs, ys, xe, ye, down, dxdy);
    // Winding of every tile corner to the right of the crossing, in the row below.
    const int c = std::min(static_cast<int>(xe * INV_TILE), w_ - 1);
    backdrop_[static_cast<size_t>(r + 1) * (w_ + 1) + c + 1] += down ? 1 : -1;
    xs = xe;
    ys = ye;
  }
  span(r1, xs, ys, ex, ey, down, dxdy);
}

void Builder::lineClipped(float ax, float ay, float bx, float by) {
  // Geometry above, below or to the right of the grid never changes a pixel inside it.
  // Geometry to the left only matters through its winding: it is projected onto x = 0.
  // (A point on the top or left boundary belongs to the grid, like any point on a tile edge.)
  if (std::max(ay, by) < 0.0f || std::min(ay, by) >= max_y_ || std::min(ax, bx) >= max_x_) {
    return;
  }
  if (ay == by) {
    ax = std::clamp(ax, 0.0f, max_x_);
    bx = std::clamp(bx, 0.0f, max_x_);
    lineInside(ax, ay, bx, by);
    return;
  }
  const float dxdy = (bx - ax) / (by - ay);
  if ((ay < 0.0f) != (by < 0.0f)) {
    // Crosses the top of the grid: the tiles of row 0 to the right of the crossing start
    // with that winding.
    const float xc = ax + (0.0f - ay) * dxdy;
    if (xc < max_x_) {
      const int c = std::min(static_cast<int>(std::max(xc, 0.0f) * INV_TILE), w_ - 1);
      backdrop_[c + 1] += by > ay ? 1 : -1;
    }
    if (ay < 0.0f) {
      ax = xc;
      ay = 0.0f;
    } else {
      bx = xc;
      by = 0.0f;
    }
  }
  if (ay > max_y_) {
    ax = ax + (max_y_ - ay) * dxdy;
    ay = max_y_;
  } else if (by > max_y_) {
    bx = bx + (max_y_ - by) * dxdy;
    by = max_y_;
  }
  if (ay == by) return;

  auto right_part = [&](float x0, float y0, float x1, float y1) {
    if (x0 >= max_x_ && x1 >= max_x_) return;
    if (x0 > max_x_) {
      y0 = y0 + (max_x_ - x0) / dxdy;
      x0 = max_x_;
    } else if (x1 > max_x_) {
      y1 = y1 + (max_x_ - x1) / dxdy;
      x1 = max_x_;
    }
    y0 = std::clamp(y0, 0.0f, max_y_);
    y1 = std::clamp(y1, 0.0f, max_y_);
    lineInside(x0, y0, x1, y1);
  };
  if (ax <= 0.0f && bx <= 0.0f) {
    lineInside(0.0f, ay, 0.0f, by);
  } else if (ax < 0.0f) {
    const float ym = std::clamp(ay + (0.0f - ax) / dxdy, std::min(ay, by), std::max(ay, by));
    lineInside(0.0f, ay, 0.0f, ym);
    right_part(0.0f, ym, bx, by);
  } else if (bx < 0.0f) {
    const float ym = std::clamp(by + (0.0f - bx) / dxdy, std::min(ay, by), std::max(ay, by));
    right_part(ax, ay, 0.0f, ym);
    lineInside(0.0f, ym, 0.0f, by);
  } else {
    right_part(ax, ay, bx, by);
  }
}

void Builder::line(float ax, float ay, float bx, float by) {
  if (clip_) {
    lineClipped(ax, ay, bx, by);
  } else {
    lineInside(ax, ay, bx, by);
  }
}

/// Whole-path version of the question resolveFill asks per tile: is the fill one consistently
/// oriented layer? Answered in the path's own coordinates, once per path (the answer does not
/// depend on the transform), by sweeping its finely flattened outline top to bottom: between
/// two consecutive vertex heights no edge starts or ends, so if the edges crossing such a band
/// are in the same left-to-right order at its top and at its bottom nothing intersects inside
/// it, and the winding numbers between them can be read off once. Conservative: a crossing,
/// touching layers or too much work all answer "no", which only costs speed.
auto classifyFill(const Path& path) -> bool {
  struct Edge {
    double x0, y0, slope, lo, hi;
    int delta;
  };
  const Rect bounds = path.getBounds();
  const float extent = std::max(bounds.width(), bounds.height());
  if (!(extent > 0.0f) || !std::isfinite(extent)) return true;
  std::vector<Edge> edges;
  std::vector<double> ys;
  const auto add = [&](Point a, Point b) {
    ys.push_back(b.y);
    if (a.y == b.y) return;
    const double slope = (static_cast<double>(b.x) - a.x) / (static_cast<double>(b.y) - a.y);
    edges.push_back({a.x, a.y, slope, std::min<double>(a.y, b.y), std::max<double>(a.y, b.y), b.y > a.y ? 1 : -1});
  };
  Point start {}, prev {};
  walkPath(
      path, nullptr, extent * 1e-4f,
      [&](Point p) {
        start = prev = p;
        ys.push_back(p.y);
      },
      [&](Point p, bool) {
        add(prev, p);
        prev = p;
      },
      [&](bool, bool) {
        if (prev.x != start.x || prev.y != start.y) {
          add(prev, start);
        }
      });
  if (edges.empty()) return true;
  std::sort(ys.begin(), ys.end());
  ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
  std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.lo < b.lo; });

  std::vector<uint32_t> active;
  std::vector<double> xm;
  size_t next = 0;
  int lowest = 0, highest = 0;
  // Bands times edges in a band; a path where that explodes is treated as overlapping.
  size_t budget = 64 * edges.size() + 100000;
  for (size_t k = 1; k < ys.size(); k++) {
    const double a = ys[k - 1], b = ys[k], mid = (a + b) * 0.5;
    size_t kept = 0;
    for (size_t i = 0; i < active.size(); i++) {
      if (edges[active[i]].hi > mid) {
        active[kept++] = active[i];
      }
    }
    active.resize(kept);
    while (next < edges.size() && edges[next].lo < mid) {
      if (edges[next].hi > mid) {
        active.push_back(static_cast<uint32_t>(next));
      }
      next++;
    }
    if (active.size() > budget) return false;
    budget -= active.size();
    // Left to right at the middle of the band. The list is nearly sorted from the band above.
    xm.resize(active.size());
    for (size_t i = 0; i < active.size(); i++) {
      const Edge& e = edges[active[i]];
      const double x = e.x0 + (mid - e.y0) * e.slope;
      const uint32_t id = active[i];
      size_t j = i;
      while (j > 0 && xm[j - 1] > x) {
        xm[j] = xm[j - 1];
        active[j] = active[j - 1];
        j--;
        if (budget-- == 0) return false;
      }
      xm[j] = x;
      active[j] = id;
    }
    double prev_a = -1e300, prev_b = -1e300;
    int winding = 0;
    for (uint32_t id : active) {
      const Edge& e = edges[id];
      const double xa = e.x0 + (a - e.y0) * e.slope, xb = e.x0 + (b - e.y0) * e.slope;
      if (xa < prev_a || xb < prev_b) return false; // two edges cross inside the band
      prev_a = xa;
      prev_b = xb;
      winding += e.delta;
      lowest = std::min(lowest, winding);
      highest = std::max(highest, winding);
    }
    if (lowest < -1 || highest > 1 || (lowest < 0 && highest > 0)) return false;
  }
  return true;
}

/// Quick, conservative test for resolveFill: true only if the winding number inside the tile
/// is certainly one consistently oriented layer (everywhere 0 or +1, or everywhere 0 or -1),
/// which is the case for almost every tile of a non-overlapping shape. Such a tile needs no
/// rewriting, and proving it this way costs a fraction of the general sweep: the tile is cut
/// into rows at the end points of its pieces only; within a row no piece starts or ends, so
/// if the pieces crossing it are in the same left-to-right order at its top and at its bottom
/// they do not intersect inside it, and the winding numbers between them can be read off once.
/// Anything else (a crossing, too many pieces) answers false and takes the general path.
static auto singleLayer(const Segment* segs, uint32_t n, int backdrop) -> bool {
  constexpr uint32_t MAX_EDGES = 48;
  if (n > MAX_EDGES) return false;
  struct Edge {
    float x0, y0, slope, lo, hi;
    int delta;
  };
  Edge edges[MAX_EDGES];
  float ys[MAX_EDGES * 2 + 2];
  float flag_y[MAX_EDGES * 2];
  int flag_d[MAX_EDGES * 2];
  uint32_t edge_count = 0, y_count = 0, flag_count = 0;
  ys[y_count++] = 0.0f;
  ys[y_count++] = TILE_F;
  for (uint32_t i = 0; i < n; i++) {
    const Segment& sg = segs[i];
    const bool m0 = sg.y0 >= 24.0f, m1 = sg.y1 >= 24.0f;
    const float y0 = m0 ? sg.y0 - EDGE_FLAG : sg.y0, y1 = m1 ? sg.y1 - EDGE_FLAG : sg.y1;
    // Left-edge crossings change the winding number of everything below them.
    if (m1) {
      flag_y[flag_count] = y1;
      flag_d[flag_count++] = 1;
    }
    if (m0) {
      flag_y[flag_count] = y0;
      flag_d[flag_count++] = -1;
    }
    // Consecutive pieces of a contour share an end point: most heights come in pairs.
    if (ys[y_count - 1] != y0) {
      ys[y_count++] = y0;
    }
    if (y0 == y1) continue;
    ys[y_count++] = y1;
    edges[edge_count++] = {sg.x0, y0, sg.slope, std::min(y0, y1), std::max(y0, y1), y1 > y0 ? 1 : -1};
  }
  std::sort(ys, ys + y_count);
  // Pieces in the order in which the sweep reaches them.
  uint8_t order[MAX_EDGES];
  for (uint32_t i = 0; i < edge_count; i++) {
    order[i] = static_cast<uint8_t>(i);
  }
  std::sort(order, order + edge_count, [&](uint8_t a, uint8_t b) { return edges[a].lo < edges[b].lo; });

  uint8_t active[MAX_EDGES];
  float xm[MAX_EDGES];
  uint32_t active_count = 0, next = 0;
  int lowest = 0, highest = 0;
  for (uint32_t k = 1; k < y_count; k++) {
    const float a = ys[k - 1], b = ys[k];
    if (!(b > a)) continue;
    const float mid = (a + b) * 0.5f;
    // Pieces that end at or above this row leave, pieces that start above its middle enter.
    uint32_t kept = 0;
    for (uint32_t i = 0; i < active_count; i++) {
      if (edges[active[i]].hi > mid) {
        active[kept++] = active[i];
      }
    }
    active_count = kept;
    while (next < edge_count && edges[order[next]].lo < mid) {
      if (edges[order[next]].hi > mid) {
        active[active_count++] = order[next];
      }
      next++;
    }
    int winding = backdrop;
    for (uint32_t i = 0; i < flag_count; i++) {
      if (mid >= flag_y[i]) {
        winding += flag_d[i];
      }
    }
    lowest = std::min(lowest, winding);
    highest = std::max(highest, winding);
    if (active_count == 0) continue;
    // Left to right at the middle of the row (an insertion sort: a row has few pieces).
    for (uint32_t i = 0; i < active_count; i++) {
      const Edge& e = edges[active[i]];
      const float x = e.x0 + (mid - e.y0) * e.slope;
      const uint8_t id = active[i];
      uint32_t j = i;
      while (j > 0 && xm[j - 1] > x) {
        xm[j] = xm[j - 1];
        active[j] = active[j - 1];
        j--;
      }
      xm[j] = x;
      active[j] = id;
    }
    float prev_a = -1e30f, prev_b = -1e30f;
    for (uint32_t i = 0; i < active_count; i++) {
      const Edge& e = edges[active[i]];
      const float xa = e.x0 + (a - e.y0) * e.slope, xb = e.x0 + (b - e.y0) * e.slope;
      // Out of order at either end: two pieces cross inside the row.
      if (xa < prev_a || xb < prev_b) return false;
      prev_a = xa;
      prev_b = xb;
      winding += e.delta;
      lowest = std::min(lowest, winding);
      highest = std::max(highest, winding);
    }
    if (lowest < -1 || highest > 1 || (lowest < 0 && highest > 0)) return false;
  }
  return (lowest >= 0 && highest <= 1) || (lowest >= -1 && highest <= 0);
}

// Resolve the fill predicate before area integration. Split a tile at edge endpoints
// and intersections; between events the ordering of linear edges is constant.
// Rewrite only tiles whose winding is not already a single consistently oriented layer.
void Builder::resolveFill(Mesh& mesh) {
  RG_TRACE_SCOPE("regfx::Builder::resolveFill");
  if (skip_resolve_) return;
  auto& edges = fill_edges_;
  auto& cuts = fill_cuts_;
  auto& hits = fill_hits_;
  auto& repaired = fill_repaired_;
  auto& result = fill_result_;
  result.clear();
  result.reserve(mesh.segments.size());
  for (Tile& tile : mesh.tiles) {
    if (!tile.seg_count) continue;
    if (tile.seg_count == 1) {
      const Segment& s = mesh.segments[tile.seg_offset];
      const int m0 = s.y0 >= 24, m1 = s.y1 >= 24;
      const float y0 = s.y0 - EDGE_FLAG * m0, y1 = s.y1 - EDGE_FLAG * m1;
      const int delta = y1 > y0 ? 1 : -1;
      const int mid = tile.backdrop + (delta < 0 ? m1 : -m0);
      const int end = tile.backdrop + m1 - m0;
      const int lo = std::min({int(tile.backdrop), mid, mid + delta, end});
      const int hi = std::max({int(tile.backdrop), mid, mid + delta, end});
      if ((lo >= 0 && hi <= 1) || (lo >= -1 && hi <= 0)) {
        const uint32_t offset = static_cast<uint32_t>(result.size());
        result.push_back(s); tile.seg_offset = offset;
        continue;
      }
    }
    if (singleLayer(&mesh.segments[tile.seg_offset], tile.seg_count, tile.backdrop)) {
      const uint32_t offset = static_cast<uint32_t>(result.size());
      result.insert(result.end(), mesh.segments.begin() + tile.seg_offset, mesh.segments.begin() + tile.seg_offset + tile.seg_count);
      tile.seg_offset = offset;
      continue;
    }
    edges.clear(); cuts = {0.0, double(TILE)}; repaired.clear();
    for (uint32_t i = 0; i < tile.seg_count; ++i) {
      const Segment& s = mesh.segments[tile.seg_offset + i];
      const int m0 = s.y0 >= 24, m1 = s.y1 >= 24;
      const double y0 = s.y0 - EDGE_FLAG * m0, y1 = s.y1 - EDGE_FLAG * m1;
      edges.push_back({s.x0, y0, y1, s.slope, y1 > y0 ? 1 : -1, m0, m1});
      cuts.push_back(y0); cuts.push_back(y1);
    }
    // Most pieces occupy disjoint y intervals. Sort by their lower endpoint so
    // intersection candidates stop as soon as the intervals no longer overlap.
    std::sort(edges.begin(), edges.end(), [](const FillEdge& a, const FillEdge& b) {
      return std::min(a.y0, a.y1) < std::min(b.y0, b.y1);
    });
    for (size_t i = 0; i < edges.size(); ++i) {
      const auto& a = edges[i];
      const double ahi = std::max(a.y0, a.y1);
      for (size_t j = i + 1; j < edges.size(); ++j) {
        const auto& b = edges[j];
        const double lo = std::min(b.y0, b.y1);
        if (lo >= ahi) break;
        const double hi = std::min(ahi, std::max(b.y0, b.y1));
        const double ds = a.slope - b.slope;
        if (ds == 0) continue;
        const double d0 = a.x + (lo - a.y0) * a.slope - b.x - (lo - b.y0) * b.slope;
        const double d1 = d0 + (hi - lo) * ds;
        if ((d0 < 0 && d1 > 0) || (d0 > 0 && d1 < 0)) {
          cuts.push_back(lo - d0 / ds);
        }
      }
    }
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    fill_last_.assign(edges.size() + 1, SIZE_MAX);
    auto append = [&](size_t edge, Segment segment) {
      size_t& last = fill_last_[edge];
      if (last != SIZE_MAX) {
        Segment& prev = repaired[last];
        if (prev.y1 > prev.y0 && segment.y1 > segment.y0 && prev.y1 == segment.y0) {
          prev.y1 = segment.y1;
          return;
        }
        if (prev.y1 < prev.y0 && segment.y1 < segment.y0 && prev.y0 == segment.y1) {
          prev.x0 = segment.x0;
          prev.y0 = segment.y0;
          return;
        }
      }
      last = repaired.size();
      repaired.push_back(segment);
    };
    bool positive = false, negative = false, multiple = false;
    auto filled = [&](int w) { return mesh.even_odd ? (w % 2 != 0) : w != 0; };
    auto observe = [&](int w, double width) {
      if (width <= 1e-10) return;
      positive |= w > 0; negative |= w < 0; multiple |= std::abs(w) > 1;
    };
    for (int pass = 0; pass < 2; ++pass) {
      if (pass == 1 && !(multiple || (positive && negative))) break;
      for (size_t k = 1; k < cuts.size(); ++k) {
        const double a = cuts[k - 1], b = cuts[k], mid = (a + b) * 0.5;
        if (!(b > a)) continue;
        int winding = tile.backdrop;
        hits.clear();
        for (size_t i = 0; i < edges.size(); ++i) {
          const auto& e = edges[i];
          winding += e.m1 * int(mid >= e.y1) - e.m0 * int(mid >= e.y0);
          if (mid > std::min(e.y0, e.y1) && mid < std::max(e.y0, e.y1)) {
            hits.push_back({e.x + (mid - e.y0) * e.slope, i});
          }
        }
        std::sort(hits.begin(), hits.end(), [](const FillHit& a, const FillHit& b) { return a.x < b.x; });
        if (pass == 1 && filled(winding)) {
          append(edges.size(), {0, float(a), float(b), 0});
        }
        double prev = 0;
        for (size_t h = 0; h < hits.size();) {
          observe(winding, hits[h].x - prev);
          const bool before = filled(winding);
          const auto& e = edges[hits[h].edge];
          const double x = hits[h].x;
          do { winding += edges[hits[h++].edge].delta; } while (h < hits.size() && std::abs(hits[h].x - x) < 1e-10);
          const bool after = filled(winding);
          if (pass == 1 && before != after) {
            const double y0 = after ? a : b, y1 = after ? b : a;
            append(size_t(&e - edges.data()), {float(e.x + (y0 - e.y0) * e.slope), float(y0), float(y1), float(e.slope)});
          }
          prev = x;
        }
        observe(winding, TILE - prev);
        if (pass == 0 && (multiple || (positive && negative))) break;
      }
    }
    const uint32_t offset = static_cast<uint32_t>(result.size());
    if (multiple || (positive && negative)) {
      result.insert(result.end(), repaired.begin(), repaired.end());
      tile.backdrop = 0;
      tile.seg_count = static_cast<uint32_t>(repaired.size());
      // Empty coverage cannot use seg_count == 0 (that encoding denotes a solid run).
      if (!tile.seg_count) { tile.seg_count = 1; result.push_back({0, 0, 0, 0}); }
    } else {
      result.insert(result.end(), mesh.segments.begin() + tile.seg_offset, mesh.segments.begin() + tile.seg_offset + tile.seg_count);
    }
    tile.seg_offset = offset;
  }
  mesh.segments.swap(result);
}

void Builder::finish(bool even_odd, Mesh& out) {
  RG_TRACE_SCOPE("regfx::Builder::finish");
  const size_t tile_count = static_cast<size_t>(w_) * h_;
  // Counting sort of the pieces by tile; counts_ becomes the running write position.
  uint32_t total = 0;
  for (size_t i = 0; i < tile_count; i++) {
    const uint32_t n = counts_[i];
    counts_[i] = total;
    total += n;
  }
  out.segments.resize(total);
  for (const Piece& p : pieces_) {
    out.segments[counts_[p.tile]++] = p.seg;
  }
  // counts_[i] is now the end of tile i.

  out.tiles.clear();
  uint32_t seg_begin = 0;
  for (int r = 0; r < h_; r++) {
    const int32_t* bd_row = backdrop_.data() + static_cast<size_t>(r) * (w_ + 1);
    const uint32_t* end_row = counts_.data() + static_cast<size_t>(r) * w_;
    int32_t bd = 0;
    int run_start = -1;
    auto flush = [&](int c) {
      if (run_start < 0) return;
      out.tiles.push_back({static_cast<int16_t>(run_start * TILE), static_cast<int16_t>(r * TILE),
                           static_cast<uint16_t>((c - run_start) * TILE), 1, 0, 0});
      run_start = -1;
    };
    for (int c = 0; c < w_; c++) {
      bd += bd_row[c];
      const uint32_t seg_end = end_row[c];
      if (seg_end != seg_begin) {
        flush(c);
        // Shrink the quad to the pixels something passes through. Outside of that box the
        // winding number is constant on each side: the corner value of this tile above and to
        // the left, the corner value of the next tile to the right, corner + left-edge
        // crossings below. A side can only be cut where that value is zero.
        const TileBox& box = boxes_[static_cast<size_t>(r) * w_ + c];
        const int ql = bd != 0 ? 0 : std::min<int>(box.l, TILE - 1);
        const int qt = bd != 0 ? 0 : std::min<int>(box.t, TILE - 1);
        const int qr = (bd + bd_row[c + 1]) != 0 ? TILE : std::clamp<int>(box.r, ql + 1, TILE);
        const int qb = (bd + box.crossings) != 0 ? TILE : std::clamp<int>(box.b, qt + 1, TILE);
        out.tiles.push_back({static_cast<int16_t>(c * TILE + ql), static_cast<int16_t>(r * TILE + qt),
                             static_cast<uint16_t>((qr - ql) | ((qb - qt) << 8)),
                             static_cast<int16_t>(std::clamp(bd, -32768, 32767)), seg_begin, seg_end - seg_begin});
        seg_begin = seg_end;
      } else if (even_odd ? (bd & 1) != 0 : bd != 0) {
        if (run_start < 0) {
          run_start = c;
        }
      } else {
        flush(c);
      }
    }
    flush(w_);
  }
  out.grid_w = w_;
  out.grid_h = h_;
  out.even_odd = even_odd;
  resolveFill(out);
}

/// Sets up the tile grid for geometry within the given device bounds. Returns false if there
/// is nothing to tile; `l` / `t` are the device position of the grid origin.
auto Builder::openGrid(float x0, float y0, float x1, float y1, const BuildParams& params, int32_t& l, int32_t& t) -> bool {
  // Also rejects NaN.
  if (!(x1 - x0 >= 0.0f) || !(y1 - y0 >= 0.0f) || !(std::abs(x0) < 1e7f) || !(std::abs(x1) < 1e7f) ||
      !(std::abs(y0) < 1e7f) || !(std::abs(y1) < 1e7f)) {
    return false;
  }
  l = static_cast<int32_t>(std::floor(x0));
  t = static_cast<int32_t>(std::floor(y0));
  int32_t r = static_cast<int32_t>(std::floor(x1)) + 1, b = static_cast<int32_t>(std::floor(y1)) + 1;
  clip_ = false;
  if (params.has_clip) {
    if (l < params.clip_l || t < params.clip_t || r > params.clip_r || b > params.clip_b) {
      clip_ = true;
    }
    l = std::max(l, params.clip_l);
    t = std::max(t, params.clip_t);
    r = std::min(r, params.clip_r);
    b = std::min(b, params.clip_b);
  }
  if (r <= l || b <= t) return false;
  const int w = (r - l + TILE - 1) >> TILE_SHIFT;
  const int h = (b - t + TILE - 1) >> TILE_SHIFT;
  // Tile coordinates are 16-bit; a larger grid has to be clipped by the caller.
  if (static_cast<int64_t>(w) * h > MAX_GRID_TILES || w * TILE > 32000 || h * TILE > 32000) return false;
  begin(w, h);
  return true;
}

auto Builder::buildFromLines(std::span<const float> lines, const BuildParams& params, Mesh& out) -> bool {
  RG_TRACE_SCOPE("regfx::Builder::buildFromLines");
  out.segments.clear();
  out.tiles.clear();
  out.grid_w = out.grid_h = 0;
  const size_t line_count = lines.size() / 4;
  if (line_count == 0) return false;

  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  bool finite = true;
  for (size_t i = 0; i < line_count * 4; i += 2) {
    x0 = std::min(x0, lines[i]);
    x1 = std::max(x1, lines[i]);
    y0 = std::min(y0, lines[i + 1]);
    y1 = std::max(y1, lines[i + 1]);
    finite &= std::isfinite(lines[i]) && std::isfinite(lines[i + 1]);
  }
  // (min / max pass a NaN by: the tiler would index with it.)
  if (!finite) return false;
  int32_t l = 0, t = 0;
  if (!openGrid(x0, y0, x1, y1, params, l, t)) return false;
  const float ox = static_cast<float>(l), oy = static_cast<float>(t);
  for (size_t i = 0; i < line_count; i++) {
    const float* p = lines.data() + i * 4;
    line(p[0] - ox, p[1] - oy, p[2] - ox, p[3] - oy);
  }
  finish(params.fill_rule == FillRule::EvenOdd, out);
  out.origin_x = l;
  out.origin_y = t;
  return !out.tiles.empty();
}

/// Fill of a path: its points are mapped to device space once (which also gives the bounds:
/// a curve stays inside its control points), then its lines go straight into the tiles.
auto Builder::buildFill(const Path& path, const BuildParams& params, Mesh& out) -> bool {
  RG_TRACE_SCOPE("regfx::Builder::buildFill");
  const auto points = path.points();
  const size_t n = points.size();
  if (n == 0) return false;
  // A point that is not a number has no tile: min / max below pass it by, and the tiler would
  // index with it. Such a path draws nothing.
  for (size_t i = 0; i < n; i++) {
    if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y)) return false;
  }
  // Overlap resolution is only needed by paths that overlap themselves: decided once per path.
  const PathData* data = path.getData();
  uint8_t layers = data->fill_layers.load(std::memory_order_acquire);
  if (layers == 0) {
    layers = classifyFill(path) ? 1 : 2;
    data->fill_layers.store(layers, std::memory_order_release);
  }
  skip_resolve_ = layers == 1;
  struct Reset {
    bool& flag;
    ~Reset() { flag = false; }
  } reset {skip_resolve_};
  const Matrix2D& m = params.matrix;
  dev_points_.resize(n);
  Point* dev = dev_points_.data();
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  bool finite = true;
  for (size_t i = 0; i < n; i++) {
    const float x = m.a * points[i].x + m.c * points[i].y + m.tx;
    const float y = m.b * points[i].x + m.d * points[i].y + m.ty;
    dev[i] = {x, y};
    x0 = std::min(x0, x);
    x1 = std::max(x1, x);
    y0 = std::min(y0, y);
    y1 = std::max(y1, y);
    finite &= std::isfinite(x) && std::isfinite(y);
  }
  // (Finite points through a finite matrix can still be inf - inf.)
  if (!finite) return false;

  // Most paths of a detailed scene (map features, glyphs, icons) fit into one tile. Then
  // there is nothing to walk or sort: every line is one segment of that tile, the winding
  // number around it is zero and the tile's quad is the bounding box.
  if (!params.has_clip && x1 - x0 >= 0.0f && y1 - y0 >= 0.0f && std::abs(x0) < 1e7f && std::abs(x1) < 1e7f &&
      std::abs(y0) < 1e7f && std::abs(y1) < 1e7f) {
    const float ox = std::floor(x0), oy = std::floor(y0);
    if (std::floor(x1) - ox < TILE_F && std::floor(y1) - oy < TILE_F) {
      Point start {}, prev {};
      const auto segment = [&](Point a, Point b) {
        if (std::abs(b.y - a.y) < FLAT_EPS) return;
        out.segments.push_back({a.x - ox, a.y - oy, b.y - oy, (b.x - a.x) / (b.y - a.y)});
      };
      walkPath(
          path, nullptr, params.tolerance,
          [&](Point p) { start = prev = p; },
          [&](Point p, bool) {
            segment(prev, p);
            prev = p;
          },
          [&](bool, bool) {
            if (prev.x != start.x || prev.y != start.y) {
              segment(prev, start);
            }
          },
          nullptr, dev);
      out.grid_w = out.grid_h = 1;
      out.even_odd = params.fill_rule == FillRule::EvenOdd;
      out.origin_x = static_cast<int32_t>(ox);
      out.origin_y = static_cast<int32_t>(oy);
      if (out.segments.empty()) return false;
      constexpr float slack = 1e-3f;
      const int ql = static_cast<int>(std::max(x0 - ox - slack, 0.0f));
      const int qt = static_cast<int>(std::max(y0 - oy - slack, 0.0f));
      const int qr = std::clamp(static_cast<int>(x1 - ox + slack) + 1, ql + 1, TILE);
      const int qb = std::clamp(static_cast<int>(y1 - oy + slack) + 1, qt + 1, TILE);
      out.tiles.push_back({static_cast<int16_t>(ql), static_cast<int16_t>(qt), static_cast<uint16_t>((qr - ql) | ((qb - qt) << 8)), 0, 0,
                           static_cast<uint32_t>(out.segments.size())});
      resolveFill(out);
      return true;
    }
  }

  int32_t l = 0, t = 0;
  out.grid_w = out.grid_h = 0;
  if (!openGrid(x0, y0, x1, y1, params, l, t)) return false;
  const float ox = static_cast<float>(l), oy = static_cast<float>(t);
  Point start {}, prev {};
  walkPath(
      path, nullptr, params.tolerance,
      [&](Point p) { start = prev = p; },
      [&](Point p, bool) {
        line(prev.x - ox, prev.y - oy, p.x - ox, p.y - oy);
        prev = p;
      },
      [&](bool, bool) {
        // Fills treat every contour as closed.
        if (prev.x != start.x || prev.y != start.y) {
          line(prev.x - ox, prev.y - oy, start.x - ox, start.y - oy);
        }
      },
      nullptr, dev);
  finish(params.fill_rule == FillRule::EvenOdd, out);
  out.origin_x = l;
  out.origin_y = t;
  return !out.tiles.empty();
}

auto packPieces(const Segment* segs, uint32_t count, uint32_t* out) -> uint32_t {
  const auto coord = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, TILE_F) * POINT_SCALE + 0.5f); };
  uint32_t n = 0;
  for (uint32_t i = 0; i < count; i++) {
    const Segment& s = segs[i];
    const bool m0 = s.y0 >= 24.0f, m1 = s.y1 >= 24.0f;
    const float y0 = m0 ? s.y0 - EDGE_FLAG : s.y0, y1 = m1 ? s.y1 - EDGE_FLAG : s.y1;
    const uint32_t sx = coord(s.x0), sy = (coord(y0) << 16) | (m0 ? POINT_EDGE : 0u);
    const uint32_t ex = coord(s.x0 + (y1 - y0) * s.slope), ey = (coord(y1) << 16) | (m1 ? POINT_EDGE : 0u);
    // Continues the chain when it starts where the last piece ended (x of that end was
    // recomputed from the slope: allow it one step).
    bool joined = false;
    if (n != 0) {
      const uint32_t last = out[n - 1];
      const uint32_t lx = last & POINT_COORD_MASK;
      joined = (last & 0xFFFF0000u) == sy && (lx > sx ? lx - sx : sx - lx) <= 1u;
    }
    if (!joined) {
      out[n++] = sx | sy | POINT_MOVE;
    }
    out[n++] = ex | ey;
  }
  if (n & 1) {
    out[n++] = POINT_MOVE;
  }
  return n / 2;
}

auto Builder::bytes() const -> size_t {
  const auto cap = [](const auto& v) { return v.capacity() * sizeof(v[0]); };
  return cap(fill_edges_) + cap(fill_cuts_) + cap(fill_hits_) + cap(fill_last_) + cap(fill_repaired_) + cap(fill_result_) +
         cap(backdrop_) + cap(counts_) + cap(boxes_) + cap(pieces_) + cap(lines_) + cap(dev_points_) + cap(scratch_points_) +
         cap(scratch_flags_) + cap(scratch_tin_) + cap(scratch_tout_) + cap(scratch_fwd_) + cap(scratch_bwd_);
}

auto Builder::build(const Path& path, const BuildParams& params, Mesh& out) -> bool {
  RG_TRACE_SCOPE("regfx::Builder::build");
  out.segments.clear();
  out.tiles.clear();
  if (path.isEmpty()) return false;
  if (!params.stroke) return buildFill(path, params, out);
  lines_.clear();
  const Matrix2D& m = params.matrix;

  const float scale = maxScale(m);
  if (!(scale > 0.0f) || !std::isfinite(scale)) return false;
  const float tol = params.tolerance / scale;
  Stroker st;
  // Zero width is a hairline: one device pixel.
  st.hw = params.stroke->width > 0.0f ? params.stroke->width * 0.5f : 0.5f / scale;
  st.arc_step = 2.0f * std::acos(std::clamp(1.0f - tol / st.hw, 0.0f, 1.0f));
  st.arc_step = std::clamp(st.arc_step, 0.02f, 1.5707964f);
  st.cos_arc_step = std::cos(st.arc_step);
  st.cap = params.stroke->cap;
  st.join = params.stroke->join;
  st.miter_limit = std::max(params.stroke->miter_limit, 1.0f);
  st.matrix = &m;
  st.lines = &lines_;
  st.fwd = &scratch_fwd_;
  st.bwd = &scratch_bwd_;

  // Dash pattern: an odd count repeats with dashes and gaps swapped.
  float pattern[Dash::MAX_INTERVALS * 2];
  Dasher dasher;
  bool dashed = false;
  {
    const Dash& dash = params.stroke->dash;
    const int n = std::min<int>(dash.count, Dash::MAX_INTERVALS);
    float total = 0.0f;
    bool valid = n > 0;
    for (int i = 0; i < n; i++) {
      valid = valid && dash.intervals[i] >= 0.0f && std::isfinite(dash.intervals[i]);
      pattern[i] = pattern[i + n] = dash.intervals[i];
      total += dash.intervals[i];
    }
    const int count = (n & 1) ? n * 2 : n;
    if (n & 1) {
      total *= 2.0f;
    }
    // Dashes far below a pixel would only cost segments; draw such a stroke solid.
    if (valid && total > 0.0f && total * scale > 0.05f && std::isfinite(dash.phase)) {
      dashed = true;
      dasher.pattern = pattern;
      dasher.count = count;
      dasher.total = total;
      dasher.phase = dash.phase;
    }
  }

  std::vector<Point>& pts = scratch_points_;
  std::vector<uint8_t>& flags = scratch_flags_;
  std::vector<Point>& tin = scratch_tin_;
  std::vector<Point>& tout = scratch_tout_;
  SegmentInfo info;
  int seen_segment = 0;
  auto push = [&](Point p, bool smooth) {
    // The first point of a new line / curve: the vertex before it is where that one leaves.
    if (info.id != seen_segment) {
      seen_segment = info.id;
      if (!pts.empty()) {
        tout.back() = info.start_tangent;
      }
    }
    // Zero-length segments have no direction: drop them.
    if (!pts.empty() && pts.back().x == p.x && pts.back().y == p.y) {
      if (!smooth) {
        flags.back() = 0;
      }
      return;
    }
    pts.push_back(p);
    flags.push_back(smooth ? 1 : 0);
    tin.push_back(smooth ? Point {} : info.end_tangent);
    tout.push_back(Point {});
  };
  walkPath(
      path, nullptr, tol,
      [&](Point p) {
        pts.clear();
        flags.clear();
        tin.clear();
        tout.clear();
        info.start_tangent = info.end_tangent = Point {};
        seen_segment = info.id;
        push(p, false);
      },
      push,
      [&](bool closed, bool drawn) {
        if (!drawn) return;
        if (closed && pts.size() > 1 && pts.back().x == pts.front().x && pts.back().y == pts.front().y) {
          // The contour returns to its start: that is where the last segment arrives.
          tin.front() = tin.back();
          pts.pop_back();
          flags.pop_back();
          tin.pop_back();
          tout.pop_back();
        } else if (closed) {
          // Closed by an implicit line.
          tin.front() = Point {};
          tout.back() = Point {};
        }
        const bool is_closed = closed && pts.size() > 2;
        if (dashed) {
          dasher.run(pts.data(), flags.data(), pts.size(), is_closed,
                     [&](const Point* p, const uint8_t* f, size_t n, bool c) { st.contour(p, f, n, c); });
        } else {
          st.contour(pts.data(), flags.data(), pts.size(), is_closed, tin.data(), tout.data());
        }
      },
      &info);
  BuildParams stroke_params = params;
  stroke_params.fill_rule = FillRule::NonZero;
  return buildFromLines(lines_, stroke_params, out);
}

} // namespace regfx::pathr
