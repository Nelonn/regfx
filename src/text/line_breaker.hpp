#pragma once

// Line breaking as a pure function of precomputed break opportunities and advance prefix sums:
// no fonts, no shaping, no allocation once the scratch buffers have grown. Every width query
// is O(1), so greedy is O(n), balanced is O(n log w) and minimum raggedness is O(n * k) with k
// the number of opportunities per line.

#include <regfx/text.hpp>

#include "unicode.hpp"

#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace regfx::text {

/// What a line may be wider than its box by and still fit: advances are sums of floats.
inline constexpr float LAYOUT_EPSILON = 1.0f / 64.0f;

/// A layout width that means "no wrapping" (infinity, or anything as large; NaN too).
inline auto IsInfiniteWidth(float width) -> bool {
  return !(width < std::numeric_limits<float>::max() * 0.5f);
}

enum class BreakKind : uint8_t {
  Allowed,
  Mandatory,
  Hyphen,
  Emergency,
};

/// A position where a line may end, with what it costs to end it there.
struct BreakOpportunity {
  uint32_t pos = 0;
  /// `pos` without the white space before it (it hangs past the margin).
  uint32_t content_end = 0;
  /// Width added when breaking here (the hyphen glyph).
  float extra_width = 0.0f;
  BreakKind kind = BreakKind::Allowed;
};

struct LineRange {
  uint32_t start = 0;
  uint32_t end = 0;
  BreakKind kind = BreakKind::Allowed;
};

struct BreakInput {
  std::span<const BreakOpportunity> breaks; // sorted by pos, the last one is the end of text
  std::span<const double> prefix;           // advance before each byte, text size + 1
  const TextAnalysis* analysis = nullptr;
  size_t text_size = 0;
  /// The text ends with a line separator: an empty last line follows it.
  bool ends_with_separator = false;
  /// overflow-wrap: break inside words that do not fit on their own.
  bool break_words = true;

  /// Width of a line [start, opportunity), trailing white space excluded, hyphen included.
  auto lineWidth(size_t start, const BreakOpportunity& b) const -> float {
    const double w = b.content_end > start ? prefix[b.content_end] - prefix[start] : 0.0;
    return static_cast<float>(w) + b.extra_width;
  }
  /// Width of [start, end) without trailing white space.
  auto spanWidth(size_t start, size_t end) const -> float;
};

class LineBreaker {
public:
  void run(LineBreakStrategy strategy, const BreakInput& input, float width, std::vector<LineRange>& out);

private:
  void greedy(const BreakInput& input, float width, std::vector<LineRange>& out);
  void optimal(const BreakInput& input, float width, std::vector<LineRange>& out);
  void balanced(const BreakInput& input, float width, std::vector<LineRange>& out);
  static void appendTrailingEmptyLine(const BreakInput& input, std::vector<LineRange>& out);

  std::vector<BreakOpportunity> nodes_;
  std::vector<double> cost_;
  std::vector<uint32_t> from_;
  std::vector<LineRange> scratch_;
};

} // namespace regfx::text
