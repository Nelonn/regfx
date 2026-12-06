// CPU cost of text on Direct3D 12: drawing it into a Canvas (recording and encoding, per call
// and per glyph), and building and laying out paragraphs. Short UI labels show the fixed cost
// of one text draw, long runs the cost of one glyph. Not a ctest: run it by hand.
//
//   regfx_text_draw_bench [--profile <name>] [--callers <function>]
//
// --profile samples the benchmarks whose name contains <name> (support/sampler.hpp) and prints
// where their time went; --callers adds who calls the functions whose name contains <function>
// (e.g. "operator new").

#include "support/sampler.hpp"

#include <regfx/backend_d3d12.hpp>
#include <regfx/canvas.hpp>
#include <regfx/context.hpp>
#include <regfx/ftmgr.hpp>
#include <regfx/text.hpp>

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

using namespace regfx;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

namespace {

auto loadFile(const std::filesystem::path& p) -> std::vector<uint8_t> {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f) return {};
  std::vector<uint8_t> data(static_cast<size_t>(f.tellg()));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
  return data;
}

auto shaderLoader(void*, std::string_view name, uint8_t* buffer) -> size_t {
  static std::unordered_map<std::string, std::vector<uint8_t>> cache;
  std::string key(name);
  auto it = cache.find(key);
  if (it == cache.end()) {
    it = cache.emplace(key, loadFile(std::filesystem::path(REGFX_PREBUILT_DIR) / key)).first;
  }
  if (buffer) {
    std::memcpy(buffer, it->second.data(), it->second.size());
  }
  return it->second.size();
}

void errorCallback(void*, std::string_view s) {
  std::fprintf(stderr, "regfx error: %.*s\n", static_cast<int>(s.size()), s.data());
}

const char* const LABEL_TEXTS[] = {"OK", "Cancel", "Settings", "File name:", "Save as", "Open Recent", "Preferences"};
constexpr size_t LABEL_TEXT_COUNT = std::size(LABEL_TEXTS);
constexpr int LABELS = 2000;     // drawn per frame
constexpr int LABEL_BUILDS = 200; // built per frame
constexpr int LONG_LINES = 40;

auto labelText(int i) -> const char* {
  return LABEL_TEXTS[static_cast<size_t>(i) % LABEL_TEXT_COUNT];
}

/// Where label `i` of a frame goes: a grid over the surface.
auto labelPosition(int i) -> Point {
  return {10.0f + static_cast<float>(i % 16) * 118.0f, 20.0f + static_cast<float>(i / 16) * 8.3f};
}

auto textPaint() -> Paint {
  Paint paint;
  paint.color = ColorF(0.1f, 0.1f, 0.1f, 1.0f);
  return paint;
}

/// The paragraph style of rewidget's RendererRegfx::buildParagraph: every line with the metrics
/// of the primary font (a forced strut), the line gap under the line.
auto uiParagraphStyle(float font_size) -> ParagraphStyle {
  ParagraphStyle style;
  style.text_style.font_families = {"bench"};
  style.text_style.font_size = font_size;
  style.text_style.foreground.color = RG_WHITE;
  style.half_leading = false;
  style.strut.enabled = true;
  style.strut.force_height = true;
  style.strut.font_families = style.text_style.font_families;
  style.strut.font_size = font_size;
  return style;
}

auto buildParagraph(const regfx::Arc<FontCollection>& fonts, ParagraphStyle style, std::string_view text)
    -> std::unique_ptr<Paragraph> {
  ParagraphBuilder builder(fonts, std::move(style));
  builder.addText(text);
  return std::move(builder).build();
}

/// About 80 KB of English in paragraphs of six sentences.
auto pageText() -> std::string {
  std::string page;
  for (int k = 0; k < 400; ++k) {
    page += "Typography is the art and technique of arranging type to make written language legible and "
            "appealing. Office-workers fine-tune difficult affine waffles; kerning pairs like AV and To tighten. ";
    if (k % 6 == 5) {
      page += '\n';
    }
  }
  return page;
}

/// One benchmark: what a frame does, and how many draws and glyphs that is (0: not counted).
struct Benchmark {
  const char* name;
  int draws;
  size_t glyphs;
  std::function<void()> frame;
};

/// Runs frames of the benchmarks on a surface and prints the CPU time of their recording and
/// their encoding; the GPU work is waited for, outside the times.
class Runner {
public:
  Runner(DX12Device& device, Context& context, regfx::Arc<Texture> surface)
      : device_(device), context_(context), surface_(std::move(surface)), cmd_(device.createCommandBuffer()),
        fence_(device.createFence()) {}

  auto canvas() -> Canvas& { return canvas_; }

  /// With `sampler`, the recording of every measured frame is sampled.
  void run(const Benchmark& benchmark, StackSampler* sampler) {
    constexpr int WARMUP_FRAMES = 20;
    const int frames = sampler ? 3000 : 200;
    double record_ms = 0.0;
    double encode_ms = 0.0;
    for (int frame = -WARMUP_FRAMES; frame < frames; ++frame) {
      const bool measured = frame >= 0;
      const auto begin = Clock::now();
      canvas_.setContext(&context_);
      canvas_.setSurface(surface_);
      canvas_.clearColor(RG_WHITE);
      if (sampler && measured) {
        sampler->setPaused(false);
      }
      benchmark.frame();
      if (sampler) {
        sampler->setPaused(true);
      }
      const auto recorded = Clock::now();
      cmd_->reset();
      cmd_->begin();
      canvas_.encodeCommands(cmd_.get());
      cmd_->end();
      const auto encoded = Clock::now();
      device_.getGraphicsQueue()->submit(cmd_.get(), fence_.get());
      fence_->wait();
      fence_->reset();
      canvas_.reset();
      context_.resetTransientsBuffers();
      context_.processEvents();
      if (measured) {
        record_ms += std::chrono::duration<double, std::milli>(recorded - begin).count();
        encode_ms += std::chrono::duration<double, std::milli>(encoded - recorded).count();
      }
    }
    record_ms /= frames;
    encode_ms /= frames;
    const double total_ns = (record_ms + encode_ms) * 1e6;
    std::printf("  %-34s record %7.3f ms  encode %7.3f ms  | %7.0f ns/draw", benchmark.name, record_ms, encode_ms,
                total_ns / benchmark.draws);
    if (benchmark.glyphs > 0) {
      std::printf("  %5.1f ns/glyph", total_ns / static_cast<double>(benchmark.glyphs));
    }
    std::printf("\n");
  }

private:
  DX12Device& device_;
  Context& context_;
  regfx::Arc<Texture> surface_;
  regfx::Arc<CommandBuffer> cmd_;
  regfx::Arc<Fence> fence_;
  Canvas canvas_;
};

} // namespace

int main(int argc, char** argv) {
  std::string profile;
  std::string callers;
  for (int i = 1; i + 1 < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--profile") {
      profile = argv[++i];
    } else if (arg == "--callers") {
      callers = argv[++i];
    }
  }

  ComPtr<ID3D12Device> d3d_device;
  ComPtr<ID3D12CommandQueue> queue;
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d3d_device)))) return 1;
  D3D12_COMMAND_QUEUE_DESC queue_desc = {};
  queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  if (FAILED(d3d_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)))) return 1;
  std::unique_ptr<DX12Device> device(DX12Device::Create(d3d_device.Get(), queue.Get()));
  std::unique_ptr<Context> context(Context::Create(device.get()));
  if (!context->createObjects({nullptr, shaderLoader}, {nullptr, errorCallback})) return 1;
  FtLibrary ft;
  FontManager font_manager(&ft, device.get());
  context->setFontManager(&font_manager);
  const regfx::Arc<Typeface> face = font_manager.loadTypeface(loadFile(R"(C:\Windows\Fonts\segoeui.ttf)"));
  if (!face) {
    std::fprintf(stderr, "C:\\Windows\\Fonts\\segoeui.ttf not found\n");
    return 1;
  }
  // The system fonts are there for fallback, as in an application.
  const regfx::Arc<FontCollection> fonts = FontCollection::Create(&font_manager);
  fonts->addSystemFonts();
  fonts->addTypeface(face, "bench");
  const Font font(face, 14.0f);

  TextureDesc surface_desc;
  surface_desc.size = {1920, 1080};
  surface_desc.pixel_format = PixelFormat::B8G8R8A8Unorm;
  surface_desc.usage = RG_TEXTURE_USAGE_RENDER_TARGET | RG_TEXTURE_USAGE_SHADER_READ;
  Runner runner(*device, *context, device->createTexture(surface_desc));
  Canvas& canvas = runner.canvas();

  std::vector<ShapedText> label_runs;
  std::vector<std::unique_ptr<Paragraph>> label_paragraphs;
  for (const char* text : LABEL_TEXTS) {
    label_runs.push_back(ShapeText(&font_manager, font, text));
    label_paragraphs.push_back(buildParagraph(fonts, uiParagraphStyle(14.0f), text));
  }
  size_t label_glyphs = 0;
  for (int i = 0; i < LABELS; ++i) {
    label_glyphs += label_runs[static_cast<size_t>(i) % LABEL_TEXT_COUNT].glyphs.size();
  }
  std::string long_text;
  while (long_text.size() < 2000) {
    long_text += "The quick brown fox jumps over the lazy dog. ";
  }
  const ShapedText long_run = ShapeText(&font_manager, font, long_text);
  const std::unique_ptr<Paragraph> page = buildParagraph(fonts, uiParagraphStyle(16.0f), pageText());
  int page_width = 300;

  const Paint paint = textPaint();
  const Benchmark benchmarks[] = {
      {"drawRect (baseline)", LABELS, 0, [&] {
         for (int i = 0; i < LABELS; ++i) {
           const Point at = labelPosition(i);
           canvas.drawRect(paint, Rect {at.x, at.y, at.x + 50.0f, at.y + 6.0f});
         }
       }},
      {"drawText (shape cache)", LABELS, label_glyphs, [&] {
         for (int i = 0; i < LABELS; ++i) {
           canvas.drawText(paint, font, labelPosition(i), labelText(i));
         }
       }},
      {"drawGlyphs (pre-shaped)", LABELS, label_glyphs, [&] {
         for (int i = 0; i < LABELS; ++i) {
           const ShapedText& run = label_runs[static_cast<size_t>(i) % LABEL_TEXT_COUNT];
           canvas.drawGlyphs(paint, font, labelPosition(i), run.glyphs, run.positions);
         }
       }},
      {"drawGlyphs, translate per label", LABELS, label_glyphs, [&] {
         for (int i = 0; i < LABELS; ++i) {
           const ShapedText& run = label_runs[static_cast<size_t>(i) % LABEL_TEXT_COUNT];
           const Point at = labelPosition(i);
           const uint32_t saved = canvas.save();
           canvas.translate(at.x, at.y);
           canvas.drawGlyphs(paint, font, {}, run.glyphs, run.positions);
           canvas.restore(saved);
         }
       }},
      // As rewidget draws a laid-out Text: in the colour of the draw.
      {"drawParagraph (+updateForeground)", LABELS, label_glyphs, [&] {
         for (int i = 0; i < LABELS; ++i) {
           Paragraph& paragraph = *label_paragraphs[static_cast<size_t>(i) % LABEL_TEXT_COUNT];
           paragraph.updateForeground(0, paint);
           canvas.drawParagraph(paragraph, labelPosition(i));
         }
       }},
      {"drawGlyphs, 40 long lines", LONG_LINES, long_run.glyphs.size() * LONG_LINES, [&] {
         for (int i = 0; i < LONG_LINES; ++i) {
           canvas.drawGlyphs(paint, font, {0.0f, 20.0f + 20.0f * static_cast<float>(i)}, long_run.glyphs,
                             long_run.positions);
         }
       }},
      // rewidget's createText: build and lay out without a wrap width.
      {"paragraph build + layout", LABEL_BUILDS, 0, [&] {
         for (int i = 0; i < LABEL_BUILDS; ++i) {
           buildParagraph(fonts, uiParagraphStyle(14.0f), labelText(i))->layout(std::numeric_limits<float>::infinity());
         }
       }},
      // A window being resized: no shaping, only line breaking and positioning.
      {"relayout 80KB page", 1, 0, [&] {
         page->layout(static_cast<float>(page_width));
         page_width = page_width >= 700 ? 300 : page_width + 37;
       }},
  };

  std::printf("%d labels (%zu glyphs) per frame\n", LABELS, label_glyphs);
  for (const Benchmark& benchmark : benchmarks) {
    if (profile.empty() || std::string_view(benchmark.name).find(profile) == std::string_view::npos) {
      runner.run(benchmark, nullptr);
      continue;
    }
    StackSampler sampler;
    sampler.setPaused(true);
    sampler.start(true);
    runner.run(benchmark, &sampler);
    sampler.stop();
    sampler.report(30);
    sampler.reportInclusive(30);
    if (!callers.empty()) {
      sampler.reportCallers(callers, 30);
    }
  }
  device->getGraphicsQueue()->waitIdle();
  return 0;
}
