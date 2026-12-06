// Paragraph: public API over the pipeline in paragraph_impl.hpp, plus the editing queries (hit
// testing, carets, selection rectangles, caret movement). Line lookups are binary searches.

#include "../trace.hpp"
#include "paragraph_impl.hpp"

#include <algorithm>
#include <cmath>

namespace regfx {

using namespace regfx::text;

// =============================================================================================
// Query helpers
// =============================================================================================

auto ParagraphPrivate::lineForOffset(size_t offset, TextAffinity affinity) const -> size_t {
  const auto& lines = layout.lines;
  if (lines.empty()) return 0;
  // Lines ending before the offset cannot contain it.
  const auto first = std::partition_point(lines.begin(), lines.end(), [offset](const Line& l) { return l.end < offset; });
  for (auto i = static_cast<size_t>(first - lines.begin()); i < lines.size(); ++i) {
    const Line& l = lines[i];
    if (offset < l.start) return i == 0 ? 0 : i - 1;
    if (offset < l.end) {
      if (affinity == TextAffinity::Upstream && offset == l.start && i > 0 && !lines[i - 1].hard_break) return i - 1;
      return i;
    }
    if (offset == l.end && (affinity == TextAffinity::Upstream || i + 1 == lines.size())) {
      return l.hard_break && i + 1 < lines.size() ? i + 1 : i;
    }
  }
  return lines.size() - 1;
}

auto ParagraphPrivate::caretX(const Line& line, size_t offset, bool* rtl) const -> float {
  ensureBoxes();
  if (rtl) {
    *rtl = line.rtl;
  }
  const CaretBox* best = nullptr;
  const Fragment* best_f = nullptr;
  for (const Fragment& f : layout.fragmentsOf(line)) {
    for (const CaretBox& b : layout.boxesOf(f)) {
      if (offset == b.start) {
        if (rtl) {
          *rtl = f.rtl;
        }
        return f.rtl ? b.x1 : b.x0;
      }
      // End of the line (or of a fragment): trailing edge of the last logical box before offset.
      if (b.end <= offset && (!best || b.end > best->end)) {
        best = &b;
        best_f = &f;
      }
    }
  }
  if (best) {
    if (rtl) {
      *rtl = best_f->rtl;
    }
    return best_f->rtl ? best->x0 : best->x1;
  }
  return line.rtl ? line.left + line.width : line.left;
}

auto ParagraphPrivate::alignedEmptyX(const Line& line) const -> float {
  // Without a width the lines are aligned in the longest of them, and so is an empty one.
  const float maxw = IsInfiniteWidth(layout.width) ? layout.longest_line : layout.width;
  const TextAlign align = ResolveAlign(content.style.align, line.rtl);
  if (align == TextAlign::Right) return maxw;
  if (align == TextAlign::Center) return maxw * 0.5f;
  return 0.0f;
}

// =============================================================================================
// Paragraph
// =============================================================================================

Paragraph::Paragraph(ParagraphPrivate* p)
    : pimpl(p) {}

Paragraph::~Paragraph() {
  delete pimpl;
}

void Paragraph::layout(float width) {
  pimpl->engine.layout(width, pimpl->layout);
}

auto Paragraph::clone(float width) const -> std::unique_ptr<Paragraph> {
  RG_TRACE_SCOPE("regfx::Paragraph::clone");
  auto* p = new ParagraphPrivate(pimpl->shaped_storage);
  p->content = pimpl->content;
  p->engine.layout(width, p->layout);
  return std::unique_ptr<Paragraph>(new Paragraph(p));
}

void Paragraph::paint(Canvas& canvas, Point offset) const {
  PaintParagraph(pimpl->content, pimpl->shaped, pimpl->layout, canvas, offset);
}

auto Paragraph::getText() const -> std::string_view {
  return pimpl->content.text;
}

auto Paragraph::getMaxWidth() const -> float {
  return pimpl->layout.width;
}

auto Paragraph::getHeight() const -> float {
  return pimpl->layout.height;
}

auto Paragraph::getLongestLine() const -> float {
  return pimpl->layout.longest_line;
}

auto Paragraph::getMinIntrinsicWidth() const -> float {
  return pimpl->shaped.min_intrinsic;
}

auto Paragraph::getMaxIntrinsicWidth() const -> float {
  return pimpl->shaped.max_intrinsic;
}

auto Paragraph::getAlphabeticBaseline() const -> float {
  const auto& lines = pimpl->layout.lines;
  return lines.empty() ? 0.0f : lines.front().baseline;
}

auto Paragraph::getIdeographicBaseline() const -> float {
  const auto& lines = pimpl->layout.lines;
  return lines.empty() ? 0.0f : lines.front().baseline + lines.front().descent;
}

auto Paragraph::didExceedMaxLines() const -> bool {
  return pimpl->layout.exceeded;
}

auto Paragraph::getLineCount() const -> size_t {
  return pimpl->layout.lines.size();
}

auto Paragraph::getLineMetrics() const -> std::span<const LineMetrics> {
  return pimpl->layout.metrics;
}

auto Paragraph::getLineAt(float y) const -> size_t {
  const auto& lines = pimpl->layout.lines;
  if (lines.empty()) return 0;
  const auto it = std::partition_point(lines.begin(), lines.end(), [y](const Line& l) { return y >= l.bottom(); });
  return it == lines.end() ? lines.size() - 1 : static_cast<size_t>(it - lines.begin());
}

auto Paragraph::getLineForOffset(size_t offset, TextAffinity affinity) const -> size_t {
  return pimpl->lineForOffset(offset, affinity);
}

auto Paragraph::getRectsForRange(size_t start, size_t end, RectHeightStyle height_style,
                                 RectWidthStyle width_style) const -> std::vector<TextBox> {
  pimpl->ensureBoxes();
  std::vector<TextBox> out;
  if (start > end) {
    std::swap(start, end);
  }
  if (start == end) return out;
  const ParagraphLayout& layout = pimpl->layout;
  const auto& lines = layout.lines;
  const auto first = std::partition_point(lines.begin(), lines.end(), [start](const Line& l) { return l.end < start; });
  for (auto li = static_cast<size_t>(first - lines.begin()); li < lines.size(); ++li) {
    const Line& line = lines[li];
    if (line.start >= end) break;
    const bool empty_line_inside = line.start == line.end && line.start >= start;
    if (line.end <= start && !empty_line_inside) continue;

    float top = line.top;
    float bottom = line.bottom();
    if (height_style == RectHeightStyle::IncludeLineSpacingMiddle && li + 1 < lines.size()) {
      bottom = lines[li + 1].top;
    }
    const size_t before = out.size();
    for (const Fragment& f : layout.fragmentsOf(line)) {
      if (height_style == RectHeightStyle::Tight) {
        top = line.baseline - f.ascent - f.baseline_shift;
        bottom = line.baseline + f.descent - f.baseline_shift;
      }
      const TextDirection direction = f.rtl ? TextDirection::RTL : TextDirection::LTR;
      for (const CaretBox& b : layout.boxesOf(f)) {
        if (b.end <= start || b.start >= end) continue;
        const Rect rect {b.x0, top, b.x1, bottom};
        if (out.size() > before) {
          // Merge with the previous box when they touch.
          TextBox& prev = out.back();
          const bool same_row = prev.direction == direction && prev.rect.min_y == rect.min_y && prev.rect.max_y == rect.max_y;
          if (same_row && std::abs(prev.rect.max_x - rect.min_x) < 0.01f) {
            prev.rect.max_x = rect.max_x;
            continue;
          }
          if (same_row && std::abs(rect.max_x - prev.rect.min_x) < 0.01f) {
            prev.rect.min_x = rect.min_x;
            continue;
          }
        }
        out.push_back({rect, direction});
      }
    }
    if (width_style == RectWidthStyle::Max && out.size() > before &&
        (end > line.end || (line.hard_break && end >= line.text_end))) {
      // Selection spanning the line break extends to the edges.
      const float maxw = IsInfiniteWidth(layout.width) ? layout.longest_line : layout.width;
      TextBox ext;
      ext.direction = line.rtl ? TextDirection::RTL : TextDirection::LTR;
      if (line.rtl) {
        float min_x = out[before].rect.min_x;
        for (size_t k = before; k < out.size(); ++k) {
          min_x = std::min(min_x, out[k].rect.min_x);
        }
        ext.rect = Rect {0.0f, top, min_x, bottom};
      } else {
        float max_x = out[before].rect.max_x;
        for (size_t k = before; k < out.size(); ++k) {
          max_x = std::max(max_x, out[k].rect.max_x);
        }
        ext.rect = Rect {max_x, top, maxw, bottom};
      }
      if (ext.rect.width() > 0.0f) {
        out.push_back(ext);
      }
    }
  }
  return out;
}

auto Paragraph::getRectsForPlaceholders() const -> std::vector<TextBox> {
  std::vector<TextBox> out(pimpl->content.placeholders.size());
  for (const Line& line : pimpl->layout.lines) {
    for (const Fragment& f : pimpl->layout.fragmentsOf(line)) {
      if (f.placeholder < 0) continue;
      const PlaceholderStyle& ph = pimpl->content.placeholders[f.placeholder];
      out[f.placeholder] = {Rect::MakeXYWH(f.x, line.baseline + f.placeholder_top, ph.width, ph.height),
                            f.rtl ? TextDirection::RTL : TextDirection::LTR};
    }
  }
  return out;
}

auto Paragraph::getPositionForPoint(Point point) const -> TextPosition {
  pimpl->ensureBoxes();
  const ParagraphLayout& layout = pimpl->layout;
  const auto& lines = layout.lines;
  if (lines.empty()) return {};
  const size_t li = getLineAt(point.y);
  const Line& line = lines[li];

  const CaretBox* hit = nullptr;
  const Fragment* hit_f = nullptr;
  const CaretBox* first = nullptr;
  const Fragment* first_f = nullptr;
  const CaretBox* last = nullptr;
  const Fragment* last_f = nullptr;
  for (const Fragment& f : layout.fragmentsOf(line)) {
    for (const CaretBox& b : layout.boxesOf(f)) {
      if (!first || b.x0 < first->x0) {
        first = &b;
        first_f = &f;
      }
      if (!last || b.x1 > last->x1) {
        last = &b;
        last_f = &f;
      }
      if (point.x >= b.x0 && point.x < b.x1) {
        hit = &b;
        hit_f = &f;
      }
    }
  }
  if (!first) return {line.start, TextAffinity::Downstream};

  const size_t line_end_offset = line.hard_break ? line.text_end : line.end;
  auto affinity_for = [&](size_t offset) {
    return offset == line.end && li + 1 < lines.size() && !line.hard_break ? TextAffinity::Upstream
                                                                            : TextAffinity::Downstream;
  };
  if (!hit) {
    // Outside the text: snap to the visual edge.
    const bool left_side = point.x < first->x0;
    const CaretBox* b = left_side ? first : last;
    const Fragment* f = left_side ? first_f : last_f;
    size_t offset = (left_side != f->rtl) ? b->start : b->end;
    offset = std::min(offset, line_end_offset);
    if (offset == line.end && line.content_end < line.end && !line.hard_break) {
      offset = line.end;
    }
    return {offset, affinity_for(offset)};
  }
  const bool left_half = point.x < (hit->x0 + hit->x1) * 0.5f;
  const size_t offset = std::min<size_t>((left_half != hit_f->rtl) ? hit->start : hit->end, line_end_offset);
  return {offset, affinity_for(offset)};
}

auto Paragraph::getCaret(size_t offset, TextAffinity affinity) const -> CaretInfo {
  CaretInfo info;
  const auto& lines = pimpl->layout.lines;
  if (lines.empty()) return info;
  offset = std::min(offset, pimpl->content.text.size());
  const size_t li = pimpl->lineForOffset(offset, affinity);
  const Line& line = lines[li];
  bool rtl = false;
  float x = pimpl->caretX(line, offset, &rtl);
  if (line.start == line.end || (offset >= line.text_end && line.hard_break && line.text_end == line.start)) {
    // Empty line: caret at the aligned start.
    x = pimpl->alignedEmptyX(line);
    rtl = line.rtl;
  }
  info.rect = Rect {x, line.top, x + 1.0f, line.bottom()};
  info.direction = rtl ? TextDirection::RTL : TextDirection::LTR;
  info.line = li;
  return info;
}

auto Paragraph::getWordBoundary(size_t offset) const -> TextRange {
  const TextAnalysis& a = pimpl->shaped.analysis;
  const size_t n = pimpl->content.text.size();
  if (n == 0) return {};
  size_t start = std::min(offset, n - 1);
  while (start > 0 && !a.isWordBoundary(start)) {
    --start;
  }
  size_t end = start + 1;
  while (end < n && !a.isWordBoundary(end)) {
    ++end;
  }
  return {start, end};
}

auto Paragraph::nextGraphemeOffset(size_t offset) const -> size_t {
  return pimpl->shaped.analysis.nextGrapheme(offset);
}

auto Paragraph::prevGraphemeOffset(size_t offset) const -> size_t {
  return pimpl->shaped.analysis.prevGrapheme(offset);
}

auto Paragraph::moveVisually(size_t offset, bool to_right) const -> size_t {
  pimpl->ensureBoxes();
  const ParagraphLayout& layout = pimpl->layout;
  if (layout.lines.empty()) return offset;
  const Line& line = layout.lines[pimpl->lineForOffset(offset, TextAffinity::Downstream)];
  const float x = pimpl->caretX(line, offset, nullptr);
  const size_t line_end = line.hard_break ? line.text_end : line.end;

  // Nearest caret stop strictly on the requested side.
  bool found = false;
  float best_x = 0.0f;
  size_t best = offset;
  auto consider = [&](float sx, size_t so) {
    if (so == offset) return;
    if (to_right ? !(sx > x + 0.01f) : !(sx < x - 0.01f)) return;
    // Ties at the same x keep the smallest offset, like a stable sort of (x, offset) would.
    const bool better = !found || (to_right ? (sx < best_x || (sx == best_x && so < best))
                                            : (sx > best_x || (sx == best_x && so > best)));
    if (better) {
      found = true;
      best_x = sx;
      best = so;
    }
  };
  for (const Fragment& f : layout.fragmentsOf(line)) {
    for (const CaretBox& b : layout.boxesOf(f)) {
      consider(f.rtl ? b.x1 : b.x0, b.start);
      consider(f.rtl ? b.x0 : b.x1, std::min<size_t>(b.end, line_end));
    }
  }
  if (found) return best;
  // Leave the line: logical neighbour.
  return to_right != line.rtl ? nextGraphemeOffset(offset) : prevGraphemeOffset(offset);
}

void Paragraph::visitGlyphRuns(const std::function<void(const GlyphRunInfo&)>& visitor) const {
  const ParagraphLayout& layout = pimpl->layout;
  for (const Fragment& f : layout.fragments) {
    if (f.placeholder >= 0 || f.font < 0) continue;
    const size_t n = f.glyphCount();
    GlyphRunInfo info;
    info.font = pimpl->shaped.fonts[f.font].font;
    info.glyphs = {layout.glyphs.ids.data() + f.glyph_begin, n};
    info.positions = {layout.positions.data() + f.glyph_begin, n};
    info.clusters = {layout.glyphs.clusters.data() + f.glyph_begin, n};
    info.range = {f.start, f.end};
    info.rtl = f.rtl;
    info.style_index = f.style;
    visitor(info);
  }
}

void Paragraph::updateForeground(size_t style_index, const Paint& paint) {
  RG_TRACE_SCOPE("regfx::Paragraph::updateForeground");
  if (style_index < pimpl->content.styles.size()) {
    pimpl->content.styles[style_index].foreground = paint;
  }
}

} // namespace regfx
