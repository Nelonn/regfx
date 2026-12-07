// Stage 3: lines for a width. Line ranges come from LineBreaker; each line is cut into visual
// fragments (bidi runs x font runs), glyph ranges are copied from the shaped paragraph by binary
// search (edges HarfBuzz marks unsafe are reshaped), then justified, aligned, measured and
// turned into caret boxes and paint ops. Buffers are reused across layouts.

#include "paragraph_impl.hpp"

#include <algorithm>
#include <cmath>

namespace regfx::text {

namespace {

/// A wave of `width` from x = 0: half waves from one extremum to the other, close to a sine,
/// starting at the lower one. The last one is cut at `width`, so the line needs no clip.
auto WavePath(float width, float thickness) -> Path {
  Path path;
  if (!std::isfinite(width) || !std::isfinite(thickness)) return path;
  // A line of a size no surface has (an absurd letter spacing) must not make the loop endless.
  constexpr int MOST_HALF_WAVES = 1 << 16;
  const float amplitude = std::max(thickness * 1.25f, 1.0f);
  const float half_wave = amplitude * 2.0f;
  float from = amplitude;
  path.moveTo(0.0f, from);
  for (int i = 0; i < MOST_HALF_WAVES; ++i) {
    const float x = static_cast<float>(i) * half_wave;
    if (x >= width) break;
    // Control points at thirds make x linear in the curve parameter: splitting at t cuts at x.
    const float t = std::min((width - x) / half_wave, 1.0f);
    const float rise = -2.0f * from;
    path.cubicTo(x + t * half_wave / 3.0f, from,
                 x + t * half_wave * 2.0f / 3.0f, from + rise * t * t,
                 x + t * half_wave, from + rise * t * t * (3.0f - 2.0f * t));
    from = -from;
  }
  return path;
}

} // namespace

void ParagraphLayout::clear() {
  valid = false;
  height = 0.0f;
  longest_line = 0.0f;
  exceeded = false;
  lines.clear();
  fragments.clear();
  glyphs.clear();
  positions.clear();
  boxes.clear();
  boxes_ready = false;
  metrics.clear();
  backgrounds.clear();
  decorations.clear();
}

auto ResolveAlign(TextAlign align, bool rtl) -> TextAlign {
  if (align == TextAlign::Start || align == TextAlign::Justify) return rtl ? TextAlign::Right : TextAlign::Left;
  if (align == TextAlign::End) return rtl ? TextAlign::Left : TextAlign::Right;
  return align;
}

void LayoutEngine::layout(float width, ParagraphLayout& out) {
  if (!(width >= 0.0f)) {
    width = 0.0f;
  }
  if (out.valid && out.width == width) return; // same constraints, same result
  out.clear();
  out.width = width;
  reserve(out);
  scratch_ = &threadScratch<LayoutScratch>();
  auto& breaker = scratch_->breaker;
  auto& ranges = scratch_->ranges;

  const std::string& text = content_.text;
  const ParagraphStyle& ps = content_.style;

  BreakInput input;
  input.breaks = shaped_.breaks;
  input.prefix = shaped_.prefix;
  input.analysis = &shaped_.analysis;
  input.text_size = text.size();
  input.ends_with_separator = !text.empty() && IsLineSeparator(CodepointBefore(text, text.size()));
  input.break_words = ps.break_words;
  breaker.run(ps.line_break, input, width, ranges);

  size_t visible = ranges.size();
  if (ps.max_lines > 0 && ranges.size() > ps.max_lines) {
    visible = ps.max_lines;
    out.exceeded = true;
  }

  align_width_ = width;
  placeLines(width, visible, out);

  // With no width to align in, the lines align with each other: the box is the longest of
  // them. It is only known once they are built, so they are placed a second time in it.
  if (IsInfiniteWidth(width) && out.lines.size() > 1) {
    const bool moves = std::any_of(out.lines.begin(), out.lines.end(), [&](const Line& l) {
      return ResolveAlign(ps.align, l.rtl) != TextAlign::Left && l.width < out.longest_line;
    });
    if (moves) {
      align_width_ = out.longest_line;
      const bool exceeded = out.exceeded;
      out.clear();
      out.width = width;
      out.exceeded = exceeded;
      placeLines(width, visible, out);
    }
  }

  out.metrics.reserve(out.lines.size());
  for (size_t i = 0; i < out.lines.size(); ++i) {
    const Line& l = out.lines[i];
    LineMetrics m;
    m.range = {l.start, l.end};
    m.range_no_whitespace = {l.start, l.content_end};
    m.hard_break = l.hard_break;
    m.ascent = l.ascent;
    m.descent = l.descent;
    m.height = l.ascent + l.descent;
    m.width = l.width;
    m.left = l.left;
    m.top = l.top;
    m.baseline = l.baseline;
    m.line_number = i;
    out.metrics.push_back(m);
  }
  out.boxes_ready = boxesWithLines();
  out.valid = true;
}

void LayoutEngine::reserve(ParagraphLayout& out) const {
  // About what the lines take of the shaped text (a hyphen or an ellipsis adds a little):
  // grown once rather than doubled up from nothing.
  const size_t glyphs = shaped_.glyphs.size() + 4;
  out.glyphs.reserve(glyphs);
  out.positions.reserve(glyphs);
  out.fragments.reserve(shaped_.runs.size() + 2);
  if (boxesWithLines()) {
    out.boxes.reserve(glyphs + shaped_.runs.size());
  }
}

void LayoutEngine::computeAllBoxes(ParagraphLayout& out) {
  scratch_ = &threadScratch<LayoutScratch>();
  out.boxes.clear();
  out.boxes.reserve(out.glyphs.size() + out.fragments.size());
  for (Fragment& f : out.fragments) {
    computeBoxes(f, out);
  }
  out.boxes_ready = true;
}

void LayoutEngine::placeLines(float width, size_t visible, ParagraphLayout& out) {
  auto& ranges = scratch_->ranges;
  const ParagraphStyle& ps = content_.style;
  out.lines.reserve(visible);
  float y = 0.0f;
  for (size_t i = 0; i < visible; ++i) {
    LineRange r = ranges[i];
    const bool last_visible = i + 1 == visible;
    const auto content_width = [&] {
      return shaped_.advance(r.start, shaped_.analysis.trimTrailingWhitespace(r.start, r.end));
    };
    const bool ellipsize = !ps.ellipsis.empty() && ps.max_lines > 0 && last_visible &&
                           (out.exceeded || content_width() > width + LAYOUT_EPSILON);
    if (ellipsize) {
      // The line breaker ended this line at a word boundary because the text went on to lines
      // that are not shown. An ellipsized line is cut wherever the room ends instead, so give
      // it everything up to the next hard break and let appendEllipsis() cut it by graphemes;
      // otherwise whole words disappear that would partly fit.
      for (size_t j = i; j + 1 < ranges.size() && ranges[j].kind != BreakKind::Mandatory; ++j) {
        r.end = ranges[j + 1].end;
        r.kind = ranges[j + 1].kind;
      }
    }
    Line line;
    buildLine(r, ellipsize, width, out, line);
    const bool last_in_paragraph = line.hard_break || i + 1 == ranges.size() || ellipsize;
    positionLine(line, width, ps.align == TextAlign::Justify && !last_in_paragraph, out);
    computeLineMetrics(line, i == 0, last_visible, out);
    line.top = y;
    line.baseline = y + line.ascent;
    y += line.ascent + line.descent;
    if (line.ends_paragraph && !last_visible) {
      y += ps.paragraph_spacing;
    }
    out.longest_line = std::max(out.longest_line, line.width);
    finishLine(line, out);
    out.lines.push_back(line);
  }
  out.height = y;
}

// ---------------------------------------------------------------------------------------------
// Line construction
// ---------------------------------------------------------------------------------------------

void LayoutEngine::buildLine(const LineRange& range, bool ellipsize, float width, ParagraphLayout& out, Line& line) {
  const std::string& text = content_.text;
  line.start = range.start;
  line.end = range.end;
  size_t text_end = range.end;
  while (text_end > range.start) {
    size_t i = text_end;
    if (!IsLineSeparator(DecodeUtf8Before(text, i))) break;
    text_end = i;
    line.hard_break = true;
  }
  line.text_end = static_cast<uint32_t>(text_end);
  line.ends_paragraph = line.hard_break && range.end > text_end && CodepointAt(text, text_end) != 0x2028;
  line.content_end = static_cast<uint32_t>(shaped_.analysis.trimTrailingWhitespace(range.start, text_end));
  line.rtl = (shaped_.bidi.baseLevelAt(std::min<size_t>(range.start, text.empty() ? 0 : text.size() - 1)) & 1) != 0;
  line.fragment_begin = static_cast<uint32_t>(out.fragments.size());
  line.glyph_begin = static_cast<uint32_t>(out.glyphs.size());

  collectFragments(line, range.kind == BreakKind::Hyphen, out);
  if (ellipsize) {
    appendEllipsis(line, width, out);
  }

  line.fragment_end = static_cast<uint32_t>(out.fragments.size());
  line.glyph_end = static_cast<uint32_t>(out.glyphs.size());
}

void LayoutEngine::appendGlyphs(const Run& run, size_t start, size_t end, ParagraphLayout& out) {
  auto& reshaped = scratch_->reshaped;
  const bool reshape = run.placeholder < 0 && run.font >= 0 &&
                       ((start != run.start && shaped_.unsafeToBreak(run, start)) ||
                        (end != run.end && shaped_.unsafeToBreak(run, end)));
  if (!reshape) {
    const auto [lo, hi] = shaped_.glyphRange(run, start, end);
    out.glyphs.append(shaped_.glyphs, lo, hi);
    return;
  }
  // The line edge changes the shaping (a ligature or a joining form spans it).
  reshaped.clear();
  ShapeRequest req;
  req.text = content_.text;
  req.start = start;
  req.end = end;
  req.font = shaped_.fonts[run.font].shaping.get();
  req.direction = run.rtl() ? HB_DIRECTION_RTL : HB_DIRECTION_LTR;
  req.script = run.script;
  req.language = shaped_.styles[run.style].language;
  req.features = shaped_.styles[run.style].features;
  req.use_context = false;
  GetShaper().shape(req, reshaped);
  PostProcessGlyphs(content_, shaped_, run, reshaped, 0, reshaped.size());
  out.glyphs.append(reshaped, 0, reshaped.size());
}

void LayoutEngine::appendHyphen(int32_t font, uint32_t cluster, ParagraphLayout& out) {
  const GlyphBuffer& hyphen = HyphenOf(content_, shaped_, font).hyphen;
  for (size_t i = 0; i < hyphen.size(); ++i) {
    // The hyphen belongs to the last grapheme of the line for hit testing.
    out.glyphs.push(hyphen.ids[i], cluster, hyphen.advances[i], hyphen.offsets[i], 0);
  }
}

void LayoutEngine::collectFragments(Line& line, bool hyphenate, ParagraphLayout& out) {
  auto& bidi_runs = scratch_->bidi_runs;
  auto& run_ids = scratch_->run_ids;
  if (line.start >= line.text_end) return;
  const auto& runs = shaped_.runs;
  shaped_.bidi.visualRuns(line.start, line.text_end, bidi_runs);
  for (const BidiRun& vr : bidi_runs) {
    const int32_t first = shaped_.runAt(vr.start);
    if (first < 0) continue;
    run_ids.clear();
    for (auto r = static_cast<size_t>(first); r < runs.size() && runs[r].start < vr.end; ++r) {
      if (runs[r].end > vr.start) {
        run_ids.push_back(static_cast<int32_t>(r));
      }
    }
    if (vr.level & 1) {
      std::reverse(run_ids.begin(), run_ids.end());
    }

    for (int32_t r : run_ids) {
      const Run& run = runs[r];
      const uint32_t s = std::max<uint32_t>(static_cast<uint32_t>(vr.start), run.start);
      const uint32_t e = std::min<uint32_t>(static_cast<uint32_t>(vr.end), run.end);
      if (s >= e) continue;
      Fragment f;
      f.style = run.style;
      f.font = run.font;
      f.placeholder = run.placeholder;
      f.start = s;
      f.end = e;
      f.rtl = (vr.level & 1) != 0;
      f.script = run.script;
      f.baseline_shift = content_.styles[run.style].baseline_shift;

      // Glue the hyphen after the last logical character of the line.
      const bool hyphen_here = hyphenate && !line.hyphenated && e == line.text_end && run.font >= 0;
      const auto hyphen_cluster = static_cast<uint32_t>(std::max<size_t>(s, shaped_.analysis.prevGrapheme(e)));
      f.glyph_begin = static_cast<uint32_t>(out.glyphs.size());
      if (hyphen_here && f.rtl) {
        appendHyphen(run.font, hyphen_cluster, out);
      }
      appendGlyphs(run, s, e, out);
      if (hyphen_here && !f.rtl) {
        appendHyphen(run.font, hyphen_cluster, out);
      }
      f.glyph_end = static_cast<uint32_t>(out.glyphs.size());
      line.hyphenated |= hyphen_here;
      out.fragments.push_back(f);
    }
  }
}

void LayoutEngine::appendEllipsis(Line& line, float width, ParagraphLayout& out) {
  auto& ellipsis = scratch_->ellipsis;
  const ParagraphStyle& ps = content_.style;
  const uint32_t start = line.start;
  const size_t pos = line.content_end > start ? line.content_end - 1 : start;
  const int32_t ri = shaped_.runAt(pos);
  const uint32_t style = ri >= 0 ? shaped_.runs[ri].style : 0;
  const TextStyle& ts = content_.styles[style];
  int32_t font = ri >= 0 && shaped_.runs[ri].font >= 0 ? shaped_.runs[ri].font : shaped_.styles[style].base_font;
  if (font < 0) return;

  // "…" is missing from some fonts: take it from a fallback font then.
  if (ps.ellipsis.find("\xE2\x80\xA6") != std::string::npos && !shaped_.fonts[font].shaping->hasGlyph(0x2026)) {
    MatchedFace face = FontCollectionAccess::get(*content_.collection)
                           ->matchChar(0x2026, ts.font_families, ts.font_style, shaped_.styles[style].locale, false);
    if (face) {
      font = shaped_.fontIndex(StyleFontParams(face, ts));
    }
  }
  const float ellipsis_width =
      ShapeStandalone(ps.ellipsis, *shaped_.fonts[font].shaping, shaped_.styles[style].language, line.rtl, ellipsis);

  // Cut graphemes from the logical end until text + ellipsis fit.
  const float target = IsInfiniteWidth(width) ? std::numeric_limits<float>::max() : width - ellipsis_width;
  const TextAnalysis& a = shaped_.analysis;
  size_t cut = line.content_end;
  if (cut > start && shaped_.advance(start, cut) > target + LAYOUT_EPSILON) {
    // The line may be a whole paragraph: find the last byte that still fits by bisection
    // (advances only grow along the text), then step back to a grapheme boundary below.
    size_t lo = start;
    size_t hi = cut;
    while (lo < hi) {
      const size_t mid = lo + (hi - lo + 1) / 2;
      if (shaped_.advance(start, mid) > target + LAYOUT_EPSILON) {
        hi = mid - 1;
      } else {
        lo = mid;
      }
    }
    // One grapheme past the fit: the loop takes it off again and lands on a boundary.
    cut = std::min<size_t>(cut, lo + 1);
    // (Not byte by byte: prevGrapheme walks a whole cluster, and one of a million combining
    // marks made that quadratic.)
    if (cut < line.content_end && a.prevGrapheme(cut + 1) != cut) {
      cut = std::min<size_t>(a.nextGrapheme(cut), line.content_end);
    }
  }
  while (cut > start && shaped_.advance(start, a.trimTrailingWhitespace(start, cut)) > target + LAYOUT_EPSILON) {
    cut = std::max<size_t>(start, a.prevGrapheme(cut));
  }
  cut = a.trimTrailingWhitespace(start, cut);
  line.text_end = static_cast<uint32_t>(cut);
  line.content_end = static_cast<uint32_t>(cut);
  line.hard_break = false;
  line.ends_paragraph = false;
  line.hyphenated = false;

  out.fragments.resize(line.fragment_begin);
  out.glyphs.truncate(line.glyph_begin);
  collectFragments(line, false, out);

  Fragment ef;
  ef.ellipsis = true;
  ef.style = style;
  ef.font = font;
  ef.start = static_cast<uint32_t>(cut);
  ef.end = static_cast<uint32_t>(cut);
  ef.rtl = line.rtl;
  ef.baseline_shift = ts.baseline_shift;
  ef.glyph_begin = static_cast<uint32_t>(out.glyphs.size());
  for (size_t i = 0; i < ellipsis.size(); ++i) {
    out.glyphs.push(ellipsis.ids[i], static_cast<uint32_t>(cut), ellipsis.advances[i], ellipsis.offsets[i], 0);
  }
  ef.glyph_end = static_cast<uint32_t>(out.glyphs.size());
  // The ellipsis sits at the paragraph's end side.
  if (ef.rtl) {
    out.fragments.insert(out.fragments.begin() + line.fragment_begin, ef);
  } else {
    out.fragments.push_back(ef);
  }
}

// ---------------------------------------------------------------------------------------------
// Positioning
// ---------------------------------------------------------------------------------------------

void LayoutEngine::positionLine(Line& line, float width, bool justify, ParagraphLayout& out) {
  auto& slots = scratch_->slots;
  const std::string& text = content_.text;
  GlyphBuffer& g = out.glyphs;
  const std::span<Fragment> fragments(out.fragments.data() + line.fragment_begin, line.fragment_end - line.fragment_begin);

  float content = 0.0f;
  float trailing = 0.0f;
  auto measure_line = [&] {
    content = 0.0f;
    trailing = 0.0f;
    for (const Fragment& f : fragments) {
      const bool can_hang = !f.ellipsis && f.placeholder < 0;
      for (uint32_t i = f.glyph_begin; i < f.glyph_end; ++i) {
        if (can_hang && g.clusters[i] >= line.content_end) {
          trailing += g.advances[i];
        } else {
          content += g.advances[i];
        }
      }
    }
  };
  measure_line();

  // Whether an advance changed since measure_line: else the line measures as it did.
  bool advances_changed = false;

  // ---- justification ----
  if (justify && !IsInfiniteWidth(width) && content < width) {
    const float extra = width - content;
    slots.clear();
    for (const Fragment& f : fragments) {
      if (f.placeholder >= 0 || f.ellipsis) continue;
      for (uint32_t i = f.glyph_begin; i < f.glyph_end; ++i) {
        const uint32_t c = g.clusters[i];
        if (c >= line.content_end) continue;
        const auto byte = static_cast<unsigned char>(text[c]);
        if (byte == ' ' || (byte >= 0x80 && IsWordSeparator(CodepointAt(text, c)))) {
          slots.push_back(i);
        }
      }
    }
    if (slots.empty()) {
      // Scripts without spaces: expand between graphemes.
      for (const Fragment& f : fragments) {
        if (f.placeholder >= 0 || f.ellipsis || !IsInterCharacterJustifyScript(f.script)) continue;
        for (uint32_t i = f.glyph_begin; i < f.glyph_end; ++i) {
          const uint32_t c = g.clusters[i];
          const bool cluster_end = i + 1 == f.glyph_end || g.clusters[i + 1] != c;
          if (cluster_end && c + 1 < line.content_end) {
            slots.push_back(i);
          }
        }
      }
      if (!slots.empty()) {
        slots.pop_back(); // nothing after the last grapheme
      }
    }
    // Do not stretch absurdly (a line with a single space would look broken).
    if (!slots.empty() && extra / static_cast<float>(slots.size()) < width * 0.5f) {
      const float add = extra / static_cast<float>(slots.size());
      for (uint32_t i : slots) {
        g.advances[i] += add;
      }
      content += extra;
      advances_changed = true;
    }
  }

  // ---- tabs and x positions ----
  out.positions.resize(g.size());
  float x = 0.0f;
  for (Fragment& f : fragments) {
    f.x = x;
    float pen = 0.0f;
    const bool glyph_text = !f.ellipsis && f.placeholder < 0;
    const uint32_t space = f.font >= 0 ? shaped_.fonts[f.font].shaping->spaceGlyph() : 0;
    for (uint32_t i = f.glyph_begin; i < f.glyph_end; ++i) {
      if (glyph_text && (g.flags[i] & GlyphBuffer::INVISIBLE)) {
        if (text[g.clusters[i]] == '\t') {
          if (f.rtl) {
            g.advances[i] = shaped_.tab_width;
          } else {
            const float abs = x + pen;
            g.advances[i] = (std::floor(abs / shaped_.tab_width + LAYOUT_EPSILON) + 1.0f) * shaped_.tab_width - abs;
          }
          advances_changed = true;
        }
        f.has_invisible |= space == 0;
      }
      out.positions[i] = {x + pen + g.offsets[i].x, g.offsets[i].y - f.baseline_shift};
      pen += g.advances[i];
    }
    if (f.placeholder >= 0) {
      pen = content_.placeholders[f.placeholder].width;
    }
    f.width = pen;
    x += pen;
  }
  if (advances_changed) {
    measure_line();
  }

  // ---- alignment ----
  const TextAlign align = ResolveAlign(content_.style.align, line.rtl);

  // The box the line is aligned in: the layout width, or the longest line where there is none
  // (not known on the first pass, where each line is its own box; see layout()).
  const float avail = IsInfiniteWidth(align_width_) ? content : align_width_;
  float shift = 0.0f;
  if (align == TextAlign::Right) {
    shift = avail - content;
  }
  if (align == TextAlign::Center) {
    shift = (avail - content) * 0.5f;
  }
  // Trailing whitespace hangs: it sits after the content on the paragraph's end side.
  if (line.rtl) {
    shift -= trailing;
  }

  for (Fragment& f : fragments) {
    f.x += shift;
    if (shift != 0.0f) {
      for (uint32_t i = f.glyph_begin; i < f.glyph_end; ++i) {
        out.positions[i].x += shift;
      }
    }
    if (boxesWithLines()) {
      computeBoxes(f, out);
    }
  }
  line.width = content;
  line.left = line.rtl ? shift + trailing : shift;
}

void LayoutEngine::computeBoxes(Fragment& f, ParagraphLayout& out) {
  auto& extents = scratch_->extents;
  f.box_begin = static_cast<uint32_t>(out.boxes.size());
  f.box_end = f.box_begin;
  if (f.placeholder >= 0) {
    out.boxes.push_back({f.start, f.end, f.x, f.x + f.width});
    f.box_end = f.box_begin + 1;
    return;
  }
  if (f.ellipsis) return;

  // Visual extent of each cluster, in logical order.
  const GlyphBuffer& g = out.glyphs;
  extents.clear();
  float pen = f.x;
  for (uint32_t i = f.glyph_begin; i < f.glyph_end; ++i) {
    const float x0 = pen;
    const float x1 = pen + g.advances[i];
    pen = x1;
    const float lo = std::min(x0, x1);
    const float hi = std::max(x0, x1);
    if (!extents.empty() && extents.back().cluster == g.clusters[i]) {
      extents.back().x0 = std::min(extents.back().x0, lo);
      extents.back().x1 = std::max(extents.back().x1, hi);
    } else {
      extents.push_back({g.clusters[i], lo, hi});
    }
  }
  if (f.rtl) {
    std::reverse(extents.begin(), extents.end());
  }
  auto by_cluster = [](const LayoutScratch::ClusterExtent& a, const LayoutScratch::ClusterExtent& b) { return a.cluster < b.cluster; };
  if (!std::is_sorted(extents.begin(), extents.end(), by_cluster)) {
    std::stable_sort(extents.begin(), extents.end(), by_cluster);
    size_t w = 0;
    for (size_t r = 0; r < extents.size(); ++r) {
      if (w > 0 && extents[w - 1].cluster == extents[r].cluster) {
        extents[w - 1].x0 = std::min(extents[w - 1].x0, extents[r].x0);
        extents[w - 1].x1 = std::max(extents[w - 1].x1, extents[r].x1);
      } else {
        extents[w++] = extents[r];
      }
    }
    extents.resize(w);
  }

  // Split every cluster (ligatures) evenly between its graphemes.
  const TextAnalysis& a = shaped_.analysis;
  for (size_t k = 0; k < extents.size(); ++k) {
    const uint32_t cs = k == 0 ? f.start : extents[k].cluster;
    const uint32_t ce = k + 1 < extents.size() ? extents[k + 1].cluster : f.end;
    if (cs >= ce) continue;
    // A cluster of one byte is one grapheme: most of them, in Latin text.
    const size_t count = ce - cs == 1 ? 1 : std::max<size_t>(1, a.countGraphemes(cs + 1, ce) + 1);
    const float w = (extents[k].x1 - extents[k].x0) / static_cast<float>(count);
    uint32_t gs = cs;
    for (size_t gi = 0; gi < count; ++gi) {
      uint32_t ge = gs + 1;
      while (ge < ce && !a.isGraphemeStart(ge)) {
        ++ge;
      }
      if (gi + 1 == count) {
        ge = ce;
      }
      const float x0 = f.rtl ? extents[k].x1 - w * static_cast<float>(gi + 1) : extents[k].x0 + w * static_cast<float>(gi);
      out.boxes.push_back({gs, ge, x0, x0 + w});
      gs = ge;
    }
  }
  if (out.boxes.size() == f.box_begin && f.start < f.end) {
    out.boxes.push_back({f.start, f.end, f.x, f.x + f.width});
  }
  f.box_end = static_cast<uint32_t>(out.boxes.size());
}

void LayoutEngine::computeLineMetrics(Line& line, bool first, bool last, ParagraphLayout& out) {
  const ParagraphStyle& ps = content_.style;
  const std::span<Fragment> fragments(out.fragments.data() + line.fragment_begin, line.fragment_end - line.fragment_begin);
  float asc = 0.0f;
  float desc = 0.0f;
  float asc_tight = 0.0f;
  float desc_tight = 0.0f;
  bool any = false;

  auto add_font_metrics = [&](uint32_t style_index, int32_t font, float shift, Fragment* frag) {
    if (font < 0) return;
    const TextStyle& style = content_.styles[style_index];
    const FontExtents& e = shaped_.fonts[font].shaping->extents();
    const float content_h = e.ascent + e.descent;
    float a;
    float d;
    if (style.height > 0.0f) {
      const float target = style.height * style.font_size;
      if (ps.half_leading) {
        const float leading = target - content_h;
        a = e.ascent + leading * 0.5f;
        d = e.descent + leading * 0.5f;
      } else {
        const float k = content_h > 0 ? target / content_h : 1.0f;
        a = e.ascent * k;
        d = e.descent * k;
      }
    } else {
      // The font's own line gap is leading like any other: halved around the glyphs, or all
      // of it below them, which leaves the baseline at the ascent.
      const float above = ps.half_leading ? e.line_gap * 0.5f : 0.0f;
      a = e.ascent + above;
      d = e.descent + e.line_gap - above;
    }
    asc = std::max(asc, a + shift);
    desc = std::max(desc, d - shift);
    asc_tight = std::max(asc_tight, e.ascent + shift);
    desc_tight = std::max(desc_tight, e.descent - shift);
    any = true;
    if (frag) {
      frag->ascent = e.ascent;
      frag->descent = e.descent;
    }
  };

  for (Fragment& f : fragments) {
    if (f.placeholder < 0) {
      add_font_metrics(f.style, f.font, f.baseline_shift, &f);
    }
  }
  if (!any) {
    // Empty line: metrics of the style at that position.
    const std::string& text = content_.text;
    uint32_t s = 0;
    if (!text.empty()) {
      const size_t pos = std::min<size_t>(line.start, text.size() - 1);
      auto it = std::upper_bound(content_.spans.begin(), content_.spans.end(), pos,
                                 [](size_t v, const StyleSpan& sp) { return v < sp.start; });
      if (it != content_.spans.begin()) {
        s = (it - 1)->style;
      }
    }
    add_font_metrics(s, shaped_.styles[s].base_font, content_.styles[s].baseline_shift, nullptr);
  }

  const float text_asc = asc;
  const float text_desc = desc;
  for (Fragment& f : fragments) {
    if (f.placeholder < 0) continue;
    const PlaceholderStyle& ph = content_.placeholders[f.placeholder];
    float a = 0.0f;
    switch (ph.alignment) {
      case PlaceholderAlignment::Baseline: a = ph.baseline_offset; break;
      case PlaceholderAlignment::AboveBaseline: a = ph.height; break;
      case PlaceholderAlignment::BelowBaseline: a = 0.0f; break;
      case PlaceholderAlignment::Top: a = text_asc; break;
      case PlaceholderAlignment::Bottom: a = ph.height - text_desc; break;
      case PlaceholderAlignment::Middle: a = ph.height * 0.5f + (text_asc - text_desc) * 0.5f; break;
    }
    const float d = ph.height - a;
    f.placeholder_top = -a;
    f.ascent = a;
    f.descent = d;
    asc = std::max(asc, a);
    desc = std::max(desc, d);
    asc_tight = std::max(asc_tight, a);
    desc_tight = std::max(desc_tight, d);
  }

  if (shaped_.strut.enabled) {
    if (ps.strut.force_height) {
      asc = shaped_.strut.ascent;
      desc = shaped_.strut.descent;
    } else {
      asc = std::max(asc, shaped_.strut.ascent);
      desc = std::max(desc, shaped_.strut.descent);
    }
  }

  if (first && ps.trim_leading_top) {
    asc = std::min(asc, asc_tight);
  }
  if (last && ps.trim_leading_bottom) {
    desc = std::min(desc, desc_tight);
  }
  line.ascent = asc;
  line.descent = desc;
}

// ---------------------------------------------------------------------------------------------
// Paint ops
// ---------------------------------------------------------------------------------------------

void LayoutEngine::finishLine(const Line& line, ParagraphLayout& out) {
  // Glyph origins become paragraph coordinates: paint and visitGlyphRuns use them as they are.
  for (uint32_t i = line.glyph_begin; i < line.glyph_end; ++i) {
    out.positions[i].y += line.baseline;
  }

  const size_t first_background = out.backgrounds.size();
  const size_t first_decoration = out.decorations.size();
  for (const Fragment& f : out.fragmentsOf(line)) {
    if (f.width <= 0.0f) continue;
    const TextStyle& style = content_.styles[f.style];
    if (style.background) {
      emitBackground(line, f, first_background, out);
    }
    if (style.decoration != TextDecoration::None && f.font >= 0) {
      emitDecorations(line, f, first_decoration, out);
    }
  }
  // After the loop: fragments extend the lines of their neighbours.
  for (size_t k = first_decoration; k < out.decorations.size(); ++k) {
    DecorationOp& op = out.decorations[k];
    if (content_.styles[op.style].decoration_style == DecorationStyle::Wavy) {
      op.wave = WavePath(op.x1 - op.x0, op.thickness);
    }
  }
}

void LayoutEngine::emitBackground(const Line& line, const Fragment& f, size_t first, ParagraphLayout& out) {
  const float top = f.placeholder >= 0 ? line.baseline + f.placeholder_top : line.baseline - f.ascent - f.baseline_shift;
  const float bottom = f.placeholder >= 0 ? top + f.ascent + f.descent : line.baseline + f.descent - f.baseline_shift;
  const Rect rect {f.x, top, f.x + f.width, bottom};
  // One rectangle per span of equally styled text.
  if (out.backgrounds.size() > first) {
    BackgroundOp& prev = out.backgrounds.back();
    if (prev.style == f.style && prev.rect.min_y == rect.min_y && prev.rect.max_y == rect.max_y &&
        std::abs(prev.rect.max_x - rect.min_x) < 0.01f) {
      prev.rect.max_x = rect.max_x;
      return;
    }
  }
  out.backgrounds.push_back({rect, f.style});
}

void LayoutEngine::emitDecorations(const Line& line, const Fragment& f, size_t first, ParagraphLayout& out) {
  const TextStyle& style = content_.styles[f.style];
  const FontExtents& e = shaped_.fonts[f.font].shaping->extents();
  float x0 = f.x;
  float x1 = f.x + f.width;
  // Trailing whitespace is not decorated.
  for (const CaretBox& b : out.boxesOf(f)) {
    if (b.start < line.content_end) continue;
    if (f.rtl) {
      x0 = std::max(x0, b.x1);
    } else {
      x1 = std::min(x1, b.x0);
    }
  }
  if (x1 <= x0) return;

  auto emit = [&](float y, float thickness) {
    // Extend the line of a touching fragment with the same style: dashed and wavy patterns
    // then stay in phase across font or script changes.
    for (size_t k = out.decorations.size(); k-- > first;) {
      DecorationOp& prev = out.decorations[k];
      if (prev.style == f.style && prev.y == y && prev.thickness == thickness && std::abs(prev.x1 - x0) < 0.01f) {
        prev.x1 = x1;
        return;
      }
    }
    out.decorations.push_back({x0, x1, y, thickness, f.style});
  };
  const float base = line.baseline - f.baseline_shift;
  const float thickness = std::max(e.underline_thickness * style.decoration_thickness, 0.5f);
  if (style.decoration & TextDecoration::Underline) {
    emit(base + e.underline_position + thickness * 0.5f, thickness);
  }
  if (style.decoration & TextDecoration::Overline) {
    emit(base - e.ascent + thickness * 0.5f, thickness);
  }
  if (style.decoration & TextDecoration::LineThrough) {
    const float st = std::max(e.strikeout_thickness * style.decoration_thickness, 0.5f);
    emit(base - e.strikeout_position + st * 0.5f, st);
  }
}

} // namespace regfx::text
