#include "shaper.hpp"

#include <ftmgr_internal.hpp>
#include <hb-ot.h>

#include <algorithm>
#include <bit>
#include <cmath>

namespace regfx::text {

auto ParamsFromFont(const Font& font) -> FontParams {
  FontParams p;
  p.typeface = font.face;
  p.size = font.size;
  p.mode = font.mode;
  p.hinting = font.hinting;
  p.embolden = font.embolden;
  p.skew_x = font.skew_x;
  p.axes.assign(font.axes.begin(), font.axes.end());
  // Optical sizing is automatic unless the axis is set, as it is for the rasterized glyphs.
  if (const FtTypeface* ft = AsFtTypeface(font.face.get())) {
    if (const float opsz = ft->autoOpticalSize(p.axes, p.size); opsz > 0.0f) {
      p.axes.emplace_back(CreateAxisTag("opsz"), opsz);
    }
  }
  return p;
}

// ---------------------------------------------------------------------------------------------
// ShapingFont
// ---------------------------------------------------------------------------------------------

namespace {

auto ToPixels(hb_position_t v) -> float {
  return static_cast<float>(v) / HB_SCALE;
}

auto ReadExtents(hb_font_t* font, float size) -> FontExtents {
  FontExtents e;
  hb_font_extents_t fe {};
  if (hb_font_get_h_extents(font, &fe)) {
    e.ascent = ToPixels(fe.ascender);
    e.descent = ToPixels(-fe.descender);
    e.line_gap = ToPixels(fe.line_gap);
  }
  if (e.ascent + e.descent <= 0.0f) {
    e.ascent = size * 0.8f;
    e.descent = size * 0.2f;
  }
  auto metric = [font](hb_ot_metrics_tag_t tag) {
    hb_position_t v = 0;
    hb_ot_metrics_get_position_with_fallback(font, tag, &v);
    return ToPixels(v);
  };
  e.underline_position = -metric(HB_OT_METRICS_TAG_UNDERLINE_OFFSET);
  e.underline_thickness = metric(HB_OT_METRICS_TAG_UNDERLINE_SIZE);
  e.strikeout_position = metric(HB_OT_METRICS_TAG_STRIKEOUT_OFFSET);
  e.strikeout_thickness = metric(HB_OT_METRICS_TAG_STRIKEOUT_SIZE);
  e.x_height = metric(HB_OT_METRICS_TAG_X_HEIGHT);
  e.cap_height = metric(HB_OT_METRICS_TAG_CAP_HEIGHT);

  // Sanity: broken fonts report zero/negative decoration metrics.
  const float min_thickness = std::max(size / 18.0f, 0.5f);
  if (e.underline_thickness <= 0.0f) {
    e.underline_thickness = min_thickness;
  }
  if (e.strikeout_thickness <= 0.0f) {
    e.strikeout_thickness = e.underline_thickness;
  }
  if (e.underline_position <= 0.0f) {
    e.underline_position = size * 0.1f;
  }
  if (e.x_height <= 0.0f) {
    e.x_height = size * 0.5f;
  }
  if (e.strikeout_position <= 0.0f) {
    e.strikeout_position = e.x_height * 0.5f + e.strikeout_thickness * 0.5f;
  }
  if (e.cap_height <= 0.0f) {
    e.cap_height = size * 0.7f;
  }
  return e;
}

} // namespace

ShapingFont::ShapingFont(const FontParams& params)
    : owner_(params.typeface),
      raw_(params.typeface.get()),
      size_(params.size),
      axes_(params.axes) {
  auto* ft = AsFtTypeface(raw_);
  hb_face_t* face = ft ? ft->hbFace() : nullptr;
  font_ = hb_font_create(face ? face : hb_face_get_empty());
  const int scale = static_cast<int>(std::lround(params.size * HB_SCALE));
  hb_font_set_scale(font_, scale, scale);
  hb_font_set_ptem(font_, params.size); // optical size / AAT tracking

  if (ft && !ft->variation_axes.empty()) {
    std::vector<hb_variation_t> variations;
    variations.reserve(ft->base_axes.size() + params.axes.size());
    for (const auto& [tag, value] : ft->base_axes) {
      variations.push_back({tag, value});
    }
    for (const auto& [tag, value] : params.axes) {
      variations.push_back({tag, value});
    }
    if (!variations.empty()) {
      hb_font_set_variations(font_, variations.data(), static_cast<unsigned int>(variations.size()));
    }
  }
  if (params.embolden) {
    // Same strength as FT_GlyphSlot_Embolden: 1/24 em, advances grow accordingly.
    hb_font_set_synthetic_bold(font_, 1.0f / 24.0f, 1.0f / 24.0f, false);
  }
  if (params.skew_x != 0.0f) {
    hb_font_set_synthetic_slant(font_, params.skew_x);
  }
  hb_font_make_immutable(font_);

  extents_ = ReadExtents(font_, params.size);
  for (char32_t cp = 0; cp < 128; ++cp) {
    hb_codepoint_t glyph = 0;
    if (hb_font_get_nominal_glyph(font_, cp, &glyph) && glyph != 0) {
      ascii_[cp >> 6] |= uint64_t(1) << (cp & 63);
    }
  }
  space_glyph_ = nominalGlyph(' ');
  space_advance_ = space_glyph_ != 0 ? glyphAdvance(space_glyph_) : params.size * 0.25f;
}

ShapingFont::~ShapingFont() {
  hb_font_destroy(font_);
}

auto ShapingFont::nominalGlyph(char32_t cp) const -> uint32_t {
  hb_codepoint_t glyph = 0;
  if (!hb_font_get_nominal_glyph(font_, cp, &glyph)) return 0;
  return glyph;
}

auto ShapingFont::glyphAdvance(uint32_t glyph) const -> float {
  return ToPixels(hb_font_get_glyph_h_advance(font_, glyph));
}

// ---------------------------------------------------------------------------------------------
// Shaper
// ---------------------------------------------------------------------------------------------

auto Shaper::KeyHash::operator()(const Key& key) const noexcept -> size_t {
  size_t seed = std::hash<const void*> {}(key.typeface);
  hashCombine(seed, std::bit_cast<uint32_t>(key.size));
  hashCombine(seed, key.embolden ? 1 : 0);
  hashCombine(seed, std::bit_cast<uint32_t>(key.skew_x));
  for (const auto& [tag, value] : key.axes) {
    hashCombine(seed, tag);
    hashCombine(seed, std::bit_cast<uint32_t>(value));
  }
  return seed;
}

Shaper::Shaper() {
  buffer_ = hb_buffer_create();
}

Shaper::~Shaper() {
  map_.clear();
  lru_.clear();
  hb_buffer_destroy(buffer_);
}

auto GetShaper() -> Shaper& {
  static Shaper shaper;
  return shaper;
}

auto Shaper::font(const FontParams& params) -> ShapingFontRef {
  // The render mode does not change shaping: it is not part of the key.
  Key key {params.typeface.get(), params.size, params.embolden, params.skew_x, params.axes};
  if (auto it = map_.find(key); it != map_.end()) {
    // A dead typeface whose address got reused must not resolve to its old font.
    if (!it->second->font->expired()) {
      if (it->second != lru_.begin()) {
        lru_.splice(lru_.begin(), lru_, it->second);
      }
      return lru_.front().font;
    }
    lru_.erase(it->second);
    map_.erase(it);
  }

  while (lru_.size() >= MAX_FONTS) {
    map_.erase(lru_.back().key);
    lru_.pop_back();
  }
  auto font = std::make_shared<ShapingFont>(params);
  lru_.push_front({key, font});
  map_.emplace(std::move(key), lru_.begin());
  return font;
}

void Shaper::shape(const ShapeRequest& request, GlyphBuffer& out) {
  if (request.start >= request.end || !request.font) return;

  hb_buffer_clear_contents(buffer_);
  hb_buffer_set_direction(buffer_, request.direction);
  hb_buffer_set_script(buffer_, request.script);
  hb_buffer_set_language(buffer_, request.language ? request.language : hb_language_get_default());
  hb_buffer_set_cluster_level(buffer_, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
  hb_buffer_set_replacement_codepoint(buffer_, 0xFFFD);
  hb_buffer_set_invisible_glyph(buffer_, 0);

  size_t base = 0;
  unsigned int flags = HB_BUFFER_FLAG_REMOVE_DEFAULT_IGNORABLES;
  const auto length = static_cast<int>(request.end - request.start);
  if (request.use_context) {
    hb_buffer_add_utf8(buffer_, request.text.data(), static_cast<int>(request.text.size()),
                       static_cast<unsigned int>(request.start), length);
    if (request.start == 0) {
      flags |= HB_BUFFER_FLAG_BOT;
    }
    if (request.end == request.text.size()) {
      flags |= HB_BUFFER_FLAG_EOT;
    }
  } else {
    base = request.start;
    hb_buffer_add_utf8(buffer_, request.text.data() + request.start, length, 0, length);
    flags |= HB_BUFFER_FLAG_BOT | HB_BUFFER_FLAG_EOT;
  }
  hb_buffer_set_flags(buffer_, static_cast<hb_buffer_flags_t>(flags));

  hb_shape(request.font->hb(), buffer_, request.features.data(),
           static_cast<unsigned int>(request.features.size()));

  unsigned int count = 0;
  const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(buffer_, &count);
  const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(buffer_, &count);
  out.reserve(out.size() + count);
  for (unsigned int i = 0; i < count; ++i) {
    const bool unsafe = (hb_glyph_info_get_glyph_flags(&infos[i]) & HB_GLYPH_FLAG_UNSAFE_TO_BREAK) != 0;
    out.push(infos[i].codepoint, static_cast<uint32_t>(infos[i].cluster + base), ToPixels(positions[i].x_advance),
             Point(ToPixels(positions[i].x_offset), ToPixels(-positions[i].y_offset)),
             unsafe ? GlyphBuffer::UNSAFE_TO_BREAK : 0);
  }
}

void BuildFeatures(std::span<const FontFeature> features, bool disable_optional_ligatures,
                   std::vector<hb_feature_t>& out) {
  out.clear();
  if (disable_optional_ligatures) {
    for (hb_tag_t tag : {HB_TAG('l', 'i', 'g', 'a'), HB_TAG('c', 'l', 'i', 'g'), HB_TAG('d', 'l', 'i', 'g'),
                         HB_TAG('h', 'l', 'i', 'g'), HB_TAG('c', 'a', 'l', 't')}) {
      out.push_back({tag, 0, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END});
    }
  }
  for (const FontFeature& f : features) {
    hb_feature_t hf;
    hf.tag = f.tag;
    hf.value = f.value;
    hf.start = f.start;
    hf.end = f.end == static_cast<uint32_t>(-1) ? HB_FEATURE_GLOBAL_END : f.end;
    out.push_back(hf);
  }
}

} // namespace regfx::text
