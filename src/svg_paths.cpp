#include "svg_paths.hpp"

#include <lunasvg.h>
#include <algorithm>
#include <cmath>

namespace regfx {

namespace {

auto toMatrix(const lunasvg::Matrix& m) -> Matrix2D {
  return {m.a, m.b, m.c, m.d, m.e, m.f};
}

auto toPath(const lunasvg::Recorder::PathData& data, lunasvg::Recorder::FillRule rule) -> Path {
  using Command = lunasvg::Recorder::PathCommand;
  Path path;
  const float* p = data.points;
  const float* end = data.points + data.pointCount;
  for (size_t i = 0; i < data.commandCount; ++i) {
    switch (data.commands[i]) {
    case Command::MoveTo:
      if (p + 2 > end) return path;
      path.moveTo(p[0], p[1]);
      p += 2;
      break;
    case Command::LineTo:
      if (p + 2 > end) return path;
      path.lineTo(p[0], p[1]);
      p += 2;
      break;
    case Command::CubicTo:
      if (p + 6 > end) return path;
      path.cubicTo(p[0], p[1], p[2], p[3], p[4], p[5]);
      p += 6;
      break;
    case Command::Close:
      path.close();
      break;
    }
  }
  path.setFillRule(rule == lunasvg::Recorder::FillRule::EvenOdd ? FillRule::EvenOdd : FillRule::NonZero);
  return path;
}

auto toBlend(lunasvg::Recorder::BlendMode mode) -> BlendMode {
  switch (mode) {
  case lunasvg::Recorder::BlendMode::Src:
    return BlendMode::Src;
  case lunasvg::Recorder::BlendMode::DstIn:
    return BlendMode::DstIn;
  case lunasvg::Recorder::BlendMode::DstOut:
    return BlendMode::DstOut;
  default:
    return BlendMode::SrcOver;
  }
}

/// Rotation and uniform scale (or a reflection of one): circles stay circles.
auto isSimilarity(const Matrix2D& m) -> bool {
  const float scale = std::max({std::fabs(m.a), std::fabs(m.b), std::fabs(m.c), std::fabs(m.d)});
  const float tolerance = 1e-4f * std::max(scale, 1e-6f);
  const bool rotation = std::fabs(m.a - m.d) <= tolerance && std::fabs(m.b + m.c) <= tolerance;
  const bool reflection = std::fabs(m.a + m.d) <= tolerance && std::fabs(m.b - m.c) <= tolerance;
  return rotation || reflection;
}

} // namespace

class SvgPathsRecorder final : public lunasvg::Recorder {
public:
  SvgPaths& out;
  bool supported = true;

  explicit SvgPathsRecorder(SvgPaths& out_in) : out(out_in) {}

  auto createLayer(int x, int y, int width, int height) -> int override {
    SvgPaths::Layer layer;
    layer.bounds = Rect::MakeXYWH(static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height));
    out.layers.push_back(std::move(layer));
    return static_cast<int>(out.layers.size() - 1);
  }

  auto layerOps(int layer) -> std::vector<SvgPaths::Op>* {
    if (layer < 0 || static_cast<size_t>(layer) >= out.layers.size()) {
      supported = false;
      return nullptr;
    }
    return &out.layers[static_cast<size_t>(layer)].ops;
  }

  /// Sets the colour source of `op` from `paint`; `op.matrix` (path to document space) and
  /// `op.path` may change for a gradient that is not a circle in path space. False if the
  /// paint has no form here, or when nothing would be drawn.
  auto setPaint(SvgPaths::Op& op, const Paint& paint, bool stroke) -> bool {
    if (paint.type == PaintType::Color) {
      if (paint.a <= 0.0f) return false;
      op.paint.color = ColorF(paint.r, paint.g, paint.b, paint.a);
      return true;
    }
    if (paint.spread != Spread::Pad) {
      supported = false;
      return false;
    }
    if (paint.stopCount == 0) return false;
    op.gradient = true;
    op.paint.color = ColorF(1.0f, 1.0f, 1.0f, 1.0f);
    // lunasvg (plutovg) blends neighbouring stops premultiplied; the ramp of the canvas blends
    // them straight. Between stops of different alpha, stops in between follow the
    // premultiplied blend (in straight colour it is not a line), close enough to be the same.
    constexpr int STEPS = 8;
    float last = 0.0f;
    Color previous;
    for (size_t i = 0; i < paint.stopCount; ++i) {
      const GradientStop& stop = paint.stops[i];
      const float offset = std::clamp(std::max(stop.offset, last), 0.0f, 1.0f);
      const Color color = ColorF(stop.r, stop.g, stop.b, stop.a);
      if (i > 0 && previous.a != color.a && offset > last) {
        for (int step = 1; step < STEPS; ++step) {
          const float t = static_cast<float>(step) / STEPS;
          const float a = previous.a + (color.a - previous.a) * t;
          const auto channel = [&](float from, float to) {
            return a > 0.0f ? (from * previous.a * (1.0f - t) + to * color.a * t) / a : 0.0f;
          };
          op.stop_offsets.push_back(last + (offset - last) * t);
          op.stop_colors.push_back(ColorF(channel(previous.r, color.r), channel(previous.g, color.g), channel(previous.b, color.b), a));
        }
      }
      op.stop_offsets.push_back(offset);
      op.stop_colors.push_back(color);
      last = offset;
      previous = color;
    }

    // Gradient space to path space.
    const Matrix2D g = toMatrix(paint.matrix);
    Matrix2D inverse = g;
    if (!inverse.invert()) return false;
    Gradient gradient;
    if (paint.type == PaintType::LinearGradient) {
      gradient.radial = false;
      // A linear gradient stays linear through any affine map: t(p) = dot(p, k) + c0 in path
      // space, with p's gradient-space point inverse(p).
      const Point s {paint.x1, paint.y1};
      const Point d {paint.x2 - paint.x1, paint.y2 - paint.y1};
      const float dd = d.x * d.x + d.y * d.y;
      if (dd <= 0.0f) return false;
      const Point k {(inverse.a * d.x + inverse.b * d.y) / dd, (inverse.c * d.x + inverse.d * d.y) / dd};
      const float kk = k.x * k.x + k.y * k.y;
      if (kk <= 0.0f) return false;
      const float c0 = ((inverse.tx - s.x) * d.x + (inverse.ty - s.y) * d.y) / dd;
      const Point start {-c0 * k.x / kk, -c0 * k.y / kk};
      gradient.start = start;
      gradient.end = {start.x + k.x / kk, start.y + k.y / kk};
    } else {
      gradient.radial = true;
      const float focal = std::hypot(paint.x2 - paint.x1, paint.y2 - paint.y1);
      if (focal > 1e-4f * std::max(paint.radius, 1.0f)) {
        supported = false;
        return false;
      }
      if (isSimilarity(g)) {
        const Point centre = g.mapPoint({paint.x1, paint.y1});
        const float radius = paint.radius * std::sqrt(std::fabs(g.a * g.d - g.b * g.c));
        gradient.start = centre;
        gradient.end = {centre.x + radius, centre.y};
      } else if (!stroke) {
        // An ellipse in path space: the fill is drawn in gradient space, where it is a circle.
        op.matrix = op.matrix * g;
        op.path.transform(inverse);
        gradient.start = {paint.x1, paint.y1};
        gradient.end = {paint.x1 + paint.radius, paint.y1};
      } else {
        // A stroke drawn in gradient space would be as distorted as the gradient.
        supported = false;
        return false;
      }
    }
    op.paint.color_source.fill = gradient;
    return true;
  }

  void fillPath(int layer, const PathData& path, FillRule fill_rule, const lunasvg::Matrix& matrix, const Paint& paint) override {
    auto* ops = layerOps(layer);
    if (!ops) return;
    SvgPaths::Op op;
    op.type = SvgPaths::OpType::Fill;
    op.path = toPath(path, fill_rule);
    op.matrix = toMatrix(matrix);
    if (op.path.isEmpty() || !setPaint(op, paint, false)) return;
    op.paint.style = PaintStyle::Fill;
    ops->push_back(std::move(op));
  }

  void strokePath(int layer, const PathData& path, const Stroke& stroke, const lunasvg::Matrix& matrix, const Paint& paint) override {
    auto* ops = layerOps(layer);
    if (!ops) return;
    if (stroke.width <= 0.0f) return;
    if (stroke.dashCount > Dash::MAX_INTERVALS) {
      supported = false;
      return;
    }
    SvgPaths::Op op;
    op.type = SvgPaths::OpType::Stroke;
    op.path = toPath(path, FillRule::NonZero);
    op.matrix = toMatrix(matrix);
    if (op.path.isEmpty() || !setPaint(op, paint, true)) return;
    op.paint.style = PaintStyle::Stroke;
    op.paint.stroke.width = stroke.width;
    op.paint.stroke.miter_limit = stroke.miterLimit;
    switch (stroke.cap) {
    case LineCap::Round:
      op.paint.stroke.cap = Cap::Round;
      break;
    case LineCap::Square:
      op.paint.stroke.cap = Cap::Square;
      break;
    default:
      op.paint.stroke.cap = Cap::Butt;
      break;
    }
    switch (stroke.join) {
    case LineJoin::Round:
      op.paint.stroke.join = Join::Round;
      break;
    case LineJoin::Bevel:
      op.paint.stroke.join = Join::Bevel;
      break;
    default:
      op.paint.stroke.join = Join::Miter;
      break;
    }
    if (stroke.dashCount > 0) {
      float total = 0.0f;
      for (size_t i = 0; i < stroke.dashCount; ++i) {
        op.paint.stroke.dash.intervals[i] = stroke.dashes[i];
        total += stroke.dashes[i];
      }
      // A pattern of nothing but gaps (or of zeros) is drawn solid, as lunasvg does.
      if (total > 0.0f) {
        op.paint.stroke.dash.count = static_cast<uint8_t>(stroke.dashCount);
        op.paint.stroke.dash.phase = stroke.dashOffset;
      }
    }
    ops->push_back(std::move(op));
  }

  void clipPath(int layer, const PathData& path, FillRule clip_rule, const lunasvg::Matrix& matrix) override {
    auto* ops = layerOps(layer);
    if (!ops) return;
    SvgPaths::Op op;
    op.type = SvgPaths::OpType::Clip;
    op.path = toPath(path, clip_rule);
    op.path.transform(toMatrix(matrix));
    ops->push_back(std::move(op));
  }

  void save(int layer) override {
    if (auto* ops = layerOps(layer)) {
      ops->push_back(SvgPaths::Op {SvgPaths::OpType::Save});
    }
  }

  void restore(int layer) override {
    if (auto* ops = layerOps(layer)) {
      ops->push_back(SvgPaths::Op {SvgPaths::OpType::Restore});
    }
  }

  void blendLayer(int layer, int source, BlendMode mode, float opacity) override {
    auto* ops = layerOps(layer);
    if (!ops) return;
    // A layer is drawn into another that was made before it: replaying from layer 0 down
    // reaches each once.
    if (source <= layer || static_cast<size_t>(source) >= out.layers.size()) {
      supported = false;
      return;
    }
    SvgPaths::Op op;
    op.type = SvgPaths::OpType::Layer;
    op.source = static_cast<uint32_t>(source);
    op.blend = toBlend(mode);
    op.opacity = opacity;
    ops->push_back(std::move(op));
  }

  void convertToLuminanceMask(int layer) override {
    if (layer > 0 && static_cast<size_t>(layer) < out.layers.size()) {
      out.layers[static_cast<size_t>(layer)].luminance = true;
    } else {
      supported = false;
    }
  }

  void unsupported(const char*) override {
    supported = false;
  }
};

auto SvgPaths::record(const lunasvg::Document& document) -> bool {
  layers.clear();
  // Layer 0: the document. record() makes it without asking createLayer.
  Layer root;
  root.bounds = Rect::MakeXYWH(0.0f, 0.0f, std::ceil(document.width()), std::ceil(document.height()));
  layers.push_back(std::move(root));
  SvgPathsRecorder recorder(*this);
  document.record(recorder);
  if (!recorder.supported) {
    layers.clear();
    return false;
  }
  return true;
}

void SvgPaths::draw(Canvas& canvas) const {
  if (layers.empty()) return;
  drawLayer(canvas, 0);
}

auto SvgPaths::drawFaded(Canvas& canvas, float alpha) const -> bool {
  if (layers.empty()) return true;
  if (!foldsIntoPaint(0)) return false;
  drawLayer(canvas, 0, alpha);
  return true;
}

auto SvgPaths::foldsIntoPaint(uint32_t index) const -> bool {
  const Layer& layer = layers[index];
  if (layer.luminance) return false;
  // Where each shape can reach, in document space: its control points' box, past its stroke and a
  // pixel of anti-aliasing. A few shapes at most (an icon), so each against the rest.
  constexpr size_t MAX_SHAPES = 8;
  Rect reach[MAX_SHAPES];
  size_t shapes = 0;
  for (const Op& op : layer.ops) {
    switch (op.type) {
    case OpType::Fill:
    case OpType::Stroke: {
      if (op.paint.blend_mode != BlendMode::SrcOver || op.paint.color_filter || op.paint.image_filter || op.paint.mask_filter) {
        return false;
      }
      if (shapes == MAX_SHAPES) return false;
      const Rect b = op.path.getBounds();
      const Point p[4] = {op.matrix.mapPoint({b.min_x, b.min_y}), op.matrix.mapPoint({b.max_x, b.min_y}),
                          op.matrix.mapPoint({b.min_x, b.max_y}), op.matrix.mapPoint({b.max_x, b.max_y})};
      Rect r {p[0].x, p[0].y, p[0].x, p[0].y};
      for (const Point& q : p) {
        r = {std::min(r.min_x, q.x), std::min(r.min_y, q.y), std::max(r.max_x, q.x), std::max(r.max_y, q.y)};
      }
      // The stroke in document units: its width scaled by the larger axis of the matrix.
      const float scale = std::max(std::hypot(op.matrix.a, op.matrix.b), std::hypot(op.matrix.c, op.matrix.d));
      const float out = (op.type == OpType::Stroke ? op.paint.stroke.width * scale * 2.0f : 0.0f) + 1.0f;
      r = {r.min_x - out, r.min_y - out, r.max_x + out, r.max_y + out};
      for (size_t i = 0; i < shapes; i++) {
        const Rect& o = reach[i];
        if (r.min_x < o.max_x && o.min_x < r.max_x && r.min_y < o.max_y && o.min_y < r.max_y) return false;
      }
      reach[shapes++] = r;
      break;
    }
    case OpType::Clip:
    case OpType::Save:
    case OpType::Restore:
      break;
    case OpType::Layer:
      return false;
    }
  }
  return shapes >= 1;
}

void SvgPaths::drawLayer(Canvas& canvas, uint32_t index, float alpha) const {
  const Layer& layer = layers[index];
  const uint32_t base = canvas.getSaveCount();
  for (const Op& op : layer.ops) {
    switch (op.type) {
    case OpType::Fill:
    case OpType::Stroke: {
      Paint paint = op.paint;
      // The stops of a faded gradient: the paint only points at them while it is drawn.
      std::vector<Color> faded_stops;
      if (op.gradient) {
        auto& gradient = std::get<Gradient>(paint.color_source.fill);
        gradient.stop_colors = op.stop_colors;
        gradient.stop_offsets = op.stop_offsets;
        if (alpha < 1.0f) {
          faded_stops = op.stop_colors;
          for (Color& color : faded_stops) color.a *= alpha;
          gradient.stop_colors = faded_stops;
        }
      }
      paint.color.a *= alpha;
      canvas.save();
      canvas.concat(op.matrix);
      canvas.drawPath(paint, op.path);
      canvas.restore();
      break;
    }
    case OpType::Clip:
      if (op.path.isEmpty()) {
        canvas.clipRect(Rect {});
      } else {
        canvas.clipPath(op.path);
      }
      break;
    case OpType::Save:
      canvas.save();
      break;
    case OpType::Restore:
      if (canvas.getSaveCount() > base) {
        canvas.restore();
      }
      break;
    case OpType::Layer: {
      const Layer& source = layers[op.source];
      // Porter-Duff modes other than src-over change what is outside the source too: the
      // layer covers all of what it is composited into, not just its own extent.
      const bool bounded = op.blend == BlendMode::SrcOver;
      // A faded group of one shape -- an icon drawn at an opacity -- is that shape faded: no
      // layer, which on the GPU is a pass of its own for every icon. Its bounds still clip it.
      if (bounded && foldsIntoPaint(op.source)) {
        canvas.save();
        canvas.clipRect(source.bounds);
        drawLayer(canvas, op.source, alpha * op.opacity);
        canvas.restore();
        break;
      }
      LayerRec rec;
      if (bounded) {
        rec.bounds = source.bounds;
      }
      rec.alpha = op.opacity;
      rec.blend_mode = op.blend;
      if (source.luminance) {
        // alpha = luminance (of the straight colour) * alpha, in two passes: the luminance,
        // then the alpha of the same content.
        LayerRec luma = rec;
        luma.color_filter = ColorFilter::Matrix(ColorMatrix::LumaToAlpha());
        canvas.saveLayer(luma);
        drawLayer(canvas, op.source);
        canvas.restore();
      }
      canvas.saveLayer(rec);
      drawLayer(canvas, op.source);
      canvas.restore();
      break;
    }
    }
  }
  if (canvas.getSaveCount() > base) {
    canvas.restore(base);
  }
}

} // namespace regfx
