#pragma once

// HarfBuzz layer: sized font instances (ShapingFont), flat glyph storage (GlyphBuffer) and the
// shaper itself. Everything here is width independent and knows nothing about paragraphs.

#include <regfx/text.hpp>

#include "unicode.hpp"

#include <hb.h>

#include <cstdint>
#include <list>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace regfx::text {

/// Positions from HarfBuzz are kept at 1/HB_SCALE pixel precision.
inline constexpr float HB_SCALE = 256.0f;

/// Everything that identifies a concrete, sized font instance.
struct FontParams {
  Arc<Typeface> typeface;
  float size = 0.0f;
  FontMode mode = FontMode::Grayscale;
  FontHinting hinting = FontHinting::None;
  bool embolden = false;
  float skew_x = 0.0f;
  FontAxes axes;

  auto operator==(const FontParams& o) const -> bool {
    return typeface == o.typeface && size == o.size && mode == o.mode && hinting == o.hinting &&
           embolden == o.embolden &&
           skew_x == o.skew_x && axes == o.axes;
  }
};

auto ParamsFromFont(const Font& font) -> FontParams;

struct FontExtents {
  float ascent = 0.0f;  // positive
  float descent = 0.0f; // positive
  float line_gap = 0.0f;
  float underline_position = 0.0f; // positive = below baseline
  float underline_thickness = 0.0f;
  float strikeout_position = 0.0f; // positive = above baseline
  float strikeout_thickness = 0.0f;
  float x_height = 0.0f;
  float cap_height = 0.0f;
};

/// Immutable sized HarfBuzz font with its metrics. It holds no strong reference to the
/// typeface (the hb_face owns the font bytes), so caches never keep typefaces alive.
class ShapingFont {
public:
  explicit ShapingFont(const FontParams& params);
  ~ShapingFont();
  ShapingFont(const ShapingFont&) = delete;
  auto operator=(const ShapingFont&) -> ShapingFont& = delete;

  auto hb() const -> hb_font_t* { return font_; }
  auto extents() const -> const FontExtents& { return extents_; }
  auto size() const -> float { return size_; }

  /// Glyph for a code point, 0 when the font lacks it.
  auto nominalGlyph(char32_t cp) const -> uint32_t;
  auto hasGlyph(char32_t cp) const -> bool {
    if (cp < 128) return (ascii_[cp >> 6] >> (cp & 63)) & 1;
    return nominalGlyph(cp) != 0;
  }
  auto glyphAdvance(uint32_t glyph) const -> float;
  /// Glyph drawn for invisible characters (tabs): the space glyph, 0 when there is none.
  auto spaceGlyph() const -> uint32_t { return space_glyph_; }
  auto spaceAdvance() const -> float { return space_advance_; }

  auto expired() const -> bool { return owner_.expired(); }

private:
  friend class Shaper;

  std::weak_ptr<Typeface> owner_;
  const Typeface* raw_ = nullptr;
  float size_ = 0.0f;
  FontAxes axes_;

  hb_font_t* font_ = nullptr;
  FontExtents extents_;
  uint32_t space_glyph_ = 0;
  float space_advance_ = 0.0f;
  uint64_t ascii_[2] = {0, 0}; // coverage bitmap of U+0000..U+007F
};

using ShapingFontRef = std::shared_ptr<const ShapingFont>;

/// Glyphs as a structure of arrays. Paragraph runs and laid out lines reference index ranges
/// into one buffer instead of owning small vectors.
struct GlyphBuffer {
  enum Flag : uint8_t {
    UNSAFE_TO_BREAK = 1 << 0,
    /// Tabs and other characters that advance but draw nothing.
    INVISIBLE = 1 << 1,
  };

  std::vector<uint32_t> ids;
  std::vector<uint32_t> clusters; // UTF-8 offsets
  std::vector<float> advances;
  std::vector<Point> offsets;     // HarfBuzz offsets, y down
  std::vector<uint8_t> flags;

  auto size() const -> size_t { return ids.size(); }
  auto empty() const -> bool { return ids.empty(); }

  void clear() {
    ids.clear();
    clusters.clear();
    advances.clear();
    offsets.clear();
    flags.clear();
  }

  void reserve(size_t n) {
    ids.reserve(n);
    clusters.reserve(n);
    advances.reserve(n);
    offsets.reserve(n);
    flags.reserve(n);
  }

  void truncate(size_t n) {
    ids.resize(n);
    clusters.resize(n);
    advances.resize(n);
    offsets.resize(n);
    flags.resize(n);
  }

  void push(uint32_t id, uint32_t cluster, float advance, Point offset, uint8_t flag) {
    ids.push_back(id);
    clusters.push_back(cluster);
    advances.push_back(advance);
    offsets.push_back(offset);
    flags.push_back(flag);
  }

  /// Appends src[begin, end).
  void append(const GlyphBuffer& src, size_t begin, size_t end) {
    ids.insert(ids.end(), src.ids.begin() + begin, src.ids.begin() + end);
    clusters.insert(clusters.end(), src.clusters.begin() + begin, src.clusters.begin() + end);
    advances.insert(advances.end(), src.advances.begin() + begin, src.advances.begin() + end);
    offsets.insert(offsets.end(), src.offsets.begin() + begin, src.offsets.begin() + end);
    flags.insert(flags.end(), src.flags.begin() + begin, src.flags.begin() + end);
  }
};

struct ShapeRequest {
  std::string_view text;  // whole text, used as shaping context
  size_t start = 0;
  size_t end = 0;
  const ShapingFont* font = nullptr;
  hb_direction_t direction = HB_DIRECTION_LTR;
  hb_script_t script = HB_SCRIPT_COMMON;
  hb_language_t language = nullptr;
  std::span<const hb_feature_t> features;
  /// Let HarfBuzz see the text around [start, end) (cross-run joining/kerning). Disabled when
  /// re-shaping line edges, where the line break interrupts the context.
  bool use_context = true;
};

/// Owns the HarfBuzz buffer and an LRU cache of sized fonts. The text stack is single-threaded
/// like the rest of regfx; use GetShaper().
class Shaper {
public:
  Shaper();
  ~Shaper();
  Shaper(const Shaper&) = delete;
  auto operator=(const Shaper&) -> Shaper& = delete;

  /// Sized font for `params` (O(1) cache lookup). The result stays valid after eviction.
  auto font(const FontParams& params) -> ShapingFontRef;

  /// Appends glyphs in visual order (reversed for RTL), clusters relative to request.text.
  void shape(const ShapeRequest& request, GlyphBuffer& out);

private:
  struct Key {
    const Typeface* typeface = nullptr;
    float size = 0.0f;
    bool embolden = false;
    float skew_x = 0.0f;
    FontAxes axes;

    auto operator==(const Key&) const -> bool = default;
  };
  struct KeyHash {
    auto operator()(const Key& key) const noexcept -> size_t;
  };
  struct Entry {
    Key key;
    std::shared_ptr<ShapingFont> font;
  };

  hb_buffer_t* buffer_ = nullptr;
  std::list<Entry> lru_; // MRU first
  std::unordered_map<Key, std::list<Entry>::iterator, KeyHash> map_;
  static constexpr size_t MAX_FONTS = 128;
};

auto GetShaper() -> Shaper&;

/// The base level BidiAnalysis::analyze takes for a text direction.
inline auto BidiBaseLevel(TextDirection direction) -> uint8_t {
  switch (direction) {
    case TextDirection::LTR: return 0;
    case TextDirection::RTL: return 1;
    default: return BIDI_LEVEL_AUTO;
  }
}

/// Converts our features to HarfBuzz ones, adding the CSS letter-spacing behaviour.
void BuildFeatures(std::span<const FontFeature> features, bool disable_optional_ligatures,
                   std::vector<hb_feature_t>& out);

/// ShapeText without copying the result: the reference stays valid until the next call.
auto ShapeTextCached(const Font& font, std::string_view utf8, std::span<const FontFeature> features,
                     TextDirection direction, std::string_view locale) -> const ShapedText&;

} // namespace regfx::text
