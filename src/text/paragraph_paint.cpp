// Painting replays the ops the layout prepared: background rectangles, glyph runs (shadows
// first, then fills) and merged decoration lines. No shaping, measuring or allocation here.

#include "../trace.hpp"
#include "paragraph_impl.hpp"

#include <cmath>

namespace regfx::text {

namespace {

void DrawDecorationLine(Canvas& canvas, const Paint& paint, DecorationStyle style, float x0, float x1, float y,
                        float thickness) {
  if (!(x1 > x0) || !std::isfinite(x0) || !std::isfinite(x1) || !std::isfinite(y) || !std::isfinite(thickness)) return;
  // A line of a size no surface has (an absurd letter spacing): past 2^24 px a float no longer
  // moves by a dot, and the loops below would not end.
  constexpr int MOST_MARKS = 1 << 16;
  const float half = thickness * 0.5f;
  switch (style) {
    case DecorationStyle::Solid:
      canvas.drawRect(paint, Rect {x0, y - half, x1, y + half});
      break;
    case DecorationStyle::Double:
      canvas.drawRect(paint, Rect {x0, y - half, x1, y + half});
      canvas.drawRect(paint, Rect {x0, y + thickness + half, x1, y + thickness * 2.0f + half});
      break;
    case DecorationStyle::Dotted: {
      const float d = std::max(thickness, 1.0f);
      int marks = 0;
      for (float x = x0; x + d <= x1 + 0.01f && marks < MOST_MARKS; x += d * 2.0f, ++marks) {
        canvas.drawRoundedRect(paint, RRect {Rect {x, y - d * 0.5f, x + d, y + d * 0.5f}, Rounding(d * 0.5f)});
      }
      break;
    }
    case DecorationStyle::Dashed: {
      const float dash = std::max(thickness * 3.0f, 3.0f);
      const float gap = std::max(thickness * 2.0f, 2.0f);
      int marks = 0;
      for (float x = x0; x < x1 && marks < MOST_MARKS; x += dash + gap, ++marks) {
        canvas.drawRect(paint, Rect {x, y - half, std::min(x + dash, x1), y + half});
      }
      break;
    }
    case DecorationStyle::Wavy: {
      // Zigzag of rounded segments approximating a sine wave, clipped to [x0, x1] once.
      const float amplitude = std::max(thickness * 1.25f, 1.0f);
      const float half_wave = amplitude * 2.0f;
      const int segments = std::max(1, static_cast<int>(std::min(std::ceil((x1 - x0) / half_wave), static_cast<float>(MOST_MARKS))));
      const float seg_len = std::sqrt(half_wave * half_wave + 4.0f * amplitude * amplitude);
      const float angle = std::atan2(2.0f * amplitude, half_wave);
      const RRect segment {Rect {0.0f, -half, seg_len, half}, Rounding(half)};
      const uint32_t clip = canvas.save();
      canvas.clipRect(Rect {x0, y - amplitude * 2.0f - thickness, x1, y + amplitude * 2.0f + thickness});
      for (int s = 0; s < segments; ++s) {
        const bool up = (s & 1) == 0;
        const uint32_t saved = canvas.save();
        canvas.translate(x0 + static_cast<float>(s) * half_wave, up ? y + amplitude : y - amplitude);
        canvas.rotate(up ? -angle : angle);
        canvas.drawRoundedRect(paint, segment);
        canvas.restore(saved);
      }
      canvas.restore(clip);
      break;
    }
  }
}

/// Glyph ids and positions of a fragment, without invisible glyphs that have no blank stand-in.
struct GlyphView {
  std::span<const uint32_t> ids;
  std::span<const Point> positions;
};

auto ViewOf(const ParagraphLayout& layout, const Fragment& f, std::vector<uint32_t>& ids, std::vector<Point>& pos)
    -> GlyphView {
  const size_t n = f.glyphCount();
  if (!f.has_invisible) {
    return {{layout.glyphs.ids.data() + f.glyph_begin, n}, {layout.positions.data() + f.glyph_begin, n}};
  }
  ids.clear();
  pos.clear();
  for (uint32_t i = f.glyph_begin; i < f.glyph_end; ++i) {
    if (layout.glyphs.flags[i] & GlyphBuffer::INVISIBLE) continue;
    ids.push_back(layout.glyphs.ids[i]);
    pos.push_back(layout.positions[i]);
  }
  return {ids, pos};
}

auto Paints(const Fragment& f) -> bool {
  return f.placeholder < 0 && f.font >= 0 && f.glyph_end > f.glyph_begin;
}

} // namespace

void PaintParagraph(const ParagraphContent& content, const ShapedParagraph& shaped, const ParagraphLayout& layout,
                    Canvas& canvas, Point offset) {
  RG_TRACE_SCOPE("regfx::PaintParagraph");
  for (const BackgroundOp& op : layout.backgrounds) {
    Paint bg;
    bg.color = *content.styles[op.style].background;
    canvas.drawRect(bg, Rect {op.rect.min_x + offset.x, op.rect.min_y + offset.y, op.rect.max_x + offset.x,
                              op.rect.max_y + offset.y});
  }

  thread_local std::vector<uint32_t> scratch_ids;
  thread_local std::vector<Point> scratch_pos;

  // Shadows of the whole paragraph below every glyph.
  for (const Fragment& f : layout.fragments) {
    const TextStyle& style = content.styles[f.style];
    if (style.shadows.empty() || !Paints(f)) continue;
    const GlyphView view = ViewOf(layout, f, scratch_ids, scratch_pos);
    for (const TextShadow& shadow : style.shadows) {
      Paint sp;
      sp.color = shadow.color;
      canvas.drawGlyphs(sp, shaped.fonts[f.font].font, {offset.x + shadow.offset.x, offset.y + shadow.offset.y},
                        view.ids, view.positions);
    }
  }

  for (const Fragment& f : layout.fragments) {
    if (!Paints(f)) continue;
    const GlyphView view = ViewOf(layout, f, scratch_ids, scratch_pos);
    canvas.drawGlyphs(content.styles[f.style].foreground, shaped.fonts[f.font].font, offset, view.ids, view.positions);
  }

  for (const DecorationOp& op : layout.decorations) {
    const TextStyle& style = content.styles[op.style];
    Paint dp;
    dp.color = style.decoration_color ? *style.decoration_color : style.foreground.color;
    DrawDecorationLine(canvas, dp, style.decoration_style, op.x0 + offset.x, op.x1 + offset.x, op.y + offset.y,
                       op.thickness);
  }
}

} // namespace regfx::text
