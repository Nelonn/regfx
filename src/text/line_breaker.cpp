#include "line_breaker.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace regfx::text {

auto BreakInput::spanWidth(size_t start, size_t end) const -> float {
  if (end <= start) return 0.0f;
  end = analysis->trimTrailingWhitespace(start, end);
  return static_cast<float>(prefix[end] - prefix[start]);
}

void LineBreaker::run(LineBreakStrategy strategy, const BreakInput& input, float width,
                      std::vector<LineRange>& out) {
  switch (strategy) {
    case LineBreakStrategy::HighQuality: optimal(input, width, out); break;
    case LineBreakStrategy::Balanced: balanced(input, width, out); break;
    default: greedy(input, width, out); break;
  }
}

void LineBreaker::appendTrailingEmptyLine(const BreakInput& input, std::vector<LineRange>& out) {
  const auto n = static_cast<uint32_t>(input.text_size);
  if (n == 0) {
    out.push_back({0, 0, BreakKind::Mandatory});
  } else if (input.ends_with_separator) {
    out.push_back({n, n, BreakKind::Mandatory});
  }
}

void LineBreaker::greedy(const BreakInput& input, float width, std::vector<LineRange>& out) {
  out.clear();
  const auto n = static_cast<uint32_t>(input.text_size);
  const auto breaks = input.breaks;
  const float limit = width + LAYOUT_EPSILON;
  uint32_t pos = 0;
  size_t ci = 0;
  while (pos < n) {
    while (ci < breaks.size() && breaks[ci].pos <= pos) {
      ++ci;
    }
    if (ci >= breaks.size()) {
      out.push_back({pos, n, BreakKind::Mandatory});
      break;
    }
    // Last opportunity that fits. Hyphenation points may fit after a wider word break (the
    // hyphen of a later point can be narrower than the trailing part of an earlier word).
    size_t best = breaks.size();
    for (size_t k = ci; k < breaks.size(); ++k) {
      const BreakOpportunity& b = breaks[k];
      if (input.lineWidth(pos, b) <= limit) {
        best = k;
        if (b.kind == BreakKind::Mandatory) break;
      } else if (b.kind != BreakKind::Hyphen) {
        break;
      } else if (b.content_end > pos && input.prefix[b.content_end] - input.prefix[pos] > limit) {
        // Too wide even without its hyphen, and so is everything after it: without this a
        // text of soft hyphens is scanned to its end for every line.
        break;
      }
    }
    if (best == breaks.size()) {
      const BreakOpportunity& first = breaks[ci];
      if (input.break_words && input.lineWidth(pos, {first.pos, first.content_end, 0.0f, first.kind}) > limit) {
        // overflow-wrap: break the word after the last grapheme that fits (at least one).
        const TextAnalysis& a = *input.analysis;
        size_t fit = a.nextGrapheme(pos);
        for (size_t p = a.nextGrapheme(fit); p < first.pos; p = a.nextGrapheme(p)) {
          if (input.spanWidth(pos, p) > limit) break;
          fit = p;
        }
        if (fit < first.pos) {
          out.push_back({pos, static_cast<uint32_t>(fit), BreakKind::Emergency});
          pos = static_cast<uint32_t>(fit);
          continue;
        }
      }
      best = ci;
    }
    out.push_back({pos, breaks[best].pos, breaks[best].kind});
    pos = breaks[best].pos;
  }
  appendTrailingEmptyLine(input, out);
}

void LineBreaker::optimal(const BreakInput& input, float width, std::vector<LineRange>& out) {
  // Minimum raggedness (Knuth-Plass without stretch/shrink): minimize the sum of squared slack
  // of every line but the last of each paragraph. Hard paragraphs are independent.
  out.clear();
  const size_t n = input.text_size;
  if (IsInfiniteWidth(width) || n == 0) {
    greedy(input, width, out);
    return;
  }
  const float limit = width + LAYOUT_EPSILON;

  // Opportunities plus emergency breaks between the graphemes of words wider than the line.
  nodes_.clear();
  nodes_.reserve(input.breaks.size() + 16);
  uint32_t prev = 0;
  for (const BreakOpportunity& b : input.breaks) {
    if (input.break_words && input.spanWidth(prev, b.pos) > limit) {
      const TextAnalysis& a = *input.analysis;
      for (size_t p = a.nextGrapheme(prev); p < b.pos; p = a.nextGrapheme(p)) {
        nodes_.push_back({static_cast<uint32_t>(p), static_cast<uint32_t>(p), 0.0f, BreakKind::Emergency});
      }
    }
    nodes_.push_back(b);
    prev = b.pos;
  }

  const double hyphen_penalty = (width * 0.25) * (width * 0.25);
  const double emergency_penalty = static_cast<double>(width) * width * 4.0;
  constexpr double INF = std::numeric_limits<double>::infinity();

  uint32_t para_start = 0;
  size_t k0 = 0;
  while (k0 < nodes_.size()) {
    size_t k1 = k0;
    while (k1 < nodes_.size() && nodes_[k1].kind != BreakKind::Mandatory) {
      ++k1;
    }
    if (k1 >= nodes_.size()) {
      k1 = nodes_.size() - 1;
    }

    // Node 0 is the paragraph start, node j > 0 is nodes_[k0 + j - 1].
    const size_t count = k1 - k0 + 1;
    cost_.assign(count + 1, INF);
    from_.assign(count + 1, 0);
    cost_[0] = 0.0;
    auto node_pos = [&](size_t j) -> uint32_t { return j == 0 ? para_start : nodes_[k0 + j - 1].pos; };
    for (size_t j = 1; j <= count; ++j) {
      const BreakOpportunity& b = nodes_[k0 + j - 1];
      const bool last = j == count;
      double penalty = 0.0;
      if (b.kind == BreakKind::Hyphen) {
        penalty = hyphen_penalty;
      }
      if (b.kind == BreakKind::Emergency) {
        penalty = emergency_penalty;
      }
      for (size_t i = j; i-- > 0;) {
        if (cost_[i] == INF) continue;
        const float w = input.lineWidth(node_pos(i), b);
        double bad;
        if (w <= limit) {
          const double slack = static_cast<double>(width) - w;
          bad = last ? 0.0 : slack * slack;
        } else if (i + 1 == j) {
          const double over = static_cast<double>(w) - width;
          bad = emergency_penalty + over * over * 16.0;
        } else {
          break; // longer lines only get wider
        }
        const double total = cost_[i] + bad + penalty;
        if (total < cost_[j]) {
          cost_[j] = total;
          from_[j] = static_cast<uint32_t>(i);
        }
      }
    }

    const size_t first_line = out.size();
    for (size_t j = count; j > 0; j = from_[j]) {
      out.push_back({node_pos(from_[j]), node_pos(j), nodes_[k0 + j - 1].kind});
    }
    std::reverse(out.begin() + static_cast<std::ptrdiff_t>(first_line), out.end());
    para_start = nodes_[k1].pos;
    k0 = k1 + 1;
  }
  appendTrailingEmptyLine(input, out);
}

void LineBreaker::balanced(const BreakInput& input, float width, std::vector<LineRange>& out) {
  greedy(input, width, out);
  if (IsInfiniteWidth(width) || out.size() <= 1) return;
  // Narrowest width that keeps the greedy line count.
  const size_t target = out.size();
  float lo = 0.0f;
  float hi = width;
  for (int iter = 0; iter < 18 && hi - lo > 0.5f; ++iter) {
    const float mid = (lo + hi) * 0.5f;
    greedy(input, mid, scratch_);
    if (scratch_.size() <= target) {
      hi = mid;
    } else {
      lo = mid;
    }
  }
  greedy(input, hi, out);
}

} // namespace regfx::text
