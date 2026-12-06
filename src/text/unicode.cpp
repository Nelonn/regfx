#include "unicode.hpp"

#include <SheenBidi/SheenBidi.h>

extern "C" {
#include <emojidef.h>
#include <graphemebreak.h>
#include <linebreak.h>
#include <wordbreak.h>
}

#include <algorithm>
#include <cctype>
#include <mutex>

namespace regfx::text {

// ---------------------------------------------------------------------------------------------
// UTF-8
// ---------------------------------------------------------------------------------------------

namespace {

/// Length of the well-formed sequence starting at p[i] (0 when malformed) and its code point.
inline auto DecodeSequence(const unsigned char* p, size_t n, size_t i, char32_t& cp) -> size_t {
  const unsigned char c = p[i];
  if (c < 0x80) {
    cp = c;
    return 1;
  }
  size_t len;
  char32_t min;
  if ((c & 0xE0) == 0xC0) {
    len = 2;
    cp = c & 0x1F;
    min = 0x80;
  } else if ((c & 0xF0) == 0xE0) {
    len = 3;
    cp = c & 0x0F;
    min = 0x800;
  } else if ((c & 0xF8) == 0xF0) {
    len = 4;
    cp = c & 0x07;
    min = 0x10000;
  } else {
    return 0;
  }
  if (i + len > n) return 0;
  for (size_t k = 1; k < len; ++k) {
    const unsigned char cc = p[i + k];
    if ((cc & 0xC0) != 0x80) return 0;
    cp = (cp << 6) | (cc & 0x3F);
  }
  if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
  return len;
}

} // namespace

auto DecodeUtf8(std::string_view s, size_t& i) -> char32_t {
  if (i >= s.size()) return REPLACEMENT_CHARACTER;
  char32_t cp;
  const size_t len = DecodeSequence(reinterpret_cast<const unsigned char*>(s.data()), s.size(), i, cp);
  if (len == 0) {
    ++i;
    return REPLACEMENT_CHARACTER;
  }
  i += len;
  return cp;
}

auto DecodeUtf8Before(std::string_view s, size_t& i) -> char32_t {
  if (i == 0) return REPLACEMENT_CHARACTER;
  const auto* p = reinterpret_cast<const unsigned char*>(s.data());
  if (p[i - 1] < 0x80) {
    --i;
    return p[i];
  }
  size_t start = i - 1;
  int back = 0;
  while (start > 0 && (p[start] & 0xC0) == 0x80 && back < 3) {
    --start;
    ++back;
  }
  size_t j = start;
  const char32_t cp = DecodeUtf8(s, j);
  if (j != i) {
    // Malformed: treat the last byte alone.
    i = i - 1;
    return REPLACEMENT_CHARACTER;
  }
  i = start;
  return cp;
}

auto CodepointAt(std::string_view s, size_t offset) -> char32_t {
  if (offset >= s.size()) return 0;
  return DecodeUtf8(s, offset);
}

auto CodepointBefore(std::string_view s, size_t offset) -> char32_t {
  if (offset == 0) return 0;
  return DecodeUtf8Before(s, offset);
}

void AppendSanitizedUtf8(std::string& out, std::string_view s, bool reserve_object_replacement) {
  const auto* p = reinterpret_cast<const unsigned char*>(s.data());
  const size_t n = s.size();
  out.reserve(out.size() + n);
  size_t clean_start = 0; // pending range of valid bytes, appended in one go
  size_t i = 0;
  while (i < n) {
    if (p[i] < 0x80) {
      ++i;
      continue;
    }
    char32_t cp;
    const size_t len = DecodeSequence(p, n, i, cp);
    if (len != 0 && !(reserve_object_replacement && cp == OBJECT_REPLACEMENT)) {
      i += len;
      continue;
    }
    out.append(s.data() + clean_start, i - clean_start);
    out.append("\xEF\xBF\xBD"); // U+FFFD
    i += len == 0 ? 1 : len;
    clean_start = i;
  }
  out.append(s.data() + clean_start, n - clean_start);
}

auto SanitizeUtf8(std::string_view s) -> std::string {
  std::string out;
  AppendSanitizedUtf8(out, s);
  return out;
}

// ---------------------------------------------------------------------------------------------
// Segmentation (libunibreak)
// ---------------------------------------------------------------------------------------------

namespace {

void InitUnibreak() {
  static std::once_flag once;
  std::call_once(once, [] {
    init_linebreak();
    init_graphemebreak();
    init_wordbreak();
  });
}

} // namespace

auto LocaleLanguage(std::string_view locale) -> std::string {
  std::string lang(locale.substr(0, locale.find_first_of("-_")));
  for (char& c : lang) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return lang;
}

void TextAnalysis::analyze(std::string_view text, std::string_view locale) {
  InitUnibreak();
  text_ = text;
  lang_ = LocaleLanguage(locale); // libunibreak tailors by language ("ja", "zh", "ko"...)
  const size_t n = text.size();
  flags_.assign(n + 1, 0);
  flags_[0] = GRAPHEME_START | WORD_BOUNDARY;
  flags_[n] |= CODEPOINT_START | GRAPHEME_START | WORD_BOUNDARY | BREAK_MANDATORY;
  words_ready_ = n == 0;
  if (n == 0) return;

  // Code point starts and white space in one decoding pass (ASCII fast path).
  const auto* p = reinterpret_cast<const unsigned char*>(text.data());
  bool ascii = true;
  for (size_t i = 0; i < n;) {
    const unsigned char c = p[i];
    if (c < 0x80) {
      flags_[i] |= CODEPOINT_START | ((c == ' ' || (c >= '\t' && c <= '\r')) ? WHITESPACE : 0);
      ++i;
      continue;
    }
    ascii = false;
    char32_t cp;
    const size_t len = DecodeSequence(p, n, i, cp);
    flags_[i] |= CODEPOINT_START | (len != 0 && IsWhitespace(cp) ? WHITESPACE : 0);
    i += len == 0 ? 1 : len;
  }

  const char* lang_ptr = lang_.empty() ? nullptr : lang_.c_str();
  std::vector<char> scratch(n);
  char* brks = scratch.data();
  const auto* utf8 = reinterpret_cast<const utf8_t*>(text.data());

  // libunibreak: brks[i] describes the position *after* byte i. The end of text is always a
  // (mandatory, for our purposes) boundary; only a real newline makes a line a hard break,
  // which the layout checks on the character itself.
  set_linebreaks_utf8(utf8, n, lang_ptr, brks);
  for (size_t i = 0; i + 1 < n; ++i) {
    if (brks[i] == LINEBREAK_MUSTBREAK) {
      flags_[i + 1] |= BREAK_MANDATORY;
    } else if (brks[i] == LINEBREAK_ALLOWBREAK) {
      flags_[i + 1] |= BREAK_ALLOWED;
    }
  }

  if (ascii) {
    // UAX #29 on ASCII: every character is a grapheme, except LF right after CR (GB3).
    for (size_t i = 1; i < n; ++i) {
      if (!(p[i] == '\n' && p[i - 1] == '\r')) {
        flags_[i] |= GRAPHEME_START;
      }
    }
  } else {
    set_graphemebreaks_utf8(utf8, n, lang_ptr, brks);
    for (size_t i = 0; i + 1 < n; ++i) {
      if (brks[i] == GRAPHEMEBREAK_BREAK) {
        flags_[i + 1] |= GRAPHEME_START;
      }
    }
  }
}

void TextAnalysis::computeWords() const {
  const size_t n = text_.size();
  std::vector<char> brks(n);
  set_wordbreaks_utf8(reinterpret_cast<const utf8_t*>(text_.data()), n, lang_.empty() ? nullptr : lang_.c_str(),
                      brks.data());
  for (size_t i = 0; i + 1 < n; ++i) {
    if (brks[i] == WORDBREAK_BREAK) {
      flags_[i + 1] |= WORD_BOUNDARY;
    }
  }
  words_ready_ = true;
}

auto TextAnalysis::nextGrapheme(size_t i) const -> size_t {
  const size_t n = size();
  if (i >= n) return n;
  ++i;
  while (i < n && !(flags_[i] & GRAPHEME_START)) {
    ++i;
  }
  return i;
}

auto TextAnalysis::prevGrapheme(size_t i) const -> size_t {
  if (i == 0) return 0;
  i = std::min(i, size()) - 1;
  while (i > 0 && !(flags_[i] & GRAPHEME_START)) {
    --i;
  }
  return i;
}

auto TextAnalysis::countGraphemes(size_t start, size_t end) const -> size_t {
  size_t count = 0;
  for (size_t i = start; i < end; ++i) {
    count += (flags_[i] & GRAPHEME_START) != 0;
  }
  return count;
}

auto TextAnalysis::trimTrailingWhitespace(size_t start, size_t end) const -> size_t {
  while (end > start) {
    size_t cp_start = end - 1;
    while (cp_start > start && !(flags_[cp_start] & CODEPOINT_START)) {
      --cp_start;
    }
    if (!(flags_[cp_start] & WHITESPACE)) break;
    end = cp_start;
  }
  return end;
}

// ---------------------------------------------------------------------------------------------
// Bidi (SheenBidi)
// ---------------------------------------------------------------------------------------------

BidiAnalysis::~BidiAnalysis() {
  release();
}

void BidiAnalysis::release() {
  for (void* p : sb_paragraphs_) {
    if (p) {
      SBParagraphRelease(static_cast<SBParagraphRef>(p));
    }
  }
  sb_paragraphs_.clear();
  if (sb_algorithm_) {
    SBAlgorithmRelease(static_cast<SBAlgorithmRef>(sb_algorithm_));
    sb_algorithm_ = nullptr;
  }
}

namespace {

/// Every character that can produce an odd embedding level (strong R/AL letters, RLE/RLO/RLI,
/// RLM, ALM) is at or above U+0590, whose UTF-8 lead bytes are >= 0xD6.
auto MayContainRtl(std::string_view text) -> bool {
  for (unsigned char c : text) {
    if (c >= 0xD6) return true;
  }
  return false;
}

} // namespace

void BidiAnalysis::analyze(std::string_view text, uint8_t base_level) {
  release();
  levels_.assign(text.size(), 0);
  paragraphs_.clear();
  all_ltr_ = true;
  if (text.empty() || (base_level != 1 && !MayContainRtl(text))) {
    // Pure LTR text: every level is 0, no need to run UAX #9.
    paragraphs_.push_back({0, text.size(), 0});
    sb_paragraphs_.push_back(nullptr);
    return;
  }

  SBCodepointSequence seq {SBStringEncodingUTF8, text.data(), text.size()};
  auto algorithm = SBAlgorithmCreate(&seq);
  sb_algorithm_ = const_cast<void*>(static_cast<const void*>(algorithm));
  if (!algorithm) {
    paragraphs_.push_back({0, text.size(), 0});
    sb_paragraphs_.push_back(nullptr);
    return;
  }

  const SBLevel sb_base = base_level == 1 ? 1 : (base_level == 0 ? 0 : SBLevelDefaultLTR);
  size_t offset = 0;
  while (offset < text.size()) {
    SBParagraphRef paragraph = SBAlgorithmCreateParagraph(algorithm, offset, text.size() - offset, sb_base);
    if (!paragraph) break;
    const size_t length = SBParagraphGetLength(paragraph);
    const SBLevel* levels = SBParagraphGetLevelsPtr(paragraph);
    const uint8_t para_level = SBParagraphGetBaseLevel(paragraph);
    uint8_t any = para_level;
    for (size_t i = 0; i < length; ++i) {
      levels_[offset + i] = levels[i];
      any |= levels[i];
    }
    if (any & 1) {
      all_ltr_ = false;
    }
    paragraphs_.push_back({offset, offset + length, para_level});
    sb_paragraphs_.push_back(const_cast<void*>(static_cast<const void*>(paragraph)));
    if (length == 0) break;
    offset += length;
  }
  if (paragraphs_.empty()) {
    paragraphs_.push_back({0, text.size(), 0});
    sb_paragraphs_.push_back(nullptr);
  }
}

auto BidiAnalysis::paragraphAt(size_t offset) const -> size_t {
  auto it = std::upper_bound(paragraphs_.begin(), paragraphs_.end(), offset,
                             [](size_t v, const BidiParagraphInfo& p) { return v < p.end; });
  if (it == paragraphs_.end()) return paragraphs_.empty() ? 0 : paragraphs_.size() - 1;
  return static_cast<size_t>(it - paragraphs_.begin());
}

auto BidiAnalysis::baseLevelAt(size_t offset) const -> uint8_t {
  if (paragraphs_.empty()) return 0;
  return paragraphs_[paragraphAt(offset)].base_level;
}

void BidiAnalysis::visualRuns(size_t start, size_t end, std::vector<BidiRun>& out) const {
  out.clear();
  if (start >= end) return;
  const size_t pi = paragraphAt(start);
  auto* paragraph = pi < sb_paragraphs_.size() ? static_cast<SBParagraphRef>(sb_paragraphs_[pi]) : nullptr;
  const uint8_t base = paragraphs_.empty() ? uint8_t(0) : paragraphs_[pi].base_level;
  if (all_ltr_ || !paragraph) {
    out.push_back({start, end, base});
    return;
  }
  // Lines never cross paragraphs (paragraph separators are mandatory breaks).
  end = std::min(end, paragraphs_[pi].end);
  SBLineRef line = SBParagraphCreateLine(paragraph, start, end - start);
  if (!line) {
    out.push_back({start, end, base});
    return;
  }
  const SBUInteger count = SBLineGetRunCount(line);
  const SBRun* sb_runs = SBLineGetRunsPtr(line);
  out.reserve(count);
  for (SBUInteger i = 0; i < count; ++i) {
    out.push_back({sb_runs[i].offset, sb_runs[i].offset + sb_runs[i].length, sb_runs[i].level});
  }
  SBLineRelease(line);
}

// ---------------------------------------------------------------------------------------------
// Scripts (SheenBidi script locator, UAX #24)
// ---------------------------------------------------------------------------------------------

void ItemizeScripts(std::string_view text, std::vector<ScriptRun>& out) {
  out.clear();
  if (text.empty()) return;
  SBCodepointSequence seq {SBStringEncodingUTF8, text.data(), text.size()};
  SBScriptLocatorRef locator = SBScriptLocatorCreate();
  if (!locator) {
    out.push_back({0, text.size(), HB_SCRIPT_COMMON});
    return;
  }
  SBScriptLocatorLoadCodepoints(locator, &seq);
  const SBScriptAgent* agent = SBScriptLocatorGetAgent(locator);
  while (SBScriptLocatorMoveNext(locator)) {
    hb_script_t script = HB_SCRIPT_COMMON;
    SBUInt32 tag = SBScriptGetUnicodeTag(agent->script);
    if (tag != 0) {
      script = hb_script_from_iso15924_tag(tag);
      if (script == HB_SCRIPT_INVALID || script == HB_SCRIPT_UNKNOWN) {
        script = HB_SCRIPT_COMMON;
      }
    }
    if (!out.empty() && out.back().script == script && out.back().end == agent->offset) {
      out.back().end = agent->offset + agent->length;
    } else {
      out.push_back({agent->offset, agent->offset + agent->length, script});
    }
  }
  SBScriptLocatorRelease(locator);
  if (out.empty()) {
    out.push_back({0, text.size(), HB_SCRIPT_COMMON});
  }
}

auto IsCursiveScript(hb_script_t script) -> bool {
  switch (script) {
    case HB_SCRIPT_ARABIC:
    case HB_SCRIPT_SYRIAC:
    case HB_SCRIPT_NKO:
    case HB_SCRIPT_MONGOLIAN:
    case HB_SCRIPT_MANDAIC:
    case HB_SCRIPT_MANICHAEAN:
    case HB_SCRIPT_PSALTER_PAHLAVI:
    case HB_SCRIPT_ADLAM:
    case HB_SCRIPT_HANIFI_ROHINGYA:
    case HB_SCRIPT_SOGDIAN:
    case HB_SCRIPT_PHAGS_PA:
    case HB_SCRIPT_DEVANAGARI: // headline (shirorekha) joins letters
    case HB_SCRIPT_BENGALI:
    case HB_SCRIPT_GURMUKHI:
      return true;
    default:
      return false;
  }
}

auto IsInterCharacterJustifyScript(hb_script_t script) -> bool {
  switch (script) {
    case HB_SCRIPT_HAN:
    case HB_SCRIPT_HIRAGANA:
    case HB_SCRIPT_KATAKANA:
    case HB_SCRIPT_BOPOMOFO:
    case HB_SCRIPT_YI:
    case HB_SCRIPT_THAI:
    case HB_SCRIPT_LAO:
    case HB_SCRIPT_KHMER:
    case HB_SCRIPT_MYANMAR:
    case HB_SCRIPT_TIBETAN:
      return true;
    default:
      return false;
  }
}

// ---------------------------------------------------------------------------------------------
// Character properties
// ---------------------------------------------------------------------------------------------

static auto GeneralCategory(char32_t cp) -> hb_unicode_general_category_t {
  static hb_unicode_funcs_t* const funcs = hb_unicode_funcs_get_default();
  return hb_unicode_general_category(funcs, cp);
}

auto IsWhitespace(char32_t cp) -> bool {
  if (cp < 0x80) return cp == ' ' || (cp >= '\t' && cp <= '\r');
  if (cp == 0x85) return true;
  auto gc = GeneralCategory(cp);
  return gc == HB_UNICODE_GENERAL_CATEGORY_SPACE_SEPARATOR ||
         gc == HB_UNICODE_GENERAL_CATEGORY_LINE_SEPARATOR ||
         gc == HB_UNICODE_GENERAL_CATEGORY_PARAGRAPH_SEPARATOR;
}

auto IsWordSeparator(char32_t cp) -> bool {
  // CSS Text 3 word-separator characters.
  switch (cp) {
    case 0x0020: case 0x00A0: case 0x1361: case 0x10100: case 0x10101: case 0x1039F: case 0x1091F:
      return true;
    default:
      return false;
  }
}

auto IsLineSeparator(char32_t cp) -> bool {
  return cp == '\n' || cp == '\r' || cp == 0x0B || cp == 0x0C || cp == 0x85 || cp == 0x2028 || cp == 0x2029;
}

auto IsVariationSelector(char32_t cp) -> bool {
  return (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0xE0100 && cp <= 0xE01EF) || (cp >= 0x180B && cp <= 0x180F);
}

auto IsDefaultIgnorable(char32_t cp) -> bool {
  return cp == 0x00AD || cp == 0x034F || cp == 0x061C || (cp >= 0x115F && cp <= 0x1160) ||
         (cp >= 0x17B4 && cp <= 0x17B5) || (cp >= 0x180B && cp <= 0x180F) ||
         (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) ||
         (cp >= 0x2060 && cp <= 0x206F) || cp == 0x3164 || (cp >= 0xFE00 && cp <= 0xFE0F) ||
         cp == 0xFEFF || cp == 0xFFA0 || (cp >= 0xFFF0 && cp <= 0xFFF8) ||
         (cp >= 0x1BCA0 && cp <= 0x1BCA3) || (cp >= 0x1D173 && cp <= 0x1D17A) ||
         (cp >= 0xE0000 && cp <= 0xE0FFF);
}

auto IsExtendedPictographic(char32_t cp) -> bool {
  return ub_is_extended_pictographic(cp);
}

auto IsRegionalIndicator(char32_t cp) -> bool {
  return cp >= 0x1F1E6 && cp <= 0x1F1FF;
}

auto IsEmojiPresentation(char32_t cp) -> bool {
  // emoji-data.txt, Emoji_Presentation=Yes (Unicode 16).
  struct Range {
    char32_t lo;
    char32_t hi;
  };
  static constexpr Range RANGES[] = {
      {0x231A, 0x231B}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE},
      {0x2614, 0x2615}, {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1},
      {0x26AA, 0x26AB}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26CE, 0x26CE}, {0x26D4, 0x26D4},
      {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5}, {0x26FA, 0x26FA}, {0x26FD, 0x26FD},
      {0x2705, 0x2705}, {0x270A, 0x270B}, {0x2728, 0x2728}, {0x274C, 0x274C}, {0x274E, 0x274E},
      {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
      {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF},
      {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A}, {0x1F1E6, 0x1F1FF}, {0x1F201, 0x1F201},
      {0x1F21A, 0x1F21A}, {0x1F22F, 0x1F22F}, {0x1F232, 0x1F236}, {0x1F238, 0x1F23A},
      {0x1F250, 0x1F251}, {0x1F300, 0x1F320}, {0x1F32D, 0x1F335}, {0x1F337, 0x1F37C},
      {0x1F37E, 0x1F393}, {0x1F3A0, 0x1F3CA}, {0x1F3CF, 0x1F3D3}, {0x1F3E0, 0x1F3F0},
      {0x1F3F4, 0x1F3F4}, {0x1F3F8, 0x1F43E}, {0x1F440, 0x1F440}, {0x1F442, 0x1F4FC},
      {0x1F4FF, 0x1F53D}, {0x1F54B, 0x1F54E}, {0x1F550, 0x1F567}, {0x1F57A, 0x1F57A},
      {0x1F595, 0x1F596}, {0x1F5A4, 0x1F5A4}, {0x1F5FB, 0x1F64F}, {0x1F680, 0x1F6C5},
      {0x1F6CC, 0x1F6CC}, {0x1F6D0, 0x1F6D2}, {0x1F6D5, 0x1F6D7}, {0x1F6DC, 0x1F6DF},
      {0x1F6EB, 0x1F6EC}, {0x1F6F4, 0x1F6FC}, {0x1F7E0, 0x1F7EB}, {0x1F7F0, 0x1F7F0},
      {0x1F90C, 0x1F93A}, {0x1F93C, 0x1F945}, {0x1F947, 0x1F9FF}, {0x1FA70, 0x1FA7C},
      {0x1FA80, 0x1FA89}, {0x1FA8F, 0x1FAC6}, {0x1FACE, 0x1FADC}, {0x1FADF, 0x1FAE9},
      {0x1FAF0, 0x1FAF8},
  };
  if (cp < 0x231A) return false;
  auto it = std::upper_bound(std::begin(RANGES), std::end(RANGES), cp,
                             [](char32_t v, const Range& r) { return v < r.lo; });
  if (it == std::begin(RANGES)) return false;
  --it;
  return cp <= it->hi;
}

auto IsMark(char32_t cp) -> bool {
  auto gc = GeneralCategory(cp);
  return gc == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK ||
         gc == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK ||
         gc == HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK;
}

auto IsLetterOrDigit(char32_t cp) -> bool {
  if (cp < 0x80) {
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9');
  }
  switch (GeneralCategory(cp)) {
    case HB_UNICODE_GENERAL_CATEGORY_LOWERCASE_LETTER:
    case HB_UNICODE_GENERAL_CATEGORY_MODIFIER_LETTER:
    case HB_UNICODE_GENERAL_CATEGORY_OTHER_LETTER:
    case HB_UNICODE_GENERAL_CATEGORY_TITLECASE_LETTER:
    case HB_UNICODE_GENERAL_CATEGORY_UPPERCASE_LETTER:
    case HB_UNICODE_GENERAL_CATEGORY_DECIMAL_NUMBER:
      return true;
    default:
      return false;
  }
}

auto LanguageFromLocale(std::string_view locale) -> hb_language_t {
  if (locale.empty()) return hb_language_get_default();
  return hb_language_from_string(locale.data(), static_cast<int>(locale.size()));
}

} // namespace regfx::text
