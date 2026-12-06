// Typography micro-benchmarks: shaping (paragraph build), line breaking/layout for every
// strategy, hit testing and the single-line ShapeText cache. Uses the system fonts like
// regfx_text_test. Not a ctest: run regfx_text_bench manually on a Release build.

#include <regfx/ftmgr.hpp>
#include <regfx/text.hpp>

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

using namespace regfx;

namespace {

using Clock = std::chrono::steady_clock;

template <class F>
auto TimeMs(int iterations, F&& f) -> double {
  f(); // warm up caches
  const auto t0 = Clock::now();
  for (int i = 0; i < iterations; ++i) {
    f();
  }
  const auto t1 = Clock::now();
  return std::chrono::duration<double, std::milli>(t1 - t0).count() / iterations;
}

auto LatinText(size_t paragraphs) -> std::string {
  static const char* SENTENCES[] = {
      "Typography is the art and technique of arranging type to make written language legible, readable and appealing when displayed. ",
      "The arrangement of type involves selecting typefaces, point sizes, line lengths, line-spacing, and letter-spacing. ",
      "Office-workers effortlessly fine-tune difficult affine \"fluffy\" waffles with ffi and ffl ligatures. ",
      "Kerning pairs like AV, To, Wa and Yo should tighten; tabular numbers 0123456789 keep their width. ",
  };
  std::string s;
  for (size_t p = 0; p < paragraphs; ++p) {
    for (int k = 0; k < 6; ++k) {
      s += SENTENCES[(p + k) % 4];
    }
    s += '\n';
  }
  return s;
}

auto MixedText(size_t paragraphs) -> std::string {
  std::string s;
  for (size_t p = 0; p < paragraphs; ++p) {
    s += "English text with עברית בתוך השורה and العربية المتصلة, then 日本語の文章と中文字符 mixed with "
         "emoji 😀👍🏽👨‍👩‍👧 and Devanagari हिन्दी पाठ, Thai ภาษาไทยไม่มีช่องว่าง. ";
    if (p % 3 == 2) {
      s += '\n';
    }
  }
  return s;
}

auto Style(std::vector<std::string> families, float size) -> ParagraphStyle {
  ParagraphStyle ps;
  ps.text_style.font_families = std::move(families);
  ps.text_style.font_size = size;
  return ps;
}

auto BuildRich(const Arc<FontCollection>& fc, const std::string& text, ParagraphStyle ps)
    -> std::unique_ptr<Paragraph> {
  ParagraphBuilder b(fc, ps);
  TextStyle bold = ps.text_style;
  bold.font_style.weight = FontWeight::Bold;
  TextStyle italic = ps.text_style;
  italic.font_style.slant = FontSlant::Italic;
  italic.decoration = TextDecoration::Underline;
  // Restyle every ~200 bytes to get realistic run counts.
  size_t i = 0;
  int k = 0;
  while (i < text.size()) {
    size_t e = std::min(text.size(), i + 200);
    while (e < text.size() && (static_cast<unsigned char>(text[e]) & 0xC0) == 0x80) {
      ++e;
    }
    if (k % 3 == 1) {
      b.pushStyle(bold);
    }
    if (k % 3 == 2) {
      b.pushStyle(italic);
    }
    b.addText(std::string_view(text).substr(i, e - i));
    if (k % 3 != 0) {
      b.pop();
    }
    i = e;
    ++k;
  }
  return b.build();
}

void Report(const char* name, double ms, const char* unit = "ms") {
  std::printf("  %-44s %10.3f %s\n", name, ms, unit);
}

} // namespace

int main() {
  FtLibrary library;
  FontManager manager(&library, nullptr);
  auto fc = FontCollection::Create(&manager);
  fc->addSystemFonts();
  std::vector<std::string> families = {"Segoe UI", "Arial", "DejaVu Sans", "Helvetica", "sans-serif"};
  if (!fc->matchTypeface(families, {})) {
    std::printf("no system fonts, skipping\n");
    return 0;
  }

  const std::string latin = LatinText(200);  // ~100 KB
  const std::string mixed = MixedText(100);  // ~30 KB
  std::printf("latin: %zu bytes, mixed: %zu bytes\n", latin.size(), mixed.size());

  std::printf("build (itemize + shape)\n");
  Report("latin 100KB rich", TimeMs(10, [&] { BuildRich(fc, latin, Style(families, 16)); }));
  Report("mixed 30KB rich", TimeMs(10, [&] { BuildRich(fc, mixed, Style(families, 16)); }));

  std::printf("layout (per call, widths 300..700)\n");
  for (auto strategy : {LineBreakStrategy::Greedy, LineBreakStrategy::HighQuality, LineBreakStrategy::Balanced}) {
    const char* names[] = {"greedy", "high quality", "balanced"};
    for (int justify = 0; justify < 2; ++justify) {
      ParagraphStyle ps = Style(families, 16);
      ps.line_break = strategy;
      ps.align = justify ? TextAlign::Justify : TextAlign::Start;
      auto p = BuildRich(fc, latin, ps);
      int w = 300;
      char label[96];
      std::snprintf(label, sizeof(label), "latin %s%s", names[static_cast<int>(strategy)], justify ? " justify" : "");
      Report(label, TimeMs(20, [&] {
        p->layout(static_cast<float>(w));
        w = w >= 700 ? 300 : w + 37;
      }));
    }
  }
  {
    auto p = BuildRich(fc, mixed, Style(families, 16));
    int w = 300;
    Report("mixed greedy", TimeMs(20, [&] {
      p->layout(static_cast<float>(w));
      w = w >= 700 ? 300 : w + 37;
    }));
  }

  std::printf("queries (latin laid out at 500px, per 1000 calls)\n");
  {
    auto p = BuildRich(fc, latin, Style(families, 16));
    p->layout(500);
    const float h = p->getHeight();
    size_t sink = 0;
    Report("getPositionForPoint", TimeMs(5, [&] {
      for (int i = 0; i < 1000; ++i) {
        sink += p->getPositionForPoint({static_cast<float>(i % 500), h * static_cast<float>(i) / 1000.0f}).offset;
      }
    }));
    Report("getCaret", TimeMs(5, [&] {
      for (size_t i = 0; i < 1000; ++i) {
               sink += p->getCaret(i * latin.size() / 1000).line;
             }
           }));
    Report("getRectsForRange (80 bytes)", TimeMs(5, [&] {
      for (size_t i = 0; i < 1000; ++i) {
        size_t s = i * (latin.size() - 100) / 1000;
        sink += p->getRectsForRange(s, s + 80).size();
      }
    }));
    Report("visitGlyphRuns (whole paragraph)", TimeMs(20, [&] {
      p->visitGlyphRuns([&](const GlyphRunInfo& r) { sink += r.glyphs.size(); });
    }));
    std::printf("  (sink %zu)\n", sink);
  }

  std::printf("UI labels (build + layout, per 1000 labels)\n");
  {
    const char* labels[] = {"OK", "Cancel", "Settings", "File name:", "Save as…", "Привет, мир", "Open Recent ▸"};
    Report("short labels", TimeMs(5, [&] {
      for (int i = 0; i < 1000; ++i) {
        ParagraphBuilder b(fc, Style(families, 14));
        b.addText(labels[i % 7]);
        auto p = b.build();
        p->layout(200);
      }
    }));
    // What rewidget does: a builder that is done with, laid out once at the width it is for.
    Report("short labels (moved builder)", TimeMs(5, [&] {
      for (int i = 0; i < 1000; ++i) {
        ParagraphBuilder b(fc, Style(families, 14));
        b.addText(labels[i % 7]);
        auto p = std::move(b).build(200);
      }
    }));
    // A label laid out at a second width: the same text without shaping it again.
    {
      std::vector<std::unique_ptr<Paragraph>> shaped;
      for (const char* label : labels) {
        ParagraphBuilder b(fc, Style(families, 14));
        b.addText(label);
        shaped.push_back(std::move(b).build());
      }
      Report("short labels (clone at a width)", TimeMs(5, [&] {
        for (int i = 0; i < 1000; ++i) {
          auto p = shaped[static_cast<size_t>(i) % shaped.size()]->clone(40.0f);
        }
      }));
    }
    Font font = fc->matchTypeface(families, {}) ? Font(fc->matchTypeface(families, {}), 14.0f) : Font();
    size_t sink = 0;
    Report("ShapeText (cache hits)", TimeMs(5, [&] {
      for (int i = 0; i < 1000; ++i) {
               sink += ShapeText(&manager, font, labels[i % 7]).glyphs.size();
             }
           }));
    std::printf("  (sink %zu)\n", sink);
  }
  return 0;
}
