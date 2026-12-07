#pragma once

// Paragraph pipeline. Each stage owns its output and only reads the previous ones:
//
//   ParagraphContent   paragraph_builder.cpp   text, styles, spans, placeholders   immutable
//        |
//   ShapedParagraph    paragraph_shaping.cpp   Unicode analysis, bidi, font runs,  once per build
//        |                                     glyphs, advance prefix sums, break
//        |                                     opportunities
//   LineRange[]        line_breaker.cpp        lines for a width                   pure, O(1) widths
//        |
//   ParagraphLayout    paragraph_layout.cpp    fragments, positioned glyphs, caret once per width
//        |                                     boxes, paint ops
//   paint, queries     paragraph_paint.cpp,                                        read only
//                      paragraph.cpp
//
// Glyphs are stored as flat structures of arrays (GlyphBuffer); runs, fragments and lines
// reference index ranges into them, so a layout reuses its buffers and does not allocate once
// they have grown.

#include <regfx/path.hpp>
#include <regfx/text.hpp>

#include "font_collection.hpp"
#include "line_breaker.hpp"
#include "shaper.hpp"
#include "unicode.hpp"

#include <flat_map.hpp>
#include <util.hpp>

#include <deque>
#include <limits>
#include <span>
#include <unordered_map>
#include <vector>

namespace regfx::text {

// =============================================================================================
// Stage 0: content
// =============================================================================================

struct StyleSpan {
  uint32_t start = 0;
  uint32_t end = 0;
  uint32_t style = 0;
};

struct ParagraphContent {
  Arc<FontCollection> collection;
  ParagraphStyle style;
  std::string text;
  std::vector<TextStyle> styles;
  std::vector<StyleSpan> spans; // sorted, cover the whole text
  std::vector<PlaceholderStyle> placeholders;
  std::vector<uint32_t> placeholder_offsets;
};

// =============================================================================================
// Stage 1: shaping (width independent)
// =============================================================================================

/// Paragraph-local font: the params keep the typeface alive, `font` is what Canvas draws with
/// and `shaping` the shared HarfBuzz instance. Slots live in a deque, their addresses are stable
/// (`font.axes` is a copy of `params.axes`).
struct FontSlot {
  FontParams params;
  Font font;
  ShapingFontRef shaping;
  /// Hyphen glyphs, shaped on first use.
  bool hyphen_ready = false;
  float hyphen_width = 0.0f;
  GlyphBuffer hyphen;
};

struct ResolvedStyle {
  std::string locale;
  hb_language_t language = nullptr;
  MatchedFace face;
  int32_t base_font = -1;
  std::vector<hb_feature_t> features;
};

/// Itemized and shaped piece of text: one style, bidi level, script and font.
struct Run {
  uint32_t start = 0;
  uint32_t end = 0;
  uint32_t style = 0;
  uint32_t glyph_begin = 0; // range in ShapedParagraph::glyphs, visual order
  uint32_t glyph_end = 0;
  int32_t font = -1;
  int32_t placeholder = -1;
  hb_script_t script = HB_SCRIPT_COMMON;
  uint8_t level = 0;

  auto rtl() const -> bool { return (level & 1) != 0; }
};

struct StrutMetrics {
  bool enabled = false;
  float ascent = 0.0f;
  float descent = 0.0f;
};

struct ShapedParagraph {
  /// The text `analysis` and `bidi` point into. Its own copy: the shaping is shared by the
  /// clones of a paragraph and outlives the paragraph it was made for.
  std::string text;
  TextAnalysis analysis;
  BidiAnalysis bidi;
  std::vector<ResolvedStyle> styles;
  std::deque<FontSlot> fonts;
  std::vector<Run> runs;
  GlyphBuffer glyphs;
  std::vector<double> prefix; // advance before each byte, size n + 1
  std::vector<BreakOpportunity> breaks;
  StrutMetrics strut;
  float tab_width = 0.0f;
  /// Some style draws a decoration line.
  bool decorated = false;
  float min_intrinsic = 0.0f;
  float max_intrinsic = 0.0f;

  auto runAt(size_t offset) const -> int32_t;
  auto fontIndex(const FontParams& params) -> int32_t;
  auto advance(size_t start, size_t end) const -> float { return static_cast<float>(prefix[end] - prefix[start]); }
  /// Glyph index range [first, second) of the run whose clusters fall in [start, end).
  auto glyphRange(const Run& run, size_t start, size_t end) const -> std::pair<uint32_t, uint32_t>;
  /// A line edge at `pos` inside `run` needs reshaping (HarfBuzz unsafe-to-break, or `pos`
  /// falls inside a cluster).
  auto unsafeToBreak(const Run& run, size_t pos) const -> bool;
};

/// The font of a style's text in a matched face: the style's size, variations, rendering
/// mode and hinting. A color face is drawn as color glyphs whatever the mode.
auto StyleFontParams(const MatchedFace& face, const TextStyle& style) -> FontParams;

/// Builds stage 1 from the content.
void ShapeParagraph(const ParagraphContent& content, ShapedParagraph& out);

/// Letter/word spacing and invisible characters on glyphs [begin, end) of `run`.
void PostProcessGlyphs(const ParagraphContent& content, const ShapedParagraph& shaped, const Run& run,
                       GlyphBuffer& glyphs, size_t begin, size_t end);

/// Shapes a short string without context (hyphens, ellipses); returns its advance.
auto ShapeStandalone(std::string_view str, const ShapingFont& font, hb_language_t language, bool rtl,
                     GlyphBuffer& out) -> float;

/// Hyphen glyphs of a font slot (shaped on first use).
auto HyphenOf(const ParagraphContent& content, ShapedParagraph& shaped, int32_t font) -> const FontSlot&;

// =============================================================================================
// Stage 3: layout (per width)
// =============================================================================================

/// Logical range of one grapheme (or ligature component) with its visual extent.
struct CaretBox {
  uint32_t start = 0;
  uint32_t end = 0;
  float x0 = 0.0f;
  float x1 = 0.0f;
};

/// Part of a run placed on a line.
struct Fragment {
  uint32_t start = 0;
  uint32_t end = 0;
  uint32_t style = 0;
  int32_t font = -1;
  int32_t placeholder = -1;
  uint32_t glyph_begin = 0; // ParagraphLayout::glyphs / positions
  uint32_t glyph_end = 0;
  uint32_t box_begin = 0;   // ParagraphLayout::boxes, sorted by logical start
  uint32_t box_end = 0;
  hb_script_t script = HB_SCRIPT_COMMON;
  bool rtl = false;
  bool ellipsis = false;
  /// Has invisible glyphs without a drawable stand-in (the font has no space glyph).
  bool has_invisible = false;
  float x = 0.0f; // left edge, paragraph coordinates
  float width = 0.0f;
  float ascent = 0.0f;  // font ascent (tight), positive
  float descent = 0.0f; // font descent (tight), positive
  float baseline_shift = 0.0f;
  float placeholder_top = 0.0f; // relative to the line baseline

  auto glyphCount() const -> uint32_t { return glyph_end - glyph_begin; }
};

struct Line {
  uint32_t start = 0;
  uint32_t end = 0;         // including trailing whitespace and the line separator
  uint32_t text_end = 0;    // without the line separator
  uint32_t content_end = 0; // without trailing whitespace
  uint32_t fragment_begin = 0; // fragments in visual order
  uint32_t fragment_end = 0;
  uint32_t glyph_begin = 0;
  uint32_t glyph_end = 0;
  bool hard_break = false;
  bool ends_paragraph = false;
  bool hyphenated = false;
  bool rtl = false; // base direction of its bidi paragraph
  float top = 0.0f;
  float baseline = 0.0f;
  float ascent = 0.0f;
  float descent = 0.0f;
  float width = 0.0f; // content width (no trailing whitespace)
  float left = 0.0f;

  auto bottom() const -> float { return top + ascent + descent; }
};

struct BackgroundOp {
  Rect rect;
  uint32_t style = 0;
};

/// One decoration line, merged across adjacent fragments of the same style.
struct DecorationOp {
  float x0 = 0.0f;
  float x1 = 0.0f;
  float y = 0.0f; // center of the line
  float thickness = 0.0f;
  uint32_t style = 0;
  /// Wavy lines only: the center line, starting at x = 0, y = 0 being `y`. Built with the
  /// layout so that painting reuses what the canvas cached for it.
  Path wave;
};

struct ParagraphLayout {
  bool valid = false;
  /// Whether `boxes` (and the box range of every fragment) are made. Only the queries need
  /// them, so a layout leaves them to the first query unless its decorations need them.
  bool boxes_ready = false;
  float width = -1.0f;
  float height = 0.0f;
  float longest_line = 0.0f;
  bool exceeded = false;

  std::vector<Line> lines;
  std::vector<Fragment> fragments;
  GlyphBuffer glyphs;
  std::vector<Point> positions; // glyph origins, paragraph coordinates
  std::vector<CaretBox> boxes;
  std::vector<LineMetrics> metrics;
  std::vector<BackgroundOp> backgrounds;
  std::vector<DecorationOp> decorations;

  void clear();

  auto fragmentsOf(const Line& line) const -> std::span<const Fragment> {
    return {fragments.data() + line.fragment_begin, line.fragment_end - line.fragment_begin};
  }
  auto boxesOf(const Fragment& f) const -> std::span<const CaretBox> {
    return {boxes.data() + f.box_begin, f.box_end - f.box_begin};
  }
};

/// Start/End/Justify as the side they mean for a line of that direction.
auto ResolveAlign(TextAlign align, bool rtl) -> TextAlign;

/// The working buffers of a layout (see threadScratch): a paragraph is mostly laid out once or
/// twice, and buffers of its own would be allocated anew for each one.
struct LayoutScratch {
  LineBreaker breaker;
  std::vector<LineRange> ranges;
  std::vector<BidiRun> bidi_runs;
  std::vector<int32_t> run_ids;
  std::vector<uint32_t> slots;
  GlyphBuffer reshaped;
  GlyphBuffer ellipsis;
  struct ClusterExtent {
    uint32_t cluster;
    float x0;
    float x1;
  };
  std::vector<ClusterExtent> extents;
};

/// Breaks and positions lines, in the buffers of the thread's LayoutScratch.
class LayoutEngine {
public:
  LayoutEngine(const ParagraphContent& content, ShapedParagraph& shaped)
      : content_(content), shaped_(shaped) {}

  void layout(float width, ParagraphLayout& out);
  /// The caret boxes of every fragment of a layout that left them out.
  void computeAllBoxes(ParagraphLayout& out);

private:
  /// Whether the caret boxes are made with the lines: decorations need them to leave the
  /// trailing whitespace out. Otherwise they wait for the first query (computeAllBoxes).
  auto boxesWithLines() const -> bool { return shaped_.decorated; }
  /// Grows the buffers of `out` to about what a layout of this text fills.
  void reserve(ParagraphLayout& out) const;
  void placeLines(float width, size_t visible, ParagraphLayout& out);
  void buildLine(const LineRange& range, bool ellipsize, float width, ParagraphLayout& out, Line& line);
  void collectFragments(Line& line, bool hyphenate, ParagraphLayout& out);
  void appendEllipsis(Line& line, float width, ParagraphLayout& out);
  void appendGlyphs(const Run& run, size_t start, size_t end, ParagraphLayout& out);
  void appendHyphen(int32_t font, uint32_t cluster, ParagraphLayout& out);
  void positionLine(Line& line, float width, bool justify, ParagraphLayout& out);
  void computeBoxes(Fragment& f, ParagraphLayout& out);
  void computeLineMetrics(Line& line, bool first, bool last, ParagraphLayout& out);
  void finishLine(const Line& line, ParagraphLayout& out);
  void emitBackground(const Line& line, const Fragment& f, size_t first, ParagraphLayout& out);
  void emitDecorations(const Line& line, const Fragment& f, size_t first, ParagraphLayout& out);

  const ParagraphContent& content_;
  ShapedParagraph& shaped_;
  /// Width of the box lines are aligned in; the layout width unless that is infinite.
  float align_width_ = 0.0f;
  /// The thread's buffers, for the duration of layout() or computeAllBoxes().
  LayoutScratch* scratch_ = nullptr;
};

void PaintParagraph(const ParagraphContent& content, const ShapedParagraph& shaped, const ParagraphLayout& layout,
                    Canvas& canvas, Point offset);

} // namespace regfx::text

namespace regfx {

class ParagraphPrivate {
public:
  ParagraphPrivate() : ParagraphPrivate(std::make_shared<text::ShapedParagraph>()) {}
  /// A paragraph over shaping it shares with others (see Paragraph::clone).
  explicit ParagraphPrivate(std::shared_ptr<text::ShapedParagraph> shaping)
      : shaped_storage(std::move(shaping)), shaped(*shaped_storage) {}

  text::ParagraphContent content;
  std::shared_ptr<text::ShapedParagraph> shaped_storage;
  text::ShapedParagraph& shaped;
  text::ParagraphLayout layout;
  text::LayoutEngine engine {content, shaped};
  /// Makes the caret boxes the layout left out. A query is const and may need them: they are a
  /// cache of the layout, so a const Paragraph is not to be queried from two threads at once.
  void ensureBoxes() const {
    if (layout.boxes_ready) return;
    auto* self = const_cast<ParagraphPrivate*>(this);
    self->engine.computeAllBoxes(self->layout);
  }

  auto lineForOffset(size_t offset, TextAffinity affinity) const -> size_t;
  auto caretX(const text::Line& line, size_t offset, bool* rtl) const -> float;
  auto alignedEmptyX(const text::Line& line) const -> float;
};

} // namespace regfx
