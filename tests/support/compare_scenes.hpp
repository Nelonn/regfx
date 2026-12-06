#pragma once

// The canvas scenes the GPU comparisons draw (gpu/backend_compare.cpp, gpu/webgpu_compare.cpp),
// what they draw with, and how a frame of them is drawn and read back. Needs
// REGFX_PREBUILT_DIR (the shader bundles) and example/effects_demo.cpp.

#include <regfx/canvas.hpp>
#include <regfx/context.hpp>
#include <regfx/effects.hpp>
#include <regfx/ftmgr.hpp>
#include <regfx/image.hpp>
#include <regfx/path.hpp>
#include "effects_demo.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace regfx_compare {

using namespace regfx;

/// The first of these that is there is the font of the scenes.
inline constexpr const char* FONT_PATHS[] = {
    R"(C:\Windows\Fonts\segoeui.ttf)",
    R"(C:\Windows\Fonts\arial.ttf)",
    "/usr/share/fonts/noto/NotoSans-Regular.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
    "/System/Library/Fonts/Helvetica.ttc",
};

constexpr uint32_t W = 1280, H = 720;

// ---------------------------------------------------------------------------------------------
// PNG (stored deflate blocks)
// ---------------------------------------------------------------------------------------------

auto crc32(const uint8_t* data, size_t len) -> uint32_t {
  static uint32_t table[256];
  static bool init = false;
  if (!init) {
    for (uint32_t n = 0; n < 256; n++) {
      uint32_t c = n;
      for (int k = 0; k < 8; k++) {
        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      }
      table[n] = c;
    }
    init = true;
  }
  uint32_t crc = ~0u;
  for (size_t i = 0; i < len; i++) {
    crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
  }
  return ~crc;
}

void writePng(const std::string& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) {
  std::vector<uint8_t> raw;
  raw.reserve((w * 4 + 1) * h);
  for (uint32_t y = 0; y < h; y++) {
    raw.push_back(0);
    raw.insert(raw.end(), rgba.begin() + y * w * 4, rgba.begin() + (y + 1) * w * 4);
  }
  std::vector<uint8_t> z = {0x78, 0x01};
  uint32_t a = 1, b = 0;
  for (uint8_t v : raw) {
    a = (a + v) % 65521;
    b = (b + a) % 65521;
  }
  for (size_t off = 0; off < raw.size(); off += 65535) {
    const size_t n = std::min<size_t>(65535, raw.size() - off);
    z.push_back(off + n == raw.size() ? 1 : 0);
    z.push_back(n & 0xFF);
    z.push_back((n >> 8) & 0xFF);
    z.push_back(~n & 0xFF);
    z.push_back((~n >> 8) & 0xFF);
    z.insert(z.end(), raw.begin() + off, raw.begin() + off + n);
  }
  const uint32_t adler = (b << 16) | a;
  for (int i = 3; i >= 0; i--) {
    z.push_back((adler >> (i * 8)) & 0xFF);
  }
  std::ofstream f(path, std::ios::binary);
  const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  f.write(reinterpret_cast<const char*>(sig), 8);
  auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
    const uint32_t len = static_cast<uint32_t>(data.size());
    const uint8_t lb[4] = {uint8_t(len >> 24), uint8_t(len >> 16), uint8_t(len >> 8), uint8_t(len)};
    f.write(reinterpret_cast<const char*>(lb), 4);
    std::vector<uint8_t> td(type, type + 4);
    td.insert(td.end(), data.begin(), data.end());
    f.write(reinterpret_cast<const char*>(td.data()), static_cast<std::streamsize>(td.size()));
    const uint32_t c = crc32(td.data(), td.size());
    const uint8_t cb[4] = {uint8_t(c >> 24), uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c)};
    f.write(reinterpret_cast<const char*>(cb), 4);
  };
  chunk("IHDR", {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w),
                 uint8_t(h >> 24), uint8_t(h >> 16), uint8_t(h >> 8), uint8_t(h), 8, 6, 0, 0, 0});
  chunk("IDAT", z);
  chunk("IEND", {});
}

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

int g_errors = 0;

void errorCallback(void*, std::string_view s) {
  std::fprintf(stderr, "regfx error: %.*s\n", static_cast<int>(s.size()), s.data());
  g_errors++;
}

// ---------------------------------------------------------------------------------------------
// Backends: a device, a BGRA8 target of W x H and its pixels as RGBA8
// ---------------------------------------------------------------------------------------------

struct Gpu {
  virtual ~Gpu() = default;
  virtual auto name() const -> const char* = 0;
  virtual auto device() -> Device* = 0;
  virtual auto surface() -> regfx::Arc<Texture> = 0;
  virtual auto readback() -> std::vector<uint8_t> = 0;
};

// ---------------------------------------------------------------------------------------------
// Scenes
// ---------------------------------------------------------------------------------------------

auto hsv(float h, float s, float v) -> Color {
  h = std::fmod(h, 1.0f) * 6.0f;
  const int i = static_cast<int>(h);
  const float f = h - static_cast<float>(i);
  const float p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
  switch (i % 6) {
    case 0: return {v, t, p, 1};
    case 1: return {q, v, p, 1};
    case 2: return {p, v, t, 1};
    case 3: return {p, q, v, 1};
    case 4: return {t, p, v, 1};
    default: return {v, p, q, 1};
  }
}

/// What the scenes draw with. Images belong to the device that first drew them, so every
/// backend gets a set of its own.
struct Env {
  Context* context = nullptr;
  Font font;
  Font big_font;
  regfx::Arc<Image> photo;
  std::vector<regfx::Arc<Image>> thumbs;
  std::unique_ptr<EffectsDemo> demo;
  int frame = 0; // of the scene being drawn, for the one that changes (sceneChurn)
};

void makeImages(Env& env) {
  const uint32_t n = 128;
  std::vector<uint8_t> px(n * n * 4);
  for (uint32_t y = 0; y < n; y++) {
    for (uint32_t x = 0; x < n; x++) {
      const Color c = hsv(static_cast<float>(x) / n, 0.8f, 1.0f - 0.3f * static_cast<float>((x / 16 + y / 16) & 1));
      uint8_t* p = &px[(y * n + x) * 4];
      p[0] = static_cast<uint8_t>(c.r * 255);
      p[1] = static_cast<uint8_t>(c.g * 255);
      p[2] = static_cast<uint8_t>(c.b * 255);
      p[3] = 255;
    }
  }
  ImageOptions options;
  options.mipmaps = true;
  env.photo = Image::MakeRaster(ImageInfo::Make(n, n, ColorType::RGBA8888, AlphaType::Premul), px.data(), 0, options);
  // 7 texels on the 13 pixels of the wall: no pixel center falls between two texels, where
  // a nearest filter is free to pick either (and OpenGL, its rows running upwards, picks the other).
  for (int i = 0; i < 3000; i++) {
    uint8_t t[7 * 7 * 4];
    for (int k = 0; k < 49; k++) {
      t[k * 4 + 0] = static_cast<uint8_t>(i * 37);
      t[k * 4 + 1] = static_cast<uint8_t>(i * 11 + k * 3);
      t[k * 4 + 2] = static_cast<uint8_t>(i >> 4);
      t[k * 4 + 3] = 255;
    }
    env.thumbs.push_back(Image::MakeRaster(ImageInfo::Make(7, 7, ColorType::RGBA8888, AlphaType::Premul), t, 0, {}));
  }
  env.demo = std::make_unique<EffectsDemo>();
}

/// Clipped cards: runs of draws that share everything but an instance, and rounded clips.
void sceneCards(Canvas& c, Env&) {
  c.clearColor(RG_BLACK);
  Paint p;
  for (int i = 0; i < 400; i++) {
    c.save();
    c.translate(4.0f + 63.0f * static_cast<float>(i % 20), 4.0f + 35.0f * static_cast<float>(i / 20));
    c.clipRoundedRect(RRect {Rect::MakeXYWH(0, 0, 60, 32), Rounding(8.0f)});
    p.color = hsv(static_cast<float>(i) * 0.013f, 0.5f, 0.35f);
    c.drawRect(p, Rect::MakeXYWH(0, 0, 60, 32));
    for (int k = 0; k < 24; k++) {
      p.color = hsv(static_cast<float>(i + k) * 0.031f, 0.7f, 0.9f);
      const Rect r = Rect::MakeXYWH(6.0f + 8.0f * static_cast<float>(k % 6), 4.0f + 6.0f * static_cast<float>(k / 6), 6, 4);
      if (k & 1) {
        c.drawRoundedRect(p, RRect {r, Rounding(1.5f)});
      } else {
        c.drawRect(p, r);
      }
    }
    c.restore();
  }
}

/// A wall of thumbnails, every one a texture of its own: neighbouring batches differ in one
/// texture and nothing else, which is exactly what the canvas no longer binds again.
void sceneWall(Canvas& c, Env& env) {
  c.clearColor(RG_BLACK);
  for (size_t i = 0; i < env.thumbs.size(); i++) {
    c.drawImageRect(env.thumbs[i], Rect::MakeXYWH(3.0f + 16.0f * static_cast<float>(i % 79), 3.0f + 16.0f * static_cast<float>(i / 79), 13, 13),
                    SamplingOptions::Nearest());
  }
}

/// One of everything, interleaved so that every kind of batch follows every other kind:
/// shapes, gradients, text, paths, images with different samplers, shadows, layers, filters,
/// backdrops, blend modes that read the destination, clips of every kind.
void sceneMix(Canvas& c, Env& env) {
  c.clearColor(ColorF(0.10f, 0.11f, 0.13f, 1.0f));
  Paint p;

  // Shapes and gradients.
  for (int i = 0; i < 12; i++) {
    p = {};
    Gradient g;
    g.start = {0, 0};
    g.end = {90, 60};
    g.stop_count = 2;
    g.stops[0] = 0.0f;
    g.stops[1] = 1.0f;
    g.colors[0] = hsv(static_cast<float>(i) * 0.08f, 0.8f, 1.0f);
    g.colors[1] = hsv(static_cast<float>(i) * 0.08f + 0.3f, 0.8f, 0.6f);
    g.radial = (i % 3) == 2;
    p.color_source.fill = g;
    p.color = RG_WHITE;
    c.drawRoundedRect(p, RRect {Rect::MakeXYWH(20.0f + 100.0f * static_cast<float>(i), 20, 90, 60), Rounding(static_cast<float>(i) * 2.0f)});
    p = {};
    p.color = hsv(static_cast<float>(i) * 0.08f + 0.5f, 0.6f, 1.0f);
    p.style = PaintStyle::Stroke;
    p.stroke.width = 3.0f;
    c.drawCircle(p, {65.0f + 100.0f * static_cast<float>(i), 50}, 18);
  }

  // Images through different samplers, between text.
  p = {};
  p.color = RG_WHITE;
  for (int i = 0; i < 6; i++) {
    const float x = 20.0f + 205.0f * static_cast<float>(i);
    const SamplingOptions sampling = i % 3 == 0 ? SamplingOptions::Nearest() : (i % 3 == 1 ? SamplingOptions::Linear() : SamplingOptions {FilterQuality::Mipmap});
    c.drawImageRRect(env.photo, Rect {0, 0, 128, 128}, RRect {Rect::MakeXYWH(x, 100, 90, 90), Rounding(i % 2 ? 20.0f : 0.0f)}, sampling);
    c.drawText(p, env.font, {x + 96, 120}, "The quick brown fox");
    c.drawText(p, env.font, {x + 96, 140}, "jumps over 0123456789");
    c.drawImageRect(env.thumbs[static_cast<size_t>(i)], Rect::MakeXYWH(x + 96, 150, 40, 40), SamplingOptions::Nearest());
  }
  p.color = hsv(0.55f, 0.5f, 1.0f);
  c.drawText(p, env.big_font, {20, 260}, "regfx Vulkan = D3D12?");

  // Paths: fills and strokes.
  {
    Path star;
    for (int i = 0; i < 10; i++) {
      const float a = static_cast<float>(i) * 0.6283185f, r = i % 2 ? 22.0f : 52.0f;
      const Point pt {std::cos(a) * r, std::sin(a) * r};
      if (i == 0) {
        star.moveTo(pt);
      } else {
        star.lineTo(pt);
      }
    }
    star.close();
    Path wave;
    wave.moveTo(0, 0);
    wave.cubicTo(40, -60, 80, 60, 120, 0);
    wave.cubicTo(160, -60, 200, 60, 240, 0);
    for (int i = 0; i < 4; i++) {
      c.save();
      c.translate(760.0f + 130.0f * static_cast<float>(i), 250);
      c.rotate(static_cast<float>(i) * 0.3f);
      p = {};
      p.color = hsv(static_cast<float>(i) * 0.2f, 0.7f, 1.0f);
      c.drawPath(p, star);
      p.style = PaintStyle::Stroke;
      p.stroke.width = 3.0f;
      p.stroke.join = Join::Round;
      p.color = RG_WHITE;
      c.drawPath(p, star);
      c.restore();
    }
    p = {};
    p.style = PaintStyle::Stroke;
    p.stroke.width = 6.0f;
    p.stroke.cap = Cap::Round;
    p.color = hsv(0.9f, 0.7f, 1.0f);
    c.save();
    c.translate(20, 330);
    c.drawPath(p, wave);
    c.restore();
  }

  // Shadows, layers, filters.
  for (int i = 0; i < 4; i++) {
    const Rect box = Rect::MakeXYWH(300.0f + 150.0f * static_cast<float>(i), 300, 110, 70);
    BoxShadow shadow;
    shadow.offset = {4, 6};
    shadow.blur_radius = 6.0f + 8.0f * static_cast<float>(i);
    shadow.color = ColorF(0, 0, 0, 0.7f);
    shadow.inset = i == 3;
    p = {};
    p.color = hsv(0.6f + static_cast<float>(i) * 0.1f, 0.4f, 0.9f);
    if (!shadow.inset) {
      c.drawBoxShadow(RRect {box, Rounding(12.0f)}, shadow);
    }
    c.drawRoundedRect(p, RRect {box, Rounding(12.0f)});
    if (shadow.inset) {
      c.drawBoxShadow(RRect {box, Rounding(12.0f)}, shadow);
    }
  }
  {
    c.saveLayerAlpha(Rect::MakeXYWH(20, 400, 300, 140), 0.6f);
    p = {};
    p.color = hsv(0.0f, 0.8f, 1.0f);
    c.drawRect(p, Rect::MakeXYWH(20, 400, 180, 100));
    p.color = hsv(0.33f, 0.8f, 1.0f);
    c.drawCircle(p, {200, 480}, 60);
    c.drawImageRect(env.photo, Rect::MakeXYWH(120, 430, 80, 80));
    c.restore();

    LayerRec blur;
    blur.bounds = Rect::MakeXYWH(340, 400, 300, 140);
    blur.image_filter = ImageFilter::Blur(6.0f, 6.0f);
    c.saveLayer(blur);
    p.color = RG_WHITE;
    c.drawText(p, env.big_font, {350, 480}, "Blur");
    p.color = hsv(0.15f, 0.9f, 1.0f);
    c.drawRoundedRect(p, RRect {Rect::MakeXYWH(520, 420, 90, 90), Rounding(20.0f)});
    c.restore();

    LayerRec frosted;
    frosted.bounds = Rect::MakeXYWH(100, 80, 420, 150);
    frosted.backdrop = ImageFilter::Blur(8.0f, 8.0f);
    c.save();
    c.clipRoundedRect(RRect {Rect::MakeXYWH(100, 80, 420, 150), Rounding(24.0f)});
    c.saveLayer(frosted);
    p = {};
    p.color = ColorF(1, 1, 1, 0.18f);
    c.drawRect(p, Rect::MakeXYWH(100, 80, 420, 150));
    c.restore();
    c.restore();
  }

  // Blend modes: fixed function, coverage-sensitive (dual source) and with a destination read.
  {
    const BlendMode modes[] = {BlendMode::Plus, BlendMode::SrcIn, BlendMode::DstOut, BlendMode::Multiply,
                               BlendMode::Screen, BlendMode::Overlay, BlendMode::Difference, BlendMode::Xor};
    for (int i = 0; i < 8; i++) {
      const float x = 660.0f + 76.0f * static_cast<float>(i);
      p = {};
      p.color = hsv(static_cast<float>(i) * 0.12f, 0.8f, 0.9f);
      c.drawRect(p, Rect::MakeXYWH(x, 400, 60, 60));
      p.color = ColorF(0.9f, 0.6f, 0.2f, 0.8f);
      p.blend_mode = modes[i];
      c.drawCircle(p, {x + 40, 450}, 28);
      Paint image_paint;
      image_paint.color = RG_WHITE;
      image_paint.blend_mode = modes[i];
      c.drawImageRect(env.photo, Rect::MakeXYWH(x, 480, 60, 60), SamplingOptions::Linear(), &image_paint);
    }
  }

  // Clips: rotated rect, rounded rect, path, difference.
  {
    Path circle;
    circle.addCircle({0, 0}, 55);
    for (int i = 0; i < 4; i++) {
      c.save();
      c.translate(90.0f + 170.0f * static_cast<float>(i), 630);
      if (i == 0) {
        c.rotate(0.4f);
        c.clipRect(Rect {-50, -40, 50, 40});
      } else if (i == 1) {
        c.clipRoundedRect(RRect {Rect {-60, -45, 60, 45}, Rounding(22.0f)});
      } else if (i == 2) {
        c.clipPath(circle);
      } else {
        c.clipRect(Rect {-70, -50, 70, 50});
        c.clipRoundedRect(RRect {Rect {-30, -25, 30, 25}, Rounding(10.0f)}, ClipOp::Difference);
      }
      c.drawImageRect(env.photo, Rect {-80, -60, 80, 60});
      p = {};
      p.color = RG_WHITE;
      c.drawText(p, env.font, {-70, 0}, "clipped text clipped text");
      p.color = ColorF(0.2f, 0.9f, 0.5f, 0.6f);
      c.drawCircle(p, {30, 20}, 40);
      c.restore();
    }
  }

  c.save();
  c.translate(760, 560);
  env.demo->draw(c, {260, 80}, 1.25f, env.font);
  c.restore();
}

constexpr int CHURN_FRAMES = 300;

/// What a window that has been open for a while has done to the caches: text at sizes that
/// come and go (the glyph atlas grows by levels, starts over and lets its pages go), layers
/// whose size changes every frame (pooled textures are made, trimmed and destroyed), pictures
/// that are made, drawn once and dropped. The last frames draw one picture, the same on
/// every backend whatever came before - if a texture went away under a frame that was still
/// drawing with it, or a glyph lost its place, it is not that picture.
void sceneChurn(Canvas& c, Env& env) {
  const int f = env.frame;
  c.clearColor(ColorF(0.96f, 0.96f, 0.97f, 1.0f));
  Paint ink;
  ink.color = ColorF(0.1f, 0.1f, 0.12f, 1.0f);
  const char* pangram = "The quick brown fox jumps over the lazy dog 0123456789 ?!@#$%&";
  if (f < CHURN_FRAMES - 3) {
    const Font font(env.font.face, 9.0f + static_cast<float>(f % 48));
    for (int line = 0; line < 6; line++) {
      c.drawText(ink, font, {20.0f, 60.0f + static_cast<float>(line) * (font.size + 4.0f)}, pangram);
    }
    for (int i = 0; i < 4; i++) {
      const float x = 700.0f + 20.0f * static_cast<float>(i), y = 40.0f + 30.0f * static_cast<float>(i);
      const float w = 80.0f + static_cast<float>((f * 37 + i * 91) % 420), h = 60.0f + static_cast<float>((f * 23 + i * 57) % 260);
      LayerRec rec;
      rec.bounds = Rect::MakeXYWH(x, y, w, h);
      rec.alpha = 0.8f;
      if (i & 1) {
        rec.image_filter = ImageFilter::Blur(4.0f, 4.0f);
      }
      c.saveLayer(rec);
      Paint p;
      p.color = hsv(0.1f * static_cast<float>(i) + 0.003f * static_cast<float>(f), 0.7f, 0.9f);
      c.drawRoundedRect(p, RRect {Rect::MakeXYWH(x + 10, y + 10, w - 20, h - 20), Rounding(12.0f)});
      c.restore();
    }
    for (int i = 0; i < 3; i++) {
      const uint32_t n = 32u + static_cast<uint32_t>((f * 13 + i * 29) % 96);
      std::vector<uint8_t> px(static_cast<size_t>(n) * n * 4, 255);
      for (size_t k = 0; k < px.size(); k += 4) {
        px[k] = static_cast<uint8_t>(40 + f % 200);
        px[k + 1] = static_cast<uint8_t>(k / 4 % n * 255 / n);
        px[k + 2] = static_cast<uint8_t>(60 * i);
      }
      const regfx::Arc<Image> image = Image::MakeRaster(ImageInfo::Make(n, n, ColorType::RGBA8888), std::move(px));
      c.drawImageRect(image, Rect::MakeXYWH(40.0f + 140.0f * static_cast<float>(i), 500, 120, 120), SamplingOptions::Linear(), nullptr);
    }
    return;
  }
  const float sizes[3] = {13.0f, 21.0f, 34.0f};
  float y = 20.0f;
  for (float size : sizes) {
    const Font font(env.font.face, size);
    for (int line = 0; line < 3; line++) {
      y += size * 1.35f;
      c.drawText(ink, font, {20.0f, y}, pangram);
    }
    y += 10.0f;
  }
  LayerRec rec;
  rec.bounds = Rect::MakeXYWH(60, 380, 420, 240);
  rec.image_filter = ImageFilter::Blur(5.0f, 5.0f);
  c.saveLayer(rec);
  Paint p;
  p.color = ColorF(0.2f, 0.5f, 0.9f, 1.0f);
  c.drawRoundedRect(p, RRect {Rect::MakeXYWH(90, 410, 360, 180), Rounding(24.0f)});
  c.restore();
  c.drawImageRect(env.photo, Rect::MakeXYWH(560, 380, 240, 240));
}

/// Text with shadows: hard copies of the glyphs, and the filter graphs a soft shadow, a glow
/// and a spread shadow are made of, each through the layer the draw makes for itself.
void sceneTextShadow(Canvas& c, Env& env) {
  c.clearColor(ColorF(0.91f, 0.92f, 0.93f, 1.0f));
  Paint p;
  p.color = ColorF(0.10f, 0.11f, 0.13f, 1.0f);
  c.drawRect(p, Rect::MakeXYWH(0, 300, 1400, 400));
  if (!env.font) return;
  const Color ink = ColorF(0.12f, 0.12f, 0.14f, 1.0f);

  p = {};
  p.color = ColorF(0, 0, 0, 0.35f);
  c.drawText(p, env.big_font, {23, 83}, "Hard");
  p.color = ink;
  c.drawText(p, env.big_font, {20, 80}, "Hard");

  p.image_filter = ImageFilter::DropShadow(3, 4, 3, 3, ColorF(0, 0, 0, 0.6f));
  c.drawText(p, env.big_font, {200, 80}, "Soft");
  p.image_filter = ImageFilter::Merge({ImageFilter::DropShadowOnly(0, 6, 8, 8, ColorF(0, 0, 0, 0.5f)), nullptr});
  c.drawText(p, env.big_font, {380, 80}, "Merge");
  p.color = ColorF(0.1f, 0.3f, 0.9f, 0.4f);
  p.image_filter = ImageFilter::DropShadow(4, 4, 2, 2, ColorF(0, 0, 0, 0.6f));
  c.drawText(p, env.big_font, {600, 80}, "Alpha");

  p.color = ink;
  for (int i = 0; i < 6; i++) {
    p.image_filter = ImageFilter::DropShadow(0, 1, 0.5f + static_cast<float>(i) * 0.5f, 0.5f + static_cast<float>(i) * 0.5f, ColorF(0, 0, 0, 0.5f));
    c.drawText(p, env.font, {20.0f + 0.25f * static_cast<float>(i), 130.0f + 22.0f * static_cast<float>(i)}, "Thirteen pixel label with a soft shadow, 0123456789");
  }
  p.image_filter = ImageFilter::DropShadow(2, 3, 2, 2, ColorF(0, 0, 0, 0.6f));
  c.save();
  c.translate(420, 190);
  c.scale(1.5f, 1.5f);
  c.drawText(p, Font(env.font.face, 24), {0, 0}, "Scaled");
  c.restore();
  c.save();
  c.translate(600, 160);
  c.rotate(0.12f);
  c.drawText(p, Font(env.font.face, 28), {0, 0}, "Rotated shadow");
  c.restore();
  c.save();
  c.clipRect(Rect::MakeXYWH(430, 220, 200, 36));
  c.drawText(p, Font(env.font.face, 36), {420, 250}, "Clipped text");
  c.restore();

  p = {};
  p.color = RG_WHITE;
  p.image_filter = ImageFilter::DropShadow(0, 0, 8, 8, ColorF(0.2f, 0.9f, 1.0f, 1.0f));
  c.drawText(p, env.big_font, {20, 380}, "NEON");
  p.image_filter = ImageFilter::Merge(
      {ImageFilter::ColorFilter(ColorFilter::Blend(ColorF(1.0f, 0.45f, 0.1f, 1.0f), BlendMode::SrcIn),
                                ImageFilter::Offset(3, 4, ImageFilter::Blur(3, 3, TileMode::Decal, ImageFilter::Dilate(2, 2)))),
       nullptr});
  c.drawText(p, env.big_font, {250, 380}, "Spread");
  p.style = PaintStyle::Stroke;
  p.stroke.width = 1.5f;
  p.image_filter = ImageFilter::DropShadow(4, 4, 2, 2, ColorF(1.0f, 0.3f, 0.5f, 1.0f));
  c.drawText(p, env.big_font, {500, 380}, "Stroke");
}

struct Scene {
  const char* name;
  void (*draw)(Canvas&, Env&);
  bool timed;
  bool churn = false; // drawn by renderChurn
};

const Scene SCENES[] = {
    {"cards", sceneCards, true},
    {"wall", sceneWall, true},
    {"mix", sceneMix, true},
    {"text_shadow", sceneTextShadow, false},
    {"churn", sceneChurn, false, true},
};

struct Timing {
  double record = 0.0;
  double encode = 0.0;
  double submit = 0.0; // the queue takes the commands (OpenGL runs them here)
  double wait = 0.0;   // until the GPU is done with them
  double total = 0.0;
};

/// Draws `scene` for a few frames (uploads and caches settle) and returns the last picture;
/// with `timing`, more frames, timed.
auto render(Gpu& gpu, Env& env, const Scene& scene, Timing* timing) -> std::vector<uint8_t> {
  Device* device = gpu.device();
  auto cmd = device->createCommandBuffer();
  auto fence = device->createFence();
  Canvas canvas;
  canvas.setContext(env.context);
  const int warmup = 3, frames = timing ? 60 : 0;
  for (int f = 0; f < warmup + frames; f++) {
    const auto t0 = std::chrono::steady_clock::now();
    canvas.setSurface(gpu.surface());
    scene.draw(canvas, env);
    const auto t1 = std::chrono::steady_clock::now();
    cmd->reset();
    cmd->begin();
    const auto t2 = std::chrono::steady_clock::now();
    canvas.encodeCommands(cmd.get());
    const auto t3 = std::chrono::steady_clock::now();
    cmd->end();
    device->getGraphicsQueue()->submit(cmd.get(), fence.get());
    const auto t_submitted = std::chrono::steady_clock::now();
    fence->wait();
    fence->reset();
    const auto t4 = std::chrono::steady_clock::now();
    canvas.reset();
    env.context->resetTransientsBuffers();
    env.context->processEvents();
    if (timing && f >= warmup) {
      timing->record += std::chrono::duration<double, std::milli>(t1 - t0).count() / frames;
      timing->encode += std::chrono::duration<double, std::milli>(t3 - t2).count() / frames;
      timing->submit += std::chrono::duration<double, std::milli>(t_submitted - t3).count() / frames;
      timing->wait += std::chrono::duration<double, std::milli>(t4 - t_submitted).count() / frames;
      timing->total += std::chrono::duration<double, std::milli>(t4 - t0).count() / frames;
    }
  }
  device->getGraphicsQueue()->waitIdle();
  return gpu.readback();
}

/// CHURN_FRAMES frames of sceneChurn, two of them on their way through the GPU at a time as
/// an application has them: a frame is only waited for when its command buffer is needed
/// again, so what the frame before it let go of goes while that frame may still be drawn.
auto renderChurn(Gpu& gpu, Env& env) -> std::vector<uint8_t> {
  Device* device = gpu.device();
  regfx::Arc<CommandBuffer> cmds[2] = {device->createCommandBuffer(), device->createCommandBuffer()};
  regfx::Arc<Fence> fences[2] = {device->createFence(), device->createFence()};
  bool submitted[2] = {false, false};
  Canvas canvas;
  canvas.setContext(env.context);
  for (int f = 0; f < CHURN_FRAMES; f++) {
    const int k = f & 1;
    if (submitted[k]) {
      fences[k]->wait();
      fences[k]->reset();
    }
    env.frame = f;
    canvas.setSurface(gpu.surface());
    sceneChurn(canvas, env);
    cmds[k]->reset();
    cmds[k]->begin();
    canvas.encodeCommands(cmds[k].get());
    cmds[k]->end();
    device->getGraphicsQueue()->submit(cmds[k].get(), fences[k].get());
    submitted[k] = true;
    canvas.reset();
    env.context->resetTransientsBuffers();
    env.context->processEvents();
  }
  device->getGraphicsQueue()->waitIdle();
  return gpu.readback();
}

struct Session {
  std::unique_ptr<Context> context;
  std::unique_ptr<FtLibrary> ft;
  std::unique_ptr<FontManager> fonts;
  Env env;

  auto init(Gpu& gpu) -> bool {
    context.reset(Context::Create(gpu.device()));
    if (!context || !context->createObjects({nullptr, shaderLoader}, {nullptr, errorCallback})) return false;
    gpu.device()->getGraphicsQueue()->waitIdle();
    ft = std::make_unique<FtLibrary>();
    fonts = std::make_unique<FontManager>(ft.get(), gpu.device());
    context->setFontManager(fonts.get());
    env.context = context.get();
    std::vector<uint8_t> face_data;
    for (const char* path : FONT_PATHS) {
      face_data = loadFile(path);
      if (!face_data.empty()) break;
    }
    if (!face_data.empty()) {
      auto face = fonts->loadTypeface(face_data);
      env.font = Font(face, 13);
      env.big_font = Font(face, 56);
    }
    makeImages(env);
    return true;
  }
};

/// What an application gets wrong at shutdown and when it drops a frame, which must not
/// write into freed memory or destroy what the GPU is still using (run it under ASan and
/// the backend's validation): a canvas that outlives its context, a command buffer and a
/// fence that are let go of right after the submit.
inline void lifetimeChecks(Gpu& gpu) {
  Device* device = gpu.device();
  const auto draw = [](Canvas& canvas, Env& env) {
    canvas.clearColor(Color {0.08f, 0.08f, 0.1f, 1.0f});
    Paint paint;
    paint.color = Color {0.8f, 0.3f, 0.25f, 1.0f};
    Path path;
    path.moveTo(20, 20);
    path.lineTo(220, 40);
    path.quadTo(260, 200, 60, 180);
    path.close();
    canvas.drawPath(paint, path);
    canvas.drawRect(paint, Rect::MakeXYWH(300, 40, 120, 80));
    if (env.photo) canvas.drawImage(env.photo, {300, 160});
  };

  // 1. The context goes while the canvas holds a recording (and the context's path frame).
  {
    Canvas canvas;
    {
      Session session;
      if (!session.init(gpu)) return;
      canvas.setContext(session.context.get());
      canvas.setSurface(gpu.surface());
      draw(canvas, session.env);
      session.env = {};
    }
    // Recording and encoding with no context draw nothing.
    Env none;
    canvas.setSurface(gpu.surface());
    draw(canvas, none);
    auto cmd = device->createCommandBuffer();
    cmd->begin();
    canvas.encodeCommands(cmd.get());
    cmd->end();
    canvas.reset();
  }

  // 2. A canvas moved from one context to another, both of which then go before it.
  {
    Canvas canvas;
    for (int i = 0; i < 2; i++) {
      Session session;
      if (!session.init(gpu)) return;
      canvas.setContext(session.context.get());
      canvas.setSurface(gpu.surface());
      draw(canvas, session.env);
      session.env = {};
    }
  }

  // 3. The command buffer and the fence of a frame are dropped as soon as it is submitted.
  {
    Session session;
    if (!session.init(gpu)) return;
    for (int f = 0; f < 4; f++) {
      Canvas canvas;
      canvas.setContext(session.context.get());
      canvas.setSurface(gpu.surface());
      draw(canvas, session.env);
      auto cmd = device->createCommandBuffer();
      auto fence = device->createFence();
      cmd->begin();
      canvas.encodeCommands(cmd.get());
      cmd->end();
      device->getGraphicsQueue()->submit(cmd.get(), fence.get());
      cmd = nullptr;
      fence = nullptr;
      canvas.reset();
      session.context->resetTransientsBuffers();
      session.context->processEvents();
    }
    device->getGraphicsQueue()->waitIdle();
    session.env = {};
  }
  device->getGraphicsQueue()->waitIdle();
}

} // namespace regfx_compare
