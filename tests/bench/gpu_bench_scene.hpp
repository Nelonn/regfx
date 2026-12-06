#pragma once

// The scenes of the GPU benchmark (regfx_gpu_bench, regfx_skia_gpu_bench), written against a
// painter both renderers implement, and the meter both use. Nothing here knows either
// renderer: the two executables draw the same shapes, at the same size, at the same pace, and
// are measured by the same counter.
//
// What is measured is the time the GPU was busy for the process, as the system accounts it
// (the "GPU Engine \ Running Time" performance counter, the one Task Manager's utilization is
// made of). It needs no hooks in the renderer, so it is the same number for regfx, for Skia
// and for any graphics API under them, and it counts everything a frame makes the GPU do --
// uploads, intermediate passes, clears -- not only the draws.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#endif

namespace gpubench {

struct Rgba {
  float r, g, b, a;
};

/// Coordinates are pixels of the target; colours are sRGB, not premultiplied.
struct Painter {
  virtual ~Painter() = default;
  virtual void clear(Rgba color) = 0;
  /// Filled (rounded) rect.
  virtual void rect(float x, float y, float w, float h, float radius, Rgba color) = 0;
  /// Vertical two-stop linear gradient.
  virtual void gradient(float x, float y, float w, float h, float radius, Rgba top, Rgba bottom) = 0;
  /// CSS box-shadow of an opaque box: blurred (blur = CSS radius, sigma = blur / 2), moved
  /// down by dy, not drawn under the box itself.
  virtual void shadow(float x, float y, float w, float h, float radius, float dy, float blur, Rgba color) = 0;
  /// Image `index` (see makeImagePixels) scaled into a (rounded) rect, bilinear.
  virtual void image(int index, float x, float y, float w, float h, float radius) = 0;
  /// One line of UTF-8 text, baseline at y.
  virtual void text(float x, float y, float size, Rgba color, const char* utf8) = 0;
  /// Saves, clips to a (rounded) rect and moves the origin by (dx, dy).
  virtual void pushClip(float x, float y, float w, float h, float radius, float dx, float dy) = 0;
  virtual void popClip() = 0;
};

constexpr int IMAGE_COUNT = 32;
constexpr uint32_t IMAGE_SIZE = 128;

inline auto hsv(float h, float s, float v) -> Rgba {
  h = h - std::floor(h);
  const float i = std::floor(h * 6.0f);
  const float f = h * 6.0f - i;
  const float p = v * (1.0f - s), q = v * (1.0f - f * s), t = v * (1.0f - (1.0f - f) * s);
  switch (static_cast<int>(i) % 6) {
    case 0: return {v, t, p, 1};
    case 1: return {q, v, p, 1};
    case 2: return {p, v, t, 1};
    case 3: return {p, q, v, 1};
    case 4: return {t, p, v, 1};
    default: return {v, p, q, 1};
  }
}

/// Opaque RGBA8 pixels of image `index`, IMAGE_SIZE x IMAGE_SIZE: a diagonal gradient with
/// rings, so that filtering has something to do.
inline auto makeImagePixels(int index) -> std::vector<uint8_t> {
  const uint32_t n = IMAGE_SIZE;
  std::vector<uint8_t> px(static_cast<size_t>(n) * n * 4);
  const Rgba a = hsv(static_cast<float>(index) * 0.137f, 0.7f, 0.9f);
  const Rgba b = hsv(static_cast<float>(index) * 0.137f + 0.3f, 0.6f, 0.5f);
  for (uint32_t y = 0; y < n; y++) {
    for (uint32_t x = 0; x < n; x++) {
      const float dx = static_cast<float>(x) - n * 0.5f, dy = static_cast<float>(y) - n * 0.5f;
      const float ring = 0.5f + 0.5f * std::sin(std::sqrt(dx * dx + dy * dy) * 0.35f);
      const float t = static_cast<float>(x + y) / static_cast<float>(2 * n) * 0.8f + ring * 0.2f;
      uint8_t* p = &px[(static_cast<size_t>(y) * n + x) * 4];
      p[0] = static_cast<uint8_t>((a.r + (b.r - a.r) * t) * 255.0f);
      p[1] = static_cast<uint8_t>((a.g + (b.g - a.g) * t) * 255.0f);
      p[2] = static_cast<uint8_t>((a.b + (b.b - a.b) * t) * 255.0f);
      p[3] = 255;
    }
  }
  return px;
}

// ---------------------------------------------------------------------------------------------
// Scenes. All of them are laid out for 1920x1080 and scaled by `s` (the target's width / 1920),
// with sizes kept on whole pixels where a real toolkit would keep them there.
// ---------------------------------------------------------------------------------------------

namespace detail {

constexpr Rgba WHITE {1, 1, 1, 1};
constexpr Rgba DIM {0.7f, 0.7f, 0.7f, 1};
constexpr Rgba PANEL {0.07f, 0.07f, 0.07f, 1};
constexpr Rgba CARD {0.11f, 0.11f, 0.11f, 1};
constexpr Rgba GREEN {0.11f, 0.73f, 0.33f, 1};

/// The painter with every coordinate scaled, so that scenes are written in 1920x1080 units.
struct Scaled {
  Painter& p;
  float s;
  void rect(float x, float y, float w, float h, float r, Rgba c) { p.rect(x * s, y * s, w * s, h * s, r * s, c); }
  void gradient(float x, float y, float w, float h, float r, Rgba a, Rgba b) { p.gradient(x * s, y * s, w * s, h * s, r * s, a, b); }
  void shadow(float x, float y, float w, float h, float r, float dy, float blur, Rgba c) {
    p.shadow(x * s, y * s, w * s, h * s, r * s, dy * s, blur * s, c);
  }
  void image(int i, float x, float y, float w, float h, float r) { p.image(i, x * s, y * s, w * s, h * s, r * s); }
  void text(float x, float y, float size, Rgba c, const char* t) { p.text(x * s, y * s, size * s, c, t); }
  void pushClip(float x, float y, float w, float h, float r, float dx, float dy) {
    p.pushClip(x * s, y * s, w * s, h * s, r * s, std::round(dx * s), std::round(dy * s));
  }
  void popClip() { p.popClip(); }
};

/// A media application: a sidebar with a scrolling list, a main view with tiles and two
/// shelves of cards under shadows, a playback bar.
inline void sceneApp(Painter& painter, int frame, float s) {
  Scaled c {painter, s};
  painter.clear({0, 0, 0, 1});
  const float scroll = static_cast<float>((frame * 2) % 120);
  int cover = 0;

  c.rect(8, 8, 320, 976, 8, PANEL);
  c.pushClip(8, 8, 320, 976, 8, 0, 0);
  c.text(28, 44, 15, WHITE, "Your Library");
  for (int i = 0; i < 4; i++) {
    c.rect(24.0f + 74.0f * i, 64, 66, 30, 15, CARD);
    c.text(36.0f + 74.0f * i, 84, 12, WHITE, i % 2 ? "Artists" : "Playlists");
  }
  for (int i = 0; i < 16; i++) {
    const float y = 110.0f + 64.0f * i - std::round(scroll * 0.5f);
    if (i == 3) {
      c.rect(16, y, 304, 60, 6, {1, 1, 1, 0.07f});
    }
    c.image(cover++, 24, y + 6, 48, 48, i % 3 == 0 ? 24.0f : 4.0f);
    c.text(84, y + 26, 15, i == 3 ? GREEN : WHITE, "Liked Songs and other things");
    c.text(84, y + 46, 12, DIM, "Playlist \xE2\x80\xA2 1,204 songs");
  }
  c.popClip();

  c.rect(336, 8, 1576, 976, 8, PANEL);
  c.pushClip(336, 8, 1576, 976, 8, 0, -scroll);
  c.gradient(336, 8, 1576, 320, 0, {0.20f, 0.12f, 0.35f, 1}, PANEL);
  c.text(360, 60, 28, WHITE, "Good evening");
  for (int row = 0; row < 2; row++) {
    for (int col = 0; col < 4; col++) {
      const float x = 360.0f + 384.0f * col, y = 84.0f + 72.0f * row;
      c.rect(x, y, 372, 64, 6, {1, 1, 1, 0.08f});
      c.image(cover++, x, y, 64, 64, 6);
      c.text(x + 80, y + 38, 15, WHITE, "Daily Mix 1");
    }
  }
  for (int shelf = 0; shelf < 3; shelf++) {
    const float sy = 250.0f + 330.0f * shelf;
    c.text(360, sy + 20, 28, WHITE, shelf ? "Recently played" : "Made for you");
    c.text(1820, sy + 16, 12, DIM, "Show all");
    for (int i = 0; i < 7; i++) {
      const float x = 360.0f + 220.0f * i, y = sy + 40;
      c.shadow(x, y, 208, 270, 8, 8, 24, {0, 0, 0, 0.5f});
      c.rect(x, y, 208, 270, 8, CARD);
      c.image(cover++, x + 16, y + 16, 176, 176, i == 2 ? 88.0f : 6.0f);
      c.rect(x + 142, y + 142, 44, 44, 22, GREEN);
      c.text(x + 16, y + 220, 15, WHITE, "Discover Weekly");
      c.text(x + 16, y + 242, 12, DIM, "Your weekly mixtape of fresh");
      c.text(x + 16, y + 258, 12, DIM, "music. Enjoy new discoveries");
    }
  }
  c.popClip();

  c.rect(0, 992, 1920, 88, 0, {0.05f, 0.05f, 0.05f, 1});
  c.image(cover++, 16, 1008, 56, 56, 4);
  c.text(84, 1032, 15, WHITE, "Song title that is rather long");
  c.text(84, 1052, 12, DIM, "Artist name");
  c.rect(660, 1052, 600, 4, 2, {1, 1, 1, 0.3f});
  c.rect(660, 1052, 240.0f + static_cast<float>(frame % 100), 4, 2, WHITE);
  c.rect(940, 1004, 40, 40, 20, WHITE);
}

/// A dashboard on a light background: opaque cards under large soft shadows.
inline void sceneCards(Painter& painter, int frame, float s) {
  Scaled c {painter, s};
  painter.clear({0.95f, 0.95f, 0.97f, 1});
  const float scroll = static_cast<float>((frame * 2) % 100);
  c.pushClip(0, 0, 1920, 1080, 0, 0, -scroll);
  for (int row = 0; row < 4; row++) {
    for (int col = 0; col < 5; col++) {
      const float x = 40.0f + 372.0f * col, y = 40.0f + 290.0f * row;
      c.shadow(x, y, 348, 266, 16, 12, 40, {0.1f, 0.1f, 0.3f, 0.25f});
      c.shadow(x, y, 348, 266, 16, 2, 6, {0, 0, 0, 0.2f});
      c.rect(x, y, 348, 266, 16, WHITE);
      c.text(x + 24, y + 44, 20, {0.1f, 0.1f, 0.1f, 1}, "Revenue this quarter");
      c.text(x + 24, y + 96, 40, {0.1f, 0.1f, 0.1f, 1}, "$ 48,210");
      c.rect(x + 24, y + 130, 300, 8, 4, {0.9f, 0.9f, 0.93f, 1});
      c.rect(x + 24, y + 130, 60.0f + 40.0f * col, 8, 4, {0.25f, 0.45f, 0.95f, 1});
      for (int b = 0; b < 12; b++) {
        const float bh = 20.0f + 50.0f * (0.5f + 0.5f * std::sin(static_cast<float>(b + row * 3 + col)));
        c.rect(x + 24.0f + 25.0f * b, y + 240 - bh, 17, bh, 3, hsv(0.6f + 0.02f * b, 0.6f, 0.95f));
      }
    }
  }
  c.popClip();
}

/// A document: a page of text.
inline void sceneText(Painter& painter, int frame, float s) {
  Scaled c {painter, s};
  painter.clear({1, 1, 1, 1});
  const float scroll = static_cast<float>((frame * 2) % 60);
  static const char* lines[] = {
      "The quick brown fox jumps over the lazy dog while the renderer counts every fragment it has to shade.",
      "Sphinx of black quartz, judge my vow: a frame is only as fast as its slowest pass on the GPU, never faster.",
      "Pack my box with five dozen liquor jugs, then measure how long the glyph atlas takes to sample them all.",
      "How vexingly quick daft zebras jump! 0123456789 (){}[]<>+-*/=%&|^~!?.,:;'\" @#$ \xE2\x80\x94 \xC2\xA9 \xE2\x80\xA2 \xE2\x80\xA6",
  };
  c.pushClip(0, 0, 1920, 1080, 0, 0, -scroll);
  c.text(60, 70, 34, {0.1f, 0.1f, 0.1f, 1}, "A page of text");
  for (int i = 0; i < 52; i++) {
    const float y = 120.0f + 21.0f * i;
    const Rgba ink = i % 9 == 4 ? Rgba {0.1f, 0.3f, 0.8f, 1} : Rgba {0.13f, 0.13f, 0.13f, 1};
    c.text(60, y, 14, ink, lines[i % 4]);
    c.text(1000, y, 14, ink, lines[(i + 1) % 4]);
  }
  c.popClip();
}

/// A gallery: a grid of rounded pictures.
inline void sceneImages(Painter& painter, int frame, float s) {
  Scaled c {painter, s};
  painter.clear({0.08f, 0.08f, 0.1f, 1});
  const float scroll = static_cast<float>((frame * 2) % 150);
  c.pushClip(0, 0, 1920, 1080, 0, 0, -scroll);
  int index = 0;
  for (int row = 0; row < 8; row++) {
    for (int col = 0; col < 12; col++) {
      c.image(index++, 16.0f + 158.0f * col, 16.0f + 158.0f * row, 150, 150, col % 4 == 3 ? 75.0f : 12.0f);
    }
  }
  c.popClip();
}

/// Overdraw: translucent panels stacked on a gradient, as menus, sheets and dialogs stack.
inline void sceneLayers(Painter& painter, int frame, float s) {
  Scaled c {painter, s};
  painter.clear({0, 0, 0, 1});
  c.gradient(0, 0, 1920, 1080, 0, {0.15f, 0.2f, 0.45f, 1}, {0.45f, 0.15f, 0.3f, 1});
  const float t = static_cast<float>(frame % 120);
  for (int i = 0; i < 24; i++) {
    const float x = 40.0f + 70.0f * i + t, y = 30.0f + 22.0f * i;
    const Rgba tint = hsv(0.08f * i, 0.5f, 0.9f);
    c.rect(x, y, 620, 460, 24, {tint.r, tint.g, tint.b, 0.35f});
    c.rect(x + 20, y + 20, 580, 48, 12, {1, 1, 1, 0.25f});
    c.text(x + 36, y + 52, 18, WHITE, "Translucent panel");
  }
}

/// A settings page: many small shapes -- rows, separators, switches, icons -- and labels.
inline void sceneList(Painter& painter, int frame, float s) {
  Scaled c {painter, s};
  painter.clear({0.96f, 0.96f, 0.96f, 1});
  const float scroll = static_cast<float>((frame * 2) % 56);
  c.rect(0, 0, 1920, 64, 0, {0.25f, 0.32f, 0.71f, 1});
  c.text(24, 42, 22, WHITE, "Settings");
  c.pushClip(0, 64, 1920, 1016, 0, 0, -scroll);
  for (int col = 0; col < 3; col++) {
    const float x0 = 24.0f + 632.0f * col;
    c.rect(x0, 80, 608, 1120, 12, WHITE);
    for (int i = 0; i < 20; i++) {
      const float y = 80.0f + 56.0f * i;
      c.rect(x0 + 16, y + 12, 32, 32, 16, hsv(0.07f * (i + col * 5), 0.55f, 0.9f));
      c.text(x0 + 64, y + 26, 15, {0.1f, 0.1f, 0.1f, 1}, "Notifications and sounds");
      c.text(x0 + 64, y + 44, 12, {0.45f, 0.45f, 0.45f, 1}, "Choose what interrupts you and when");
      const bool on = (i + col) % 3 != 0;
      c.rect(x0 + 540, y + 16, 44, 24, 12, on ? Rgba {0.25f, 0.32f, 0.71f, 1} : Rgba {0.8f, 0.8f, 0.8f, 1});
      c.rect(x0 + (on ? 562.0f : 542.0f), y + 18, 20, 20, 10, WHITE);
      c.rect(x0 + 64, y + 55, 528, 1, 0, {0, 0, 0, 0.08f});
    }
  }
  c.popClip();
}

} // namespace detail

struct Scene {
  const char* name;
  const char* what;
  void (*draw)(Painter& painter, int frame, float scale);
};

inline auto scenes() -> const std::vector<Scene>& {
  static const std::vector<Scene> all = {
      {"app", "media app: lists, cards, shadows, covers, text", detail::sceneApp},
      {"cards", "dashboard: opaque cards under soft shadows", detail::sceneCards},
      {"text", "a page of text", detail::sceneText},
      {"images", "gallery: 96 rounded pictures", detail::sceneImages},
      {"layers", "24 translucent panels over a gradient", detail::sceneLayers},
      {"list", "settings page: many small shapes and labels", detail::sceneList},
  };
  return all;
}

// ---------------------------------------------------------------------------------------------
// Options, meter, runner
// ---------------------------------------------------------------------------------------------

struct Options {
  int width = 2560;
  int height = 1440;
  double fps = 240.0;    // frames are paced to this; 0 = as fast as they go
  double seconds = 3.0;  // measured time per scene
  std::string only;      // one scene, or all
  std::string out_dir;   // where to write a picture of every scene, if anywhere
  std::string backend;   // graphics API, renderer specific

  auto parse(int argc, char** argv) -> bool {
    for (int i = 1; i < argc; i++) {
      const std::string a = argv[i];
      auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
      if (a == "--size") {
        if (std::sscanf(value(), "%dx%d", &width, &height) != 2) return false;
      } else if (a == "--fps") {
        fps = std::atof(value());
      } else if (a == "--seconds") {
        seconds = std::atof(value());
      } else if (a == "--scene") {
        only = value();
      } else if (a == "--out") {
        out_dir = value();
      } else if (a == "--backend") {
        backend = value();
      } else if (a == "--no-skia" || a == "--gpu-bench") {
      } else {
        return false;
      }
    }
    return width > 0 && height > 0 && seconds > 0.0;
  }

  auto scale() const -> float { return static_cast<float>(width) / 1920.0f; }
};

inline void printUsage(const char* exe) {
  std::printf("usage: %s [--size WxH] [--fps N] [--seconds S] [--scene NAME] [--out DIR] [--backend NAME] [--no-skia]\n", exe);
  std::printf("scenes:");
  for (const Scene& scene : scenes()) {
    std::printf(" %s", scene.name);
  }
  std::printf("\n");
}

/// GPU time the system has accounted to this process, on every engine of every adapter.
class GpuBusy {
public:
  /// Seconds, or a negative value when the counter is not available.
  static auto read() -> double {
#if defined(_WIN32)
    PDH_HQUERY query = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return -1.0;
    wchar_t path[128];
    swprintf(path, 128, L"\\GPU Engine(pid_%lu_*)\\Running Time", GetCurrentProcessId());
    PDH_HCOUNTER counter = nullptr;
    double total = -1.0;
    if (PdhAddEnglishCounterW(query, path, 0, &counter) == ERROR_SUCCESS && PdhCollectQueryData(query) == ERROR_SUCCESS) {
      DWORD size = 0, count = 0;
      if (PdhGetRawCounterArrayW(counter, &size, &count, nullptr) == static_cast<PDH_STATUS>(PDH_MORE_DATA)) {
        std::vector<uint8_t> buffer(size);
        auto* items = reinterpret_cast<PDH_RAW_COUNTER_ITEM_W*>(buffer.data());
        if (PdhGetRawCounterArrayW(counter, &size, &count, items) == ERROR_SUCCESS) {
          total = 0.0;
          // The raw value is in 100 ns units.
          for (DWORD i = 0; i < count; i++) {
            total += static_cast<double>(items[i].RawValue.FirstValue) * 1e-7;
          }
        }
      }
    }
    PdhCloseQuery(query);
    return total;
#else
    return -1.0;
#endif
  }

  /// The counter once the GPU is idle and the system has caught up with what it did: the
  /// accounting trails the work by up to a second.
  static auto settled() -> double {
    const auto start = std::chrono::steady_clock::now();
    double last = read();
    int same = 0;
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      const double now = read();
      same = now == last ? same + 1 : 0;
      last = now;
      const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
      if ((same >= 3 && waited >= 1.5) || waited >= 6.0) return last;
    }
  }
};

struct Result {
  std::string scene;
  double gpu_ms = -1.0; // GPU busy time per frame
  double cpu_ms = 0.0;  // recording and encoding per frame, as the frame callback reports it
  int frames = 0;
};

/// Runs `frame(index)` -- which records, submits and waits for a frame and returns the CPU
/// milliseconds its recording took -- at the pace of the options, and measures what it cost.
template<class Frame>
auto measure(const Options& options, const char* scene, Frame&& frame) -> Result {
  using clock = std::chrono::steady_clock;
  // Warm up: pipelines, atlases, uploads, pools.
  for (int i = 0; i < 40; i++) {
    frame(i);
  }

  const int frames = std::max(1, static_cast<int>(options.fps > 0.0 ? options.fps * options.seconds : 2000.0 * options.seconds));
  const double before = GpuBusy::settled();
  double cpu_ms = 0.0;
  const auto start = clock::now();
  for (int i = 0; i < frames; i++) {
    if (options.fps > 0.0) {
      // Sleep most of the way to the frame's time, spin the rest: a timer alone is too coarse.
      const auto due = start + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(i / options.fps));
      while (clock::now() < due) {
        if (due - clock::now() > std::chrono::milliseconds(2)) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    }
    cpu_ms += frame(40 + i);
  }
  const double after = GpuBusy::settled();

  Result result;
  result.scene = scene;
  result.frames = frames;
  result.cpu_ms = cpu_ms / frames;
  if (before >= 0.0 && after >= 0.0) {
    result.gpu_ms = (after - before) * 1000.0 / frames;
  }
  return result;
}

/// The line a benchmark prints for a scene; regfx_gpu_bench reads the Skia ones back.
inline void printResult(const char* renderer, const Result& r) {
  std::printf("RESULT %s %s gpu_ms=%.5f cpu_ms=%.5f frames=%d\n", renderer, r.scene.c_str(), r.gpu_ms, r.cpu_ms, r.frames);
  std::fflush(stdout);
}

inline auto parseResult(const char* line, std::string& renderer, Result& r) -> bool {
  char name[64] = {}, scene[64] = {};
  if (std::sscanf(line, "RESULT %63s %63s gpu_ms=%lf cpu_ms=%lf frames=%d", name, scene, &r.gpu_ms, &r.cpu_ms, &r.frames) != 5) return false;
  renderer = name;
  r.scene = scene;
  return true;
}

} // namespace gpubench
