// ShapeText: single-font, single-line shaping (what Canvas::drawText uses). Immediate-mode UIs
// redraw the same strings every frame, so results live in an LRU cache keyed by a 64-bit hash:
// a hit costs one hash of the string and one comparison, without allocating.

#include "shaper.hpp"
#include "unicode.hpp"

#include <ftmgr_internal.hpp>

#include <algorithm>
#include <bit>
#include <list>
#include <string>
#include <unordered_map>

namespace regfx::text {

namespace {

struct ShapeKey {
  const Typeface* typeface = nullptr;
  float size = 0.0f;
  bool embolden = false;
  float skew_x = 0.0f;
  TextDirection direction = TextDirection::Auto;
  FontAxes axes;
  std::vector<FontFeature> features;
  std::string locale;
  std::string text;

  auto matches(const Font& font, std::string_view utf8, std::span<const FontFeature> feats, TextDirection dir,
               std::string_view loc) const -> bool {
    if (typeface != font.face.get() || size != font.size || embolden != font.embolden || skew_x != font.skew_x ||
        direction != dir || text != utf8 || locale != loc) {
      return false;
    }
    if (!std::equal(axes.begin(), axes.end(), font.axes.begin(), font.axes.end())) return false;
    return std::equal(features.begin(), features.end(), feats.begin(), feats.end(),
                      [](const FontFeature& a, const FontFeature& b) {
                        return a.tag == b.tag && a.value == b.value && a.start == b.start && a.end == b.end;
                      });
  }
};

auto HashInputs(const Font& font, std::string_view utf8, std::span<const FontFeature> features,
                TextDirection direction, std::string_view locale) -> uint64_t {
  size_t seed = std::hash<std::string_view> {}(utf8);
  hashCombine(seed, std::hash<const void*> {}(font.face.get()));
  hashCombine(seed, std::bit_cast<uint32_t>(font.size));
  hashCombine(seed, std::bit_cast<uint32_t>(font.skew_x));
  hashCombine(seed, (font.embolden ? 1u : 0u) | (static_cast<uint32_t>(direction) << 1));
  for (const auto& [tag, value] : font.axes) {
    hashCombine(seed, tag);
    hashCombine(seed, std::bit_cast<uint32_t>(value));
  }
  for (const FontFeature& f : features) {
    hashCombine(seed, f.tag);
    hashCombine(seed, f.value);
    hashCombine(seed, (static_cast<uint64_t>(f.start) << 32) | f.end);
  }
  if (!locale.empty()) {
    hashCombine(seed, std::hash<std::string_view> {}(locale));
  }
  return seed;
}

class ShapeCache {
public:
  struct Entry {
    uint64_t hash = 0;
    ShapeKey key;
    std::weak_ptr<Typeface> owner;
    ShapedText value;
  };

  auto find(uint64_t hash, const Font& font, std::string_view utf8, std::span<const FontFeature> features,
            TextDirection direction, std::string_view locale) -> const ShapedText* {
    auto it = map_.find(hash);
    if (it == map_.end()) return nullptr;
    auto node = it->second;
    if (node->owner.expired() || !node->key.matches(font, utf8, features, direction, locale)) return nullptr;
    if (node != lru_.begin()) {
      lru_.splice(lru_.begin(), lru_, node);
    }
    return &node->value;
  }

  auto insert(Entry entry) -> const ShapedText& {
    if (auto it = map_.find(entry.hash); it != map_.end()) {
      lru_.erase(it->second); // hash collision or stale entry: replace it
      map_.erase(it);
    }
    while (lru_.size() >= CAPACITY) {
      map_.erase(lru_.back().hash);
      lru_.pop_back();
    }
    lru_.push_front(std::move(entry));
    map_[lru_.front().hash] = lru_.begin();
    return lru_.front().value;
  }

private:
  static constexpr size_t CAPACITY = 1024;
  std::list<Entry> lru_;
  std::unordered_map<uint64_t, std::list<Entry>::iterator> map_;
};

auto GetShapeCache() -> ShapeCache& {
  static ShapeCache cache;
  return cache;
}

auto Shape(const Font& font, std::string_view utf8, std::span<const FontFeature> features, TextDirection direction,
           std::string_view locale) -> ShapedText {
  ShapedText result;
  const std::string text = SanitizeUtf8(utf8);
  Shaper& shaper = GetShaper();
  const ShapingFontRef shaping = shaper.font(ParamsFromFont(font));
  result.ascent = shaping->extents().ascent;
  result.descent = shaping->extents().descent;

  BidiAnalysis bidi;
  bidi.analyze(text, BidiBaseLevel(direction));
  std::vector<ScriptRun> scripts;
  ItemizeScripts(text, scripts);
  std::vector<hb_feature_t> hb_features;
  BuildFeatures(features, false, hb_features);
  const hb_language_t language = LanguageFromLocale(locale);

  GlyphBuffer glyphs;
  std::vector<BidiRun> runs;
  result.glyphs.reserve(text.size());
  result.positions.reserve(text.size());
  result.clusters.reserve(text.size());
  float x = 0.0f;
  for (const BidiParagraphInfo& para : bidi.paragraphs()) {
    bidi.visualRuns(para.start, para.end, runs);
    for (const BidiRun& run : runs) {
      const bool rtl = (run.level & 1) != 0;
      // Script runs overlapping the bidi run, visited in visual order.
      auto first = std::upper_bound(scripts.begin(), scripts.end(), run.start,
                                    [](size_t v, const ScriptRun& s) { return v < s.end; });
      auto last = first;
      while (last != scripts.end() && last->start < run.end) {
        ++last;
      }
      const auto count = last - first;
      for (std::ptrdiff_t k = 0; k < count; ++k) {
        const ScriptRun& sr = rtl ? *(last - 1 - k) : *(first + k);
        glyphs.clear();
        ShapeRequest req;
        req.text = text;
        req.start = std::max(sr.start, run.start);
        req.end = std::min(sr.end, run.end);
        req.font = shaping.get();
        req.direction = rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR;
        req.script = sr.script;
        req.language = language;
        req.features = hb_features;
        shaper.shape(req, glyphs);
        for (size_t i = 0; i < glyphs.size(); ++i) {
          const char32_t cp = CodepointAt(text, glyphs.clusters[i]);
          if (cp == '\t') {
            x += shaping->spaceAdvance() * 4.0f;
            continue;
          }
          if (IsLineSeparator(cp)) continue;
          result.glyphs.push_back(glyphs.ids[i]);
          result.positions.push_back({x + glyphs.offsets[i].x, glyphs.offsets[i].y});
          result.clusters.push_back(glyphs.clusters[i]);
          x += glyphs.advances[i];
        }
      }
    }
  }
  result.width = x;
  return result;
}

} // namespace

auto ShapeTextCached(const Font& font, std::string_view utf8, std::span<const FontFeature> features,
                     TextDirection direction, std::string_view locale) -> const ShapedText& {
  static const ShapedText EMPTY;
  if (!font || utf8.empty()) return EMPTY;
  ShapeCache& cache = GetShapeCache();
  const uint64_t hash = HashInputs(font, utf8, features, direction, locale);
  if (const ShapedText* hit = cache.find(hash, font, utf8, features, direction, locale)) return *hit;

  ShapeCache::Entry entry;
  entry.hash = hash;
  entry.key.typeface = font.face.get();
  entry.key.size = font.size;
  entry.key.embolden = font.embolden;
  entry.key.skew_x = font.skew_x;
  entry.key.direction = direction;
  entry.key.axes.assign(font.axes.begin(), font.axes.end());
  entry.key.features.assign(features.begin(), features.end());
  entry.key.locale = locale;
  entry.key.text = utf8;
  entry.owner = font.face;
  entry.value = Shape(font, utf8, features, direction, locale);
  return cache.insert(std::move(entry));
}

} // namespace regfx::text

namespace regfx {

auto ShapeText(FontManager* manager, const Font& font, std::string_view utf8, std::span<const FontFeature> features,
               TextDirection direction, std::string_view locale) -> ShapedText {
  (void)manager;
  return text::ShapeTextCached(font, utf8, features, direction, locale);
}

} // namespace regfx
