#pragma once

#include <regfx/canvas.hpp>
#include <regfx/text.hpp>

#include <memory>
#include <vector>

/// Showcase of regfx::Paragraph: rich text, OpenType features, bidi, complex scripts, emoji,
/// fallback, wrapping strategies, justification, ellipsis and hit testing.
class TypographyDemo {
public:
  explicit TypographyDemo(regfx::FontManager* manager);

  /// Draws the demo in a column of `width` starting at `origin`. `mouse` is in the same space.
  void draw(regfx::Canvas& canvas, regfx::Point origin, float width, float time, regfx::Point mouse);

private:
  regfx::Arc<regfx::FontCollection> collection_;
  std::unique_ptr<regfx::Paragraph> title_;
  std::unique_ptr<regfx::Paragraph> rich_;
  std::unique_ptr<regfx::Paragraph> scripts_;
  std::unique_ptr<regfx::Paragraph> justified_;
  std::unique_ptr<regfx::Paragraph> truncated_;
};
