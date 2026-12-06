#include "paragraph_impl.hpp"

#include <util.hpp>

namespace regfx {

using namespace regfx::text;

class ParagraphBuilderPrivate {
public:
  Arc<FontCollection> collection;
  ParagraphStyle style;
  /// The paragraph being built, begun on first use (see current()).
  ParagraphContent content;
  std::vector<uint32_t> stack;
  bool started = false;

  /// The paragraph being built. A builder begins one with every build, and is almost always
  /// dropped after its first: so it begins one only when something is added to it.
  ///
  /// Style 0 is the paragraph's own text style, which stays in `style` until build() puts it in
  /// place: a builder that is done with moves it there rather than copying it.
  auto current() -> ParagraphContent& {
    if (!started) {
      content = {};
      content.collection = collection;
      content.styles.emplace_back();
      stack.assign(1, 0);
      started = true;
    }
    return content;
  }

  auto build(float width, bool take_style) -> std::unique_ptr<Paragraph>;

  /// Extends the span of the current style over text appended since `start`.
  void extendSpan(size_t start) {
    const auto end = static_cast<uint32_t>(content.text.size());
    if (end == start) return;
    const uint32_t current = stack.back();
    auto& spans = content.spans;
    if (!spans.empty() && spans.back().style == current && spans.back().end == start) {
      spans.back().end = end;
    } else {
      spans.push_back({static_cast<uint32_t>(start), end, current});
    }
  }
};

ParagraphBuilder::ParagraphBuilder(Arc<FontCollection> collection, ParagraphStyle style)
    : pimpl(new ParagraphBuilderPrivate) {
  pimpl->collection = std::move(collection);
  pimpl->style = std::move(style);
}

ParagraphBuilder::~ParagraphBuilder() {
  delete pimpl;
}

auto ParagraphBuilder::pushStyle(const TextStyle& style) -> size_t {
  pimpl->current().styles.push_back(style);
  const auto index = static_cast<uint32_t>(pimpl->content.styles.size() - 1);
  pimpl->stack.push_back(index);
  return index;
}

void ParagraphBuilder::pop() {
  if (pimpl->started && pimpl->stack.size() > 1) {
    pimpl->stack.pop_back();
  }
}

auto ParagraphBuilder::peekStyle() const -> const TextStyle& {
  if (!pimpl->started || pimpl->stack.back() == 0) return pimpl->style.text_style;
  return pimpl->content.styles[pimpl->stack.back()];
}

void ParagraphBuilder::addText(std::string_view text) {
  // U+FFFC is reserved for placeholders.
  const size_t start = pimpl->current().text.size();
  AppendSanitizedUtf8(pimpl->content.text, text, true);
  pimpl->extendSpan(start);
}

void ParagraphBuilder::addText(std::u32string_view text) {
  const size_t start = pimpl->current().text.size();
  std::string& out = pimpl->content.text;
  out.reserve(out.size() + text.size());
  for (char32_t cp : text) {
    const bool valid = cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF) && cp != OBJECT_REPLACEMENT;
    AppendUtf8(out, valid ? cp : REPLACEMENT_CHARACTER);
  }
  pimpl->extendSpan(start);
}

void ParagraphBuilder::addPlaceholder(const PlaceholderStyle& placeholder) {
  const size_t start = pimpl->current().text.size();
  pimpl->content.placeholder_offsets.push_back(static_cast<uint32_t>(start));
  pimpl->content.placeholders.push_back(placeholder);
  pimpl->content.text += "\xEF\xBF\xBC"; // U+FFFC
  pimpl->extendSpan(start);
}

auto ParagraphBuilderPrivate::build(float width, bool take_style) -> std::unique_ptr<Paragraph> {
  auto* p = new ParagraphPrivate;
  p->content = std::move(current());
  started = false;
  if (take_style) {
    p->content.style = std::move(style);
  } else {
    p->content.style = style;
  }
  // The paragraph's text style is style 0, which is where everything reads it from.
  p->content.styles[0] = std::move(p->content.style.text_style);
  if (p->content.spans.empty()) {
    p->content.spans.push_back({0, static_cast<uint32_t>(p->content.text.size()), 0});
  }
  ShapeParagraph(p->content, p->shaped);
  p->engine.layout(width, p->layout);
  return std::unique_ptr<Paragraph>(new Paragraph(p));
}

auto ParagraphBuilder::build(float width) & -> std::unique_ptr<Paragraph> {
  return pimpl->build(width, false);
}

auto ParagraphBuilder::build(float width) && -> std::unique_ptr<Paragraph> {
  return pimpl->build(width, true);
}

} // namespace regfx
