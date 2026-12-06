#pragma once

#include <regfx/canvas.hpp>
#include <regfx/path.hpp>
#include <vector>

namespace lunasvg {
class Document;
}

namespace regfx {

/// An SVG document as the canvas draws it with paths (SvgRendering::Paths): what lunasvg
/// would rasterize - paths, solid and gradient paints, clips, group opacity, masks - recorded
/// once and replayed through Canvas::drawPath / clipPath / saveLayer. Coordinates are those
/// of the document at its intrinsic size.
class SvgPaths {
public:
  /// Records the document as laid out last (Document::forceLayout). False if it draws what
  /// has no path form here: text, an image, a pattern, a reflected or repeated gradient, a
  /// radial gradient with a focal point of its own, a dash of more than Dash::MAX_INTERVALS.
  auto record(const lunasvg::Document& document) -> bool;

  /// Draws the document with its top-left corner at the origin of the canvas.
  void draw(Canvas& canvas) const;
  /// Draws the document faded by `alpha` without a layer, where that comes out the same: its
  /// shapes do not overlap one another. False, having drawn nothing, where it would not.
  auto drawFaded(Canvas& canvas, float alpha) const -> bool;

  /// Paths and layers recorded.
  auto empty() const -> bool { return layers.empty(); }

private:
  enum class OpType : uint8_t {
    Fill,
    Stroke,
    Clip,
    Save,
    Restore,
    Layer,
  };

  struct Op {
    OpType type = OpType::Fill;
    Path path;
    /// Path space to document space (fills and strokes; clips are already in document space).
    Matrix2D matrix;
    Paint paint;
    /// Gradient stops the paint points at while it is drawn.
    std::vector<Color> stop_colors;
    std::vector<float> stop_offsets;
    bool gradient = false;
    // Layer
    uint32_t source = 0;
    BlendMode blend = BlendMode::SrcOver;
    float opacity = 1.0f;
  };

  struct Layer {
    Rect bounds;
    bool luminance = false;
    std::vector<Op> ops;
  };

  std::vector<Layer> layers;

  /// `alpha` fades every fill and stroke of the layer (a group's opacity folded into them).
  void drawLayer(Canvas& canvas, uint32_t index, float alpha = 1.0f) const;
  /// Whether a group's opacity can go into its drawing instead of a layer: the fills and strokes
  /// it draws do not overlap one another (one shape cannot overlap itself the way two in a layer
  /// can), and there is no group inside it.
  auto foldsIntoPaint(uint32_t index) const -> bool;

  friend class SvgPathsRecorder;
};

} // namespace regfx
