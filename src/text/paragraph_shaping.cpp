// Stage 1: itemization (style, bidi level, script, font fallback per grapheme), shaping, advance
// prefix sums and break opportunities. Runs once per paragraph; layout never reshapes except
// at line edges that HarfBuzz marks unsafe to break.

#include "paragraph_impl.hpp"

#include <algorithm>
#include <cmath>

namespace regfx::text {

namespace {

constexpr uint32_t NO_OFFSET = static_cast<uint32_t>(-1);

auto IsControl(char32_t cp) -> bool {
  return cp == '\t' || IsLineSeparator(cp);
}

/// Style lookups for increasing offsets in O(1) amortized.
class SpanCursor {
public:
  explicit SpanCursor(std::span<const StyleSpan> spans) : spans_(spans) {}

  auto styleAt(size_t offset) -> uint32_t {
    if (spans_.empty()) return 0;
    while (index_ + 1 < spans_.size() && spans_[index_].end <= offset) {
      ++index_;
    }
    return spans_[index_].style;
  }

private:
  std::span<const StyleSpan> spans_;
  size_t index_ = 0;
};

/// The working buffers of ShapeParagraph (see threadScratch), allocated once rather than for
/// every paragraph.
struct ShapingScratch {
  std::vector<ScriptRun> scripts;
  std::vector<char32_t> cps;                        // Itemizer: the current grapheme
  FlatMap64<int32_t> fallback_cache;                // Itemizer
  std::vector<std::pair<uint32_t, float>> clusters; // ComputePrefix
};

/// Resolves the font of every grapheme and groups graphemes into runs.
class Itemizer {
public:
  Itemizer(const ParagraphContent& content, ShapedParagraph& shaped, ShapingScratch& scratch)
      : content_(content), shaped_(shaped), fc_(FontCollectionAccess::get(*content.collection)),
        cps_(scratch.cps), fallback_cache_(scratch.fallback_cache) {
    // Its values are font indices of this paragraph.
    fallback_cache_.clear();
  }

  void run(std::span<const ScriptRun> scripts);

private:
  auto covers(int32_t font) const -> bool;
  auto isColor(int32_t font) const -> bool {
    return font >= 0 && shaped_.fonts[font].params.typeface->isColor();
  }
  auto fallback(uint32_t style_index, bool prefer_color) -> int32_t;
  auto chooseFont(uint32_t style_index) -> int32_t;

  const ParagraphContent& content_;
  ShapedParagraph& shaped_;
  FontCollectionPrivate* fc_;
  std::vector<char32_t>& cps_; // code points of the current grapheme
  FlatMap64<int32_t>& fallback_cache_; // font of a code point, style and colour preference
  int32_t prev_font_ = -1;
  int32_t last_fallback_font_ = -1;
};

auto Itemizer::covers(int32_t font) const -> bool {
  if (font < 0) return false;
  const ShapingFont& sf = *shaped_.fonts[font].shaping;
  for (char32_t cp : cps_) {
    if (IsDefaultIgnorable(cp) || IsControl(cp)) continue;
    if (!sf.hasGlyph(cp)) return false;
  }
  return true;
}

auto Itemizer::fallback(uint32_t style_index, bool prefer_color) -> int32_t {
  const TextStyle& style = content_.styles[style_index];
  const ResolvedStyle& rs = shaped_.styles[style_index];
  // Probe with the first character the base font lacks.
  char32_t probe = cps_[0];
  for (char32_t cp : cps_) {
    if (IsDefaultIgnorable(cp)) continue;
    if (rs.base_font < 0 || !shaped_.fonts[rs.base_font].shaping->hasGlyph(cp)) {
      probe = cp;
      break;
    }
  }
  const uint64_t key = static_cast<uint64_t>(probe) | (static_cast<uint64_t>(style_index) << 21) |
                       (static_cast<uint64_t>(prefer_color) << 63);
  if (const int32_t* cached = fallback_cache_.find(key)) return *cached;

  int32_t font = -1;
  MatchedFace face = fc_->matchChar(probe, style.font_families, style.font_style, rs.locale, prefer_color);
  if (face) {
    font = shaped_.fontIndex(StyleFontParams(face, style));
  }
  fallback_cache_.insert(key) = font;
  return font;
}

auto Itemizer::chooseFont(uint32_t style_index) -> int32_t {
  const TextStyle& style = content_.styles[style_index];
  const int32_t base = shaped_.styles[style_index].base_font;
  const char32_t first = cps_[0];

  if (IsControl(first)) return prev_font_ >= 0 ? prev_font_ : base;

  bool vs15 = false;
  bool vs16 = false;
  bool keycap = false;
  bool zwj = false;
  for (char32_t cp : cps_) {
    vs15 |= cp == 0xFE0E;
    vs16 |= cp == 0xFE0F;
    keycap |= cp == 0x20E3;
    zwj |= cp == 0x200D;
  }
  const bool wants_color =
      !vs15 && (vs16 || keycap || (zwj && IsExtendedPictographic(first)) || IsEmojiPresentation(first) ||
                IsRegionalIndicator(first));

  int32_t font = base;
  if (wants_color && !isColor(base)) {
    const int32_t candidate =
        isColor(last_fallback_font_) && covers(last_fallback_font_) ? last_fallback_font_ : fallback(style_index, true);
    if (candidate >= 0 && covers(candidate)) {
      font = candidate;
    } else if (!covers(base)) {
      font = candidate >= 0 ? candidate : base;
    }
  } else if (!covers(base)) {
    if (prev_font_ >= 0 && prev_font_ != base && covers(prev_font_)) {
      font = prev_font_;
    } else if (last_fallback_font_ >= 0 && covers(last_fallback_font_)) {
      font = last_fallback_font_;
    } else {
      const int32_t candidate = fallback(style_index, false);
      if (candidate >= 0 && covers(candidate)) {
        font = candidate;
      } else if (candidate >= 0 && base >= 0 && !shaped_.fonts[base].shaping->hasGlyph(first) &&
                 shaped_.fonts[candidate].shaping->hasGlyph(first)) {
        font = candidate; // partial coverage: at least the base character renders
      }
    }
  } else if (prev_font_ >= 0 && prev_font_ != base && !IsLetterOrDigit(first) && covers(prev_font_) &&
             shaped_.fonts[prev_font_].params.size == style.font_size && !shaped_.runs.empty() &&
             shaped_.runs.back().style == style_index) {
    font = prev_font_; // punctuation and spaces inside fallback text stay in the fallback font
  }
  if (font != base && font >= 0) {
    last_fallback_font_ = font;
  }
  return font;
}

void Itemizer::run(std::span<const ScriptRun> scripts) {
  const std::string& text = content_.text;
  const TextAnalysis& analysis = shaped_.analysis;
  const auto& levels = shaped_.bidi.levels();
  const size_t n = text.size();
  SpanCursor styles(content_.spans);
  size_t script_index = 0;
  size_t placeholder_index = 0;

  size_t g_start = 0;
  while (g_start < n) {
    const size_t g_end = analysis.nextGrapheme(g_start);
    cps_.clear();
    for (size_t i = g_start; i < g_end;) {
      cps_.push_back(DecodeUtf8(text, i));
    }

    const uint32_t style_index = styles.styleAt(g_start);
    const uint8_t level = levels[g_start];
    while (script_index + 1 < scripts.size() && scripts[script_index].end <= g_start) {
      ++script_index;
    }
    const hb_script_t script = scripts.empty() ? HB_SCRIPT_COMMON : scripts[script_index].script;

    int32_t placeholder = -1;
    if (cps_.size() == 1 && cps_[0] == OBJECT_REPLACEMENT && placeholder_index < content_.placeholder_offsets.size() &&
        content_.placeholder_offsets[placeholder_index] == g_start) {
      placeholder = static_cast<int32_t>(placeholder_index++);
    }
    const int32_t font = placeholder >= 0 ? shaped_.styles[style_index].base_font : chooseFont(style_index);

    auto& runs = shaped_.runs;
    const bool continues = !runs.empty() && placeholder < 0 && runs.back().placeholder < 0 &&
                           runs.back().style == style_index && runs.back().level == level &&
                           runs.back().script == script && runs.back().font == font && runs.back().end == g_start;
    if (continues) {
      runs.back().end = static_cast<uint32_t>(g_end);
    } else {
      Run r;
      r.start = static_cast<uint32_t>(g_start);
      r.end = static_cast<uint32_t>(g_end);
      r.style = style_index;
      r.level = level;
      r.script = script;
      r.font = font;
      r.placeholder = placeholder;
      runs.push_back(r);
    }
    prev_font_ = font;
    g_start = g_end;
  }
}

/// Cluster advances of a run in logical order, spread over the graphemes of each cluster.
void AccumulateGraphemeAdvances(const ShapedParagraph& shaped, const Run& run,
                                std::vector<std::pair<uint32_t, float>>& clusters, std::span<double> advance) {
  const GlyphBuffer& g = shaped.glyphs;
  clusters.clear();
  auto add = [&](size_t i) {
    if (!clusters.empty() && clusters.back().first == g.clusters[i]) {
      clusters.back().second += g.advances[i];
    } else {
      clusters.emplace_back(g.clusters[i], g.advances[i]);
    }
  };
  if (run.rtl()) {
    for (size_t i = run.glyph_end; i-- > run.glyph_begin;) {
      add(i);
    }
  } else {
    for (size_t i = run.glyph_begin; i < run.glyph_end; ++i) {
      add(i);
    }
  }
  // MONOTONE_GRAPHEMES keeps clusters monotonic; stay correct if a font breaks that.
  auto by_cluster = [](const auto& a, const auto& b) { return a.first < b.first; };
  if (!std::is_sorted(clusters.begin(), clusters.end(), by_cluster)) {
    std::stable_sort(clusters.begin(), clusters.end(), by_cluster);
    size_t w = 0;
    for (size_t r = 0; r < clusters.size(); ++r) {
      if (w > 0 && clusters[w - 1].first == clusters[r].first) {
        clusters[w - 1].second += clusters[r].second;
      } else {
        clusters[w++] = clusters[r];
      }
    }
    clusters.resize(w);
  }

  const TextAnalysis& a = shaped.analysis;
  for (size_t k = 0; k < clusters.size(); ++k) {
    const size_t cs = k == 0 ? run.start : clusters[k].first;
    const size_t ce = k + 1 < clusters.size() ? clusters[k + 1].first : run.end;
    const size_t graphemes = a.countGraphemes(cs, ce);
    if (graphemes == 0) {
      advance[cs] += clusters[k].second;
      continue;
    }
    const double share = static_cast<double>(clusters[k].second) / static_cast<double>(graphemes);
    for (size_t p = cs; p < ce; ++p) {
      if (a.isGraphemeStart(p)) {
        advance[p] += share;
      }
    }
  }
}

} // namespace

// ---------------------------------------------------------------------------------------------
// ShapedParagraph
// ---------------------------------------------------------------------------------------------

auto ShapedParagraph::runAt(size_t offset) const -> int32_t {
  if (runs.empty()) return -1;
  auto it = std::upper_bound(runs.begin(), runs.end(), offset, [](size_t v, const Run& r) { return v < r.start; });
  if (it != runs.begin()) {
    --it;
  }
  return static_cast<int32_t>(it - runs.begin());
}

auto ShapedParagraph::fontIndex(const FontParams& params) -> int32_t {
  for (size_t i = 0; i < fonts.size(); ++i) {
    if (fonts[i].params == params) return static_cast<int32_t>(i);
  }
  FontSlot& slot = fonts.emplace_back();
  slot.params = params;
  slot.shaping = GetShaper().font(params);
  slot.font = Font(slot.params.typeface, slot.params.size);
  slot.font.mode = slot.params.mode;
  slot.font.hinting = slot.params.hinting;
  slot.font.embolden = slot.params.embolden;
  slot.font.skew_x = slot.params.skew_x;
  slot.font.axes = slot.params.axes;
  return static_cast<int32_t>(fonts.size() - 1);
}

auto ShapedParagraph::glyphRange(const Run& run, size_t start, size_t end) const -> std::pair<uint32_t, uint32_t> {
  const auto first = glyphs.clusters.begin() + run.glyph_begin;
  const auto last = glyphs.clusters.begin() + run.glyph_end;
  std::vector<uint32_t>::const_iterator lo;
  std::vector<uint32_t>::const_iterator hi;
  if (run.rtl()) {
    // Clusters descend in visual order.
    lo = std::partition_point(first, last, [end](uint32_t c) { return c >= end; });
    hi = std::partition_point(lo, last, [start](uint32_t c) { return c >= start; });
  } else {
    lo = std::partition_point(first, last, [start](uint32_t c) { return c < start; });
    hi = std::partition_point(lo, last, [end](uint32_t c) { return c < end; });
  }
  return {static_cast<uint32_t>(lo - glyphs.clusters.begin()), static_cast<uint32_t>(hi - glyphs.clusters.begin())};
}

auto ShapedParagraph::unsafeToBreak(const Run& run, size_t pos) const -> bool {
  const auto [lo, hi] = glyphRange(run, pos, pos + 1);
  if (lo == hi) return true; // inside a cluster
  for (uint32_t i = lo; i < hi; ++i) {
    if (glyphs.flags[i] & GlyphBuffer::UNSAFE_TO_BREAK) return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------
// Glyph helpers
// ---------------------------------------------------------------------------------------------

auto StyleFontParams(const MatchedFace& face, const TextStyle& style) -> FontParams {
  const FontMode mode = face.typeface->isColor() ? FontMode::Color : style.font_mode;
  FontParams params = MakeFontParams(face, style.font_size, mode, style.variations);
  params.hinting = style.font_hinting;
  return params;
}

void PostProcessGlyphs(const ParagraphContent& content, const ShapedParagraph& shaped, const Run& run,
                       GlyphBuffer& glyphs, size_t begin, size_t end) {
  const TextStyle& style = content.styles[run.style];
  const std::string& text = content.text;
  const uint32_t invisible_glyph = run.font >= 0 ? shaped.fonts[run.font].shaping->spaceGlyph() : 0;
  const bool letter_spacing = style.letter_spacing != 0.0f && !IsCursiveScript(run.script);
  const bool word_spacing = style.word_spacing != 0.0f;
  uint32_t last_cluster = NO_OFFSET;
  for (size_t i = begin; i < end; ++i) {
    const uint32_t cluster = glyphs.clusters[i];
    const auto byte = static_cast<unsigned char>(text[cluster]);
    // Only tabs and line separators matter here: skip decoding plain ASCII text.
    if (byte == '\t' || (byte < 0x80 ? (byte >= '\n' && byte <= '\r') : IsLineSeparator(CodepointAt(text, cluster)))) {
      // Tabs are resolved at layout, separators are invisible.
      glyphs.advances[i] = 0.0f;
      glyphs.ids[i] = invisible_glyph;
      glyphs.flags[i] |= GlyphBuffer::INVISIBLE;
      continue;
    }
    if (word_spacing && (byte == ' ' || (byte >= 0x80 && IsWordSeparator(CodepointAt(text, cluster))))) {
      glyphs.advances[i] += style.word_spacing;
    }
    if (letter_spacing) {
      // Once per cluster, on the glyph that ends it in visual order.
      const bool last_of_cluster = i + 1 == end || glyphs.clusters[i + 1] != cluster;
      if (last_of_cluster && cluster != last_cluster) {
        glyphs.advances[i] += style.letter_spacing;
        last_cluster = cluster;
      }
    }
  }
}

auto ShapeStandalone(std::string_view str, const ShapingFont& font, hb_language_t language, bool rtl,
                     GlyphBuffer& out) -> float {
  out.clear();
  if (str.empty()) return 0.0f;
  std::vector<ScriptRun> scripts;
  ItemizeScripts(str, scripts);
  ShapeRequest req;
  req.text = str;
  req.start = 0;
  req.end = str.size();
  req.font = &font;
  req.direction = rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR;
  req.script = scripts.empty() ? HB_SCRIPT_COMMON : scripts[0].script;
  req.language = language;
  req.use_context = false;
  GetShaper().shape(req, out);
  float w = 0.0f;
  for (float a : out.advances) {
    w += a;
  }
  return w;
}

auto HyphenOf(const ParagraphContent& content, ShapedParagraph& shaped, int32_t font) -> const FontSlot& {
  FontSlot& slot = shaped.fonts[font];
  if (!slot.hyphen_ready) {
    std::string_view hyphen = content.style.hyphen.empty() ? std::string_view("-") : content.style.hyphen;
    if (hyphen == "\xE2\x80\x90" && !slot.shaping->hasGlyph(0x2010)) {
      hyphen = "-";
    }
    slot.hyphen_width = ShapeStandalone(hyphen, *slot.shaping, nullptr, false, slot.hyphen);
    slot.hyphen_ready = true;
  }
  return slot;
}

// ---------------------------------------------------------------------------------------------
// ShapeParagraph
// ---------------------------------------------------------------------------------------------

namespace {

void ResolveStyles(const ParagraphContent& content, ShapedParagraph& out) {
  FontCollectionPrivate* fc = FontCollectionAccess::get(*content.collection);
  const std::string& para_locale = content.styles[0].locale;

  std::vector<uint32_t> first_offset(content.styles.size(), NO_OFFSET);
  for (const StyleSpan& span : content.spans) {
    first_offset[span.style] = std::min(first_offset[span.style], span.start);
  }

  out.styles.assign(content.styles.size(), {});
  out.decorated = false;
  std::vector<FontFeature> features;
  for (size_t i = 0; i < content.styles.size(); ++i) {
    const TextStyle& style = content.styles[i];
    ResolvedStyle& rs = out.styles[i];
    out.decorated |= style.decoration != TextDecoration::None;
    rs.locale = style.locale.empty() ? para_locale : style.locale;
    rs.language = LanguageFromLocale(rs.locale);
    rs.face = fc->match(style.font_families, style.font_style);
    if (rs.face) {
      rs.base_font = out.fontIndex(StyleFontParams(rs.face, style));
    }
    // Feature ranges are relative to the text of the style: make them absolute.
    features = style.features;
    const uint32_t base = first_offset[i] == NO_OFFSET ? 0 : first_offset[i];
    for (FontFeature& f : features) {
      f.start += base;
      if (f.end != NO_OFFSET) {
        f.end += base;
      }
    }
    BuildFeatures(features, style.letter_spacing != 0.0f, rs.features);
  }
}

void ShapeRuns(const ParagraphContent& content, ShapedParagraph& out) {
  Shaper& shaper = GetShaper();
  out.glyphs.clear();
  out.glyphs.reserve(content.text.size());
  for (Run& run : out.runs) {
    run.glyph_begin = static_cast<uint32_t>(out.glyphs.size());
    if (run.placeholder >= 0) {
      out.glyphs.push(0, run.start, content.placeholders[run.placeholder].width, {}, 0);
    } else if (run.font >= 0) {
      ShapeRequest req;
      req.text = content.text;
      req.start = run.start;
      req.end = run.end;
      req.font = out.fonts[run.font].shaping.get();
      req.direction = run.rtl() ? HB_DIRECTION_RTL : HB_DIRECTION_LTR;
      req.script = run.script;
      req.language = out.styles[run.style].language;
      req.features = out.styles[run.style].features;
      shaper.shape(req, out.glyphs);
      PostProcessGlyphs(content, out, run, out.glyphs, run.glyph_begin, out.glyphs.size());
    }
    run.glyph_end = static_cast<uint32_t>(out.glyphs.size());
  }
}

void ComputePrefix(const ParagraphContent& content, ShapedParagraph& out) {
  const std::string& text = content.text;
  const size_t n = text.size();
  // The advance of byte i is accumulated at prefix[i + 1], then turned into prefix sums in place.
  out.prefix.assign(n + 1, 0.0);
  const std::span<double> advance(out.prefix.data() + 1, n);
  std::vector<std::pair<uint32_t, float>>& clusters = threadScratch<ShapingScratch>().clusters;
  for (const Run& run : out.runs) {
    AccumulateGraphemeAdvances(out, run, clusters, advance);
    for (size_t p = run.start; p < run.end; ++p) {
      if (text[p] == '\t') {
        advance[p] = out.tab_width;
      }
    }
  }
  for (size_t i = 0; i < n; ++i) {
    out.prefix[i + 1] += out.prefix[i];
  }
}

void ComputeBreaks(const ParagraphContent& content, ShapedParagraph& out) {
  const std::string& text = content.text;
  const TextAnalysis& analysis = out.analysis;
  const size_t n = text.size();

  // Dictionary hyphenation points, sorted.
  std::vector<uint32_t> hyphen_points;
  if (content.style.hyphenator) {
    std::vector<size_t> offsets;
    SpanCursor styles(content.spans);
    size_t ws = 0;
    for (size_t p = 1; p <= n; ++p) {
      if (!analysis.isWordBoundary(p)) continue;
      if (p - ws >= 5 && IsLetterOrDigit(CodepointAt(text, ws))) {
        offsets.clear();
        content.style.hyphenator(std::string_view(text).substr(ws, p - ws), out.styles[styles.styleAt(ws)].locale,
                                 offsets);
        for (size_t o : offsets) {
          if (o > 0 && o < p - ws && analysis.isGraphemeStart(ws + o)) {
            hyphen_points.push_back(static_cast<uint32_t>(ws + o));
          }
        }
      }
      ws = p;
    }
    std::sort(hyphen_points.begin(), hyphen_points.end());
    hyphen_points.erase(std::unique(hyphen_points.begin(), hyphen_points.end()), hyphen_points.end());
  }

  auto hyphen_width = [&](size_t pos) -> float {
    const int32_t ri = out.runAt(pos > 0 ? pos - 1 : 0);
    if (ri < 0 || out.runs[ri].font < 0) return 0.0f;
    return HyphenOf(content, out, out.runs[ri].font).hyphen_width;
  };
  // Where the content before the last opportunity ended. The opportunities come in order, so
  // the white space before one is only walked back to the one before it: walking to the start
  // of the text each time is quadratic in a run of line feeds.
  size_t trimmed_pos = 0, trimmed_end = 0;
  auto push = [&](size_t pos, BreakKind kind) {
    BreakOpportunity b;
    b.pos = static_cast<uint32_t>(pos);
    size_t content_end;
    if (pos >= trimmed_pos) {
      content_end = analysis.trimTrailingWhitespace(trimmed_pos, pos);
      if (content_end == trimmed_pos) {
        content_end = trimmed_end; // nothing but white space since then
      }
    } else {
      content_end = analysis.trimTrailingWhitespace(0, pos);
    }
    trimmed_pos = pos;
    trimmed_end = content_end;
    b.content_end = static_cast<uint32_t>(content_end);
    b.kind = kind;
    if (kind == BreakKind::Hyphen) {
      b.extra_width = hyphen_width(pos);
    }
    out.breaks.push_back(b);
  };

  out.breaks.clear();
  size_t hp = 0;
  for (size_t p = 1; p <= n; ++p) {
    const LineBreak lb = analysis.lineBreak(p);
    const bool dictionary = hp < hyphen_points.size() && hyphen_points[hp] == p;
    if (dictionary) {
      ++hp;
    }
    if (lb == LineBreak::Mandatory) {
      push(p, BreakKind::Mandatory);
    } else if (lb == LineBreak::Allowed) {
      push(p, CodepointBefore(text, p) == 0x00AD ? BreakKind::Hyphen : BreakKind::Allowed);
    } else if (dictionary) {
      push(p, BreakKind::Hyphen);
    }
  }
}

void ComputeIntrinsicWidths(ShapedParagraph& out) {
  out.min_intrinsic = 0.0f;
  out.max_intrinsic = 0.0f;
  uint32_t prev = 0;
  uint32_t line_start = 0;
  for (const BreakOpportunity& b : out.breaks) {
    const auto width = [&](uint32_t start) {
      return b.content_end > start ? out.advance(start, b.content_end) : 0.0f;
    };
    out.min_intrinsic = std::max(out.min_intrinsic, width(prev));
    prev = b.pos;
    if (b.kind == BreakKind::Mandatory) {
      out.max_intrinsic = std::max(out.max_intrinsic, width(line_start));
      line_start = b.pos;
    }
  }
}

void ComputeStrut(const ParagraphContent& content, ShapedParagraph& out) {
  out.strut = {};
  const StrutStyle& strut = content.style.strut;
  if (!strut.enabled) return;
  MatchedFace face = FontCollectionAccess::get(*content.collection)
                         ->match(strut.font_families, content.styles[0].font_style);
  if (!face) return;
  const FontExtents e = GetShaper().font(MakeFontParams(face, strut.font_size, FontMode::Grayscale, {}))->extents();
  out.strut.enabled = true;
  // As for a line of text: see computeLineMetrics.
  const float above = content.style.half_leading ? e.line_gap * 0.5f : 0.0f;
  out.strut.ascent = e.ascent + above;
  out.strut.descent = e.descent + e.line_gap - above;
  if (strut.height > 0.0f) {
    const float leading = strut.height * strut.font_size - (e.ascent + e.descent);
    out.strut.ascent = e.ascent + leading * 0.5f;
    out.strut.descent = e.descent + leading * 0.5f;
  }
}

} // namespace

void ShapeParagraph(const ParagraphContent& content, ShapedParagraph& out) {
  out.text = content.text;
  const std::string& text = out.text;
  const ParagraphStyle& ps = content.style;

  out.fonts.clear();
  out.runs.clear();
  ResolveStyles(content, out);

  out.analysis.analyze(text, content.styles[0].locale);
  out.bidi.analyze(text, BidiBaseLevel(ps.direction));
  ShapingScratch& scratch = threadScratch<ShapingScratch>();
  ItemizeScripts(text, scratch.scripts);
  Itemizer(content, out, scratch).run(scratch.scripts);
  ShapeRuns(content, out);

  if (ps.tab_width > 0.0f) {
    out.tab_width = ps.tab_width;
  } else {
    const int32_t base = out.styles.empty() ? -1 : out.styles[0].base_font;
    const float space = base >= 0 ? out.fonts[base].shaping->spaceAdvance() : content.styles[0].font_size * 0.25f;
    out.tab_width = std::max(space * 8.0f, 1.0f);
  }

  ComputePrefix(content, out);
  ComputeBreaks(content, out);
  ComputeIntrinsicWidths(out);
  ComputeStrut(content, out);
}

} // namespace regfx::text
