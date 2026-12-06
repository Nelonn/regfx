#include "typography_demo.hpp"

#include <cmath>

using namespace regfx;

namespace {

constexpr Color TEXT = Color8(0xE8, 0xE6, 0xE3);
constexpr Color MUTED = Color8(0x9A, 0x97, 0x92);
constexpr Color ACCENT = Color8(0x7A, 0xB8, 0xFF);

auto Style(float size, Color color, uint16_t weight = FontWeight::Regular) -> TextStyle {
  TextStyle s;
  s.font_families = {"Segoe UI", "Helvetica Neue", "Noto Sans", "sans-serif"};
  s.font_size = size;
  s.foreground.color = color;
  s.font_style.weight = weight;
  return s;
}

} // namespace

TypographyDemo::TypographyDemo(FontManager* manager) {
  collection_ = FontCollection::Create(manager);
  collection_->addSystemFonts();

  // ---- title: balanced wrapping ----
  {
    ParagraphStyle ps;
    ps.text_style = Style(30.0f, TEXT, FontWeight::Bold);
    ps.line_break = LineBreakStrategy::Balanced;
    ParagraphBuilder b(collection_, ps);
    b.addText("Typography without ICU: HarfBuzz, SheenBidi & libunibreak");
    title_ = b.build();
  }

  // ---- rich text ----
  {
    ParagraphStyle ps;
    ps.text_style = Style(17.0f, TEXT);
    ps.line_break = LineBreakStrategy::HighQuality;
    ParagraphBuilder b(collection_, ps);
    b.addText("Kerning (AVATAR, Ty, We), ligatures (office, affluent), ");
    TextStyle bold = Style(17.0f, TEXT, FontWeight::Bold);
    b.pushStyle(bold);
    b.addText("bold");
    b.pop();
    b.addText(", ");
    TextStyle italic = Style(17.0f, TEXT);
    italic.font_style.slant = FontSlant::Italic;
    b.pushStyle(italic);
    b.addText("italic");
    b.pop();
    b.addText(", ");
    TextStyle semibold = Style(17.0f, ACCENT, 600);
    semibold.decoration = TextDecoration::Underline;
    semibold.decoration_style = DecorationStyle::Wavy;
    semibold.decoration_color = Color8(0xFF, 0x6B, 0x6B);
    b.pushStyle(semibold);
    b.addText("wavy underline");
    b.pop();
    b.addText(", ");
    TextStyle strike = Style(17.0f, MUTED);
    strike.decoration = TextDecoration::LineThrough;
    b.pushStyle(strike);
    b.addText("strikethrough");
    b.pop();
    b.addText(", ");
    TextStyle mark = Style(17.0f, Color8(0x1E, 0x1E, 0x1E));
    mark.background = Color8(0xFF, 0xD8, 0x4D);
    b.pushStyle(mark);
    b.addText(" highlight ");
    b.pop();
    b.addText(", ");
    TextStyle spaced = Style(13.0f, MUTED, 600);
    spaced.letter_spacing = 2.5f;
    b.pushStyle(spaced);
    b.addText("LETTER SPACING");
    b.pop();
    b.addText(", tabular figures ");
    TextStyle tnum = Style(17.0f, TEXT);
    tnum.features.push_back({MakeTag("tnum"), 1});
    b.pushStyle(tnum);
    b.addText("1111 vs 0000");
    b.pop();
    b.addText(", E = mc");
    TextStyle sup = Style(11.0f, TEXT);
    sup.baseline_shift = 7.0f;
    b.pushStyle(sup);
    b.addText("2");
    b.pop();
    b.addText(", inline boxes ");
    b.addPlaceholder({18.0f, 18.0f, PlaceholderAlignment::Middle});
    b.addText(" and synthetic ");
    TextStyle faux = Style(17.0f, TEXT);
    faux.font_families = {"Lucida Console", "Courier", "monospace"}; // regular only: bold + oblique are synthesized
    faux.font_style.weight = FontWeight::Black;
    faux.font_style.slant = FontSlant::Oblique;
    b.pushStyle(faux);
    b.addText("bold oblique");
    b.pop();
    b.addText(".");
    rich_ = b.build();
  }

  // ---- scripts, bidi, emoji ----
  {
    ParagraphStyle ps;
    ps.text_style = Style(19.0f, TEXT);
    ParagraphBuilder b(collection_, ps);
    b.addText(
        "English, \xD0\xA0\xD1\x83\xD1\x81\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9, \xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC, "
        "\xD7\xA2\xD7\x91\xD7\xA8\xD7\x99\xD7\xAA, \xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9 123, "
        "\xE0\xA4\xB9\xE0\xA4\xBF\xE0\xA4\xA8\xE0\xA5\x8D\xE0\xA4\xA6\xE0\xA5\x80, "
        "\xE4\xB8\xAD\xE6\x96\x87, \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E, \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4, "
        "\xE0\xB9\x84\xE0\xB8\x97\xE0\xB8\xA2, \xE1\x83\xA5\xE1\x83\x90\xE1\x83\xA0\xE1\x83\x97\xE1\x83\xA3\xE1\x83\x9A\xE1\x83\x98 "
        "\xF0\x9F\x98\x80\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xF0\x9F\x87\xBA\xF0\x9F\x87\xA6\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD");
    scripts_ = b.build();
  }

  // ---- justified, reflowing ----
  {
    ParagraphStyle ps;
    ps.text_style = Style(15.0f, MUTED);
    ps.align = TextAlign::Justify;
    ps.line_break = LineBreakStrategy::HighQuality;
    ParagraphBuilder b(collection_, ps);
    b.addText(
        "Shaping happens once when the paragraph is built; layout only breaks lines, so this justified "
        "text reflows every frame. Line breaking follows UAX #14, caret movement follows grapheme "
        "clusters (UAX #29), and bidirectional text is reordered per line (UAX #9) with trailing "
        "whitespace hanging past the margin. Move the mouse over the text to hit-test it.");
    justified_ = b.build();
  }

  // ---- truncated ----
  {
    ParagraphStyle ps;
    ps.text_style = Style(15.0f, TEXT);
    ps.max_lines = 2;
    ps.ellipsis = "\xE2\x80\xA6";
    ParagraphBuilder b(collection_, ps);
    b.addText(
        "max_lines = 2 with an ellipsis: this sentence is far too long to fit in two lines of the column, "
        "so the end of the second line is replaced by an ellipsis shaped with the font of the cut text.");
    truncated_ = b.build();
  }
}

void TypographyDemo::draw(Canvas& canvas, Point origin, float width, float time, Point mouse) {
  Paint panel;
  panel.color = Color8(0x23, 0x22, 0x21);

  const float pad = 20.0f;
  const float inner = width - pad * 2.0f;
  const float reflow = inner * (0.78f + 0.22f * (0.5f + 0.5f * std::sin(time * 0.8f)));

  title_->layout(inner);
  rich_->layout(inner);
  scripts_->layout(inner);
  justified_->layout(reflow);
  truncated_->layout(inner);

  float height = pad;
  for (const Paragraph* p : {title_.get(), rich_.get(), scripts_.get(), justified_.get(), truncated_.get()}) {
    height += p->getHeight() + 16.0f;
  }
  height += pad - 16.0f;
  canvas.drawRoundedRect(panel, RRect {Rect::MakeXYWH(origin.x, origin.y, width, height), Rounding(14.0f)});

  float y = origin.y + pad;
  const float x = origin.x + pad;

  auto draw_paragraph = [&](Paragraph& p, bool interactive) {
    const Point at {x, y};
    if (interactive) {
      // Hover: highlight the word under the mouse and show the caret there.
      const Point local {mouse.x - at.x, mouse.y - at.y};
      if (local.x >= 0 && local.y >= 0 && local.x <= p.getMaxWidth() && local.y <= p.getHeight()) {
        TextPosition pos = p.getPositionForPoint(local);
        TextRange word = p.getWordBoundary(pos.offset);
        Paint sel;
        sel.color = ACCENT.alpha(0.28f);
        for (const TextBox& box : p.getRectsForRange(word.start, word.end)) {
          Rect r = box.rect;
          canvas.drawRoundedRect(sel, RRect {Rect {r.min_x + at.x, r.min_y + at.y, r.max_x + at.x, r.max_y + at.y}, Rounding(3.0f)});
        }
        CaretInfo caret = p.getCaret(pos.offset, pos.affinity);
        Paint caret_paint;
        caret_paint.color = ACCENT;
        canvas.drawRect(caret_paint, Rect {caret.rect.min_x + at.x - 0.75f, caret.rect.min_y + at.y,
                                           caret.rect.min_x + at.x + 0.75f, caret.rect.max_y + at.y});
      }
    }
    p.paint(canvas, at);
    y += p.getHeight() + 16.0f;
  };

  draw_paragraph(*title_, false);

  // Inline placeholder content.
  {
    for (const TextBox& box : rich_->getRectsForPlaceholders()) {
      Paint icon;
      icon.color = Color8(0x28, 0xC8, 0x40);
      Rect r = box.rect;
      canvas.drawCircle(icon, Point {x + (r.min_x + r.max_x) * 0.5f, y + (r.min_y + r.max_y) * 0.5f}, r.width() * 0.5f);
    }
  }
  draw_paragraph(*rich_, true);
  draw_paragraph(*scripts_, true);

  // Margin guide for the reflowing paragraph.
  Paint guide;
  guide.color = MUTED.alpha(0.35f);
  canvas.drawRect(guide, Rect::MakeXYWH(x + reflow, y - 4.0f, 1.0f, justified_->getHeight() + 8.0f));
  draw_paragraph(*justified_, true);
  draw_paragraph(*truncated_, true);
}
