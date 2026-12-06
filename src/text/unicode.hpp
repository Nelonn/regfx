#pragma once

// Unicode algorithms for the text stack, without ICU:
//   UAX #9  (bidi)                 -> SheenBidi
//   UAX #24 (script itemization)   -> SheenBidi
//   UAX #14 (line breaking)        -> libunibreak
//   UAX #29 (graphemes, words)     -> libunibreak
//
// Every offset is a UTF-8 byte offset.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <hb.h>

namespace regfx::text {

inline constexpr char32_t OBJECT_REPLACEMENT = 0xFFFC;
inline constexpr char32_t REPLACEMENT_CHARACTER = 0xFFFD;
/// Base level for BidiAnalysis::analyze: taken from the first strong character of each paragraph.
inline constexpr uint8_t BIDI_LEVEL_AUTO = 0xFE;

/// Decodes the code point starting at `i` and advances `i` (invalid bytes give U+FFFD).
auto DecodeUtf8(std::string_view s, size_t& i) -> char32_t;
/// Code point that ends right before `i`; moves `i` to its first byte.
auto DecodeUtf8Before(std::string_view s, size_t& i) -> char32_t;
/// Code point starting at `offset`, 0 past the end.
auto CodepointAt(std::string_view s, size_t offset) -> char32_t;
/// Code point ending at `offset`, 0 at the start.
auto CodepointBefore(std::string_view s, size_t offset) -> char32_t;
/// Appends `s` to `out` replacing invalid UTF-8 (and U+FFFC when `reserve_object_replacement`)
/// with U+FFFD in a single pass.
void AppendSanitizedUtf8(std::string& out, std::string_view s, bool reserve_object_replacement = false);
auto SanitizeUtf8(std::string_view s) -> std::string;

enum class LineBreak : uint8_t {
  None,      // no break before this position
  Allowed,   // break opportunity
  Mandatory, // hard break (after a newline / paragraph separator, and at the end of text)
};

/// Per-byte Unicode properties of a text, one byte of flags per position (text.size() + 1
/// entries, the last one describes the end of the text). Computed once per paragraph; word
/// boundaries only on first use (double-click selection, hyphenation). The analyzed text must
/// outlive the analysis.
class TextAnalysis {
public:
  void analyze(std::string_view text, std::string_view locale);

  auto size() const -> size_t { return flags_.empty() ? 0 : flags_.size() - 1; }

  auto isCodepointStart(size_t i) const -> bool { return (flags_[i] & CODEPOINT_START) != 0; }
  auto isGraphemeStart(size_t i) const -> bool { return (flags_[i] & GRAPHEME_START) != 0; }
  auto isWordBoundary(size_t i) const -> bool {
    if (!words_ready_) {
      computeWords();
    }
    return (flags_[i] & WORD_BOUNDARY) != 0;
  }
  /// The code point starting at `i` is white space (spaces, tabs, line separators).
  auto isWhitespace(size_t i) const -> bool { return (flags_[i] & WHITESPACE) != 0; }
  auto lineBreak(size_t i) const -> LineBreak {
    if (flags_[i] & BREAK_MANDATORY) return LineBreak::Mandatory;
    if (flags_[i] & BREAK_ALLOWED) return LineBreak::Allowed;
    return LineBreak::None;
  }

  auto nextGrapheme(size_t i) const -> size_t;
  auto prevGrapheme(size_t i) const -> size_t;
  auto countGraphemes(size_t start, size_t end) const -> size_t;
  /// Moves `end` back over trailing white space, never before `start`.
  auto trimTrailingWhitespace(size_t start, size_t end) const -> size_t;

private:
  enum : uint8_t {
    CODEPOINT_START = 1 << 0,
    GRAPHEME_START = 1 << 1,
    WORD_BOUNDARY = 1 << 2,
    BREAK_ALLOWED = 1 << 3,
    BREAK_MANDATORY = 1 << 4,
    WHITESPACE = 1 << 5,
  };
  void computeWords() const;

  mutable std::vector<uint8_t> flags_;
  mutable bool words_ready_ = false;
  std::string_view text_;
  std::string lang_;
};

struct BidiRun {
  size_t start = 0;
  size_t end = 0;
  uint8_t level = 0;
};

/// One bidi paragraph (text between paragraph separators).
struct BidiParagraphInfo {
  size_t start = 0;
  size_t end = 0; // including the separator
  uint8_t base_level = 0;
};

class BidiAnalysis {
public:
  BidiAnalysis() = default;
  ~BidiAnalysis();
  BidiAnalysis(const BidiAnalysis&) = delete;
  auto operator=(const BidiAnalysis&) -> BidiAnalysis& = delete;

  /// base_level: 0 = LTR, 1 = RTL, BIDI_LEVEL_AUTO (LTR where a paragraph has no strong character).
  void analyze(std::string_view text, uint8_t base_level);

  auto levels() const -> const std::vector<uint8_t>& { return levels_; }
  auto paragraphs() const -> const std::vector<BidiParagraphInfo>& { return paragraphs_; }
  auto paragraphAt(size_t offset) const -> size_t;
  /// Base level of the bidi paragraph containing `offset` (clamped to the text).
  auto baseLevelAt(size_t offset) const -> uint8_t;
  /// Replaces `out` with the runs of [start, end) in visual order, rule L1 applied.
  void visualRuns(size_t start, size_t end, std::vector<BidiRun>& out) const;
  auto isAllLtr() const -> bool { return all_ltr_; }

private:
  void release();

  std::vector<uint8_t> levels_;
  std::vector<BidiParagraphInfo> paragraphs_;
  std::vector<void*> sb_paragraphs_; // SBParagraphRef
  void* sb_algorithm_ = nullptr;     // SBAlgorithmRef
  bool all_ltr_ = true;
};

struct ScriptRun {
  size_t start = 0;
  size_t end = 0;
  hb_script_t script = HB_SCRIPT_COMMON;
};

/// UAX #24 script runs with Common/Inherited characters (punctuation, digits, marks) merged into
/// the surrounding script, paired brackets matched.
void ItemizeScripts(std::string_view text, std::vector<ScriptRun>& out);

/// Scripts whose letters connect: letter-spacing would break them.
auto IsCursiveScript(hb_script_t script) -> bool;
/// Scripts written without spaces where justification goes between graphemes.
auto IsInterCharacterJustifyScript(hb_script_t script) -> bool;

auto IsWhitespace(char32_t cp) -> bool;
/// Word separators that take word-spacing and justification (U+0020, U+00A0, U+1361...).
auto IsWordSeparator(char32_t cp) -> bool;
auto IsLineSeparator(char32_t cp) -> bool;
/// Default ignorable or format characters that never need a glyph of their own for fallback.
auto IsDefaultIgnorable(char32_t cp) -> bool;
auto IsVariationSelector(char32_t cp) -> bool;
auto IsEmojiPresentation(char32_t cp) -> bool;
auto IsExtendedPictographic(char32_t cp) -> bool;
auto IsRegionalIndicator(char32_t cp) -> bool;
auto IsMark(char32_t cp) -> bool;
/// Letters and decimal digits (word characters for hyphenation and fallback stickiness).
auto IsLetterOrDigit(char32_t cp) -> bool;

/// The language subtag of a BCP 47 tag ("zh" of "zh-Hant-TW"), in lower case.
auto LocaleLanguage(std::string_view locale) -> std::string;

/// hb_language_t for a BCP 47 tag (empty -> HB default language).
auto LanguageFromLocale(std::string_view locale) -> hb_language_t;

} // namespace regfx::text
