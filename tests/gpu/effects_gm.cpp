// GM scenes for layers, effects, images and color management (ROADMAP P2 / P3 / P5).
//
// Renders each scene offscreen on D3D12 (debug layer on), reads the pixels back and writes
// <out_dir>/<scene>.png. Fails if the D3D12 debug layer reports errors or a numeric probe is
// off. Usage: regfx_effects_gm [out_dir]

#include <regfx/canvas.hpp>
#include <regfx/context.hpp>
#include <regfx/ftmgr.hpp>
#include <regfx/path.hpp>
#include <regfx/text.hpp>

#include "context_internal.hpp"
#include "path_raster.hpp"

#include "effects_demo.hpp"
#include "svg_demo.hpp"

#include "support/path_coverage.hpp"
#include "support/sampler.hpp"
#include "support/svg_scene.hpp"
#include "support/text_contrast_sheet.hpp"

#if defined(_WIN32) && defined(REGFX_GPU_D3D12)
#include <regfx/backend_d3d12.hpp>
#define NOGDI
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#endif

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace regfx;

namespace {

// ---------------------------------------------------------------------------------------------
// Minimal PNG writer (stored deflate blocks)
// ---------------------------------------------------------------------------------------------

auto crc32(const uint8_t* data, size_t len, uint32_t crc = 0) -> uint32_t {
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
  crc = ~crc;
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
  std::vector<uint8_t> ihdr = {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w),
                               uint8_t(h >> 24), uint8_t(h >> 16), uint8_t(h >> 8), uint8_t(h),
                               8, 6, 0, 0, 0};
  chunk("IHDR", ihdr);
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

void errorCallback(void*, std::string_view s) {
  std::fprintf(stderr, "regfx error: %.*s\n", static_cast<int>(s.size()), s.data());
}

// ---------------------------------------------------------------------------------------------
// Test content
// ---------------------------------------------------------------------------------------------

struct Env {
  Context* context = nullptr;
  Font font;
  Font big_font;
  regfx::Arc<Image> photo;      // synthetic "photo": hue wheel with detail
  regfx::Arc<Image> checker;    // 8x8 checker, for magnification
  regfx::Arc<Image> stripes;    // fine stripes, for minification / mipmaps
  regfx::Arc<Image> nine;       // nine-patch frame
  regfx::Arc<Image> alpha_mask; // Alpha8 star-ish mask
  regfx::Arc<Image> p3_red;     // Display P3 pure red
  regfx::Arc<FontCollection> collection; // holds `font`'s typeface, for paragraphs
  std::string family;
};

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

void makeImages(Env& env) {
  {
    const uint32_t n = 256;
    std::vector<uint8_t> px(n * n * 4);
    for (uint32_t y = 0; y < n; y++) {
      for (uint32_t x = 0; x < n; x++) {
        const float fx = (x + 0.5f) / n - 0.5f, fy = (y + 0.5f) / n - 0.5f;
        const float ang = std::atan2(fy, fx) / 6.2831853f + 0.5f;
        const float r = std::sqrt(fx * fx + fy * fy) * 2.0f;
        Color c = hsv(ang, std::min(r, 1.0f), 1.0f - 0.25f * ((x / 16 + y / 16) & 1));
        const float a = r < 1.0f ? 1.0f : 0.0f;
        uint8_t* p = &px[(y * n + x) * 4];
        p[0] = uint8_t(c.r * 255);
        p[1] = uint8_t(c.g * 255);
        p[2] = uint8_t(c.b * 255);
        p[3] = uint8_t(a * 255);
      }
    }
    ImageOptions o;
    o.mipmaps = true;
    env.photo = Image::MakeRaster(ImageInfo::Make(n, n, ColorType::RGBA8888), px.data(), 0, o);
  }
  {
    std::vector<uint8_t> px(8 * 8 * 4);
    for (int y = 0; y < 8; y++) {
      for (int x = 0; x < 8; x++) {
        const bool on = ((x ^ y) & 1) != 0;
        uint8_t* p = &px[(y * 8 + x) * 4];
        p[0] = on ? 240 : 30;
        p[1] = on ? 200 : 60;
        p[2] = on ? 60 : 160;
        p[3] = 255;
      }
    }
    env.checker = Image::MakeRaster(ImageInfo::Make(8, 8, ColorType::RGBA8888, AlphaType::Opaque), px.data());
  }
  {
    const uint32_t n = 512;
    std::vector<uint8_t> px(n * n);
    for (uint32_t y = 0; y < n; y++) {
      for (uint32_t x = 0; x < n; x++) {
        px[y * n + x] = ((x / 1 + y / 1) & 1) ? 255 : 0;
      }
    }
    ImageOptions o;
    o.mipmaps = true;
    env.stripes = Image::MakeRaster(ImageInfo::Make(n, n, ColorType::Gray8, AlphaType::Opaque), px.data(), 0, o);
  }
  {
    const uint32_t n = 48;
    std::vector<uint8_t> px(n * n * 4);
    for (uint32_t y = 0; y < n; y++) {
      for (uint32_t x = 0; x < n; x++) {
        const uint32_t d = std::min(std::min(x, n - 1 - x), std::min(y, n - 1 - y));
        uint8_t* p = &px[(y * n + x) * 4];
        const bool border = d < 4;
        const bool inner = d >= 12;
        p[0] = border ? 250 : (inner ? 70 : 140);
        p[1] = border ? 120 : (inner ? 80 : 160);
        p[2] = border ? 40 : (inner ? 110 : 200);
        p[3] = 255;
      }
    }
    env.nine = Image::MakeRaster(ImageInfo::Make(n, n, ColorType::RGBA8888), px.data());
  }
  {
    const uint32_t n = 64;
    std::vector<uint8_t> px(n * n);
    for (uint32_t y = 0; y < n; y++) {
      for (uint32_t x = 0; x < n; x++) {
        const float fx = (x + 0.5f) / n * 2 - 1, fy = (y + 0.5f) / n * 2 - 1;
        const float r = std::sqrt(fx * fx + fy * fy);
        const float a = std::atan2(fy, fx);
        const float star = 0.55f + 0.35f * std::cos(5 * a);
        px[y * n + x] = static_cast<uint8_t>(std::clamp((star - r) * 32.0f, 0.0f, 1.0f) * 255);
      }
    }
    env.alpha_mask = Image::MakeRaster(ImageInfo::Make(n, n, ColorType::Alpha8, AlphaType::Premul), px.data());
  }
  {
    uint8_t red[4] = {255, 0, 0, 255};
    std::vector<uint8_t> px;
    for (int i = 0; i < 16; i++) {
      px.insert(px.end(), red, red + 4);
    }
    env.p3_red = Image::MakeRaster(ImageInfo::Make(4, 4, ColorType::RGBA8888, AlphaType::Opaque, ColorSpace::DisplayP3()), px.data());
  }
}

void label(Canvas& c, Env& env, float x, float y, const char* text) {
  Paint p;
  p.color = ColorF(0.85f, 0.87f, 0.9f);
  c.drawText(p, env.font, {x, y}, text);
}

void background(Canvas& c, float w, float h) {
  c.clearColor(Color8(24, 26, 32));
  Paint p;
  p.color = Color8(34, 37, 46);
  for (int y = 0; y < h; y += 40) {
    for (int x = ((y / 40) & 1) * 40; x < w; x += 80) {
      c.drawRect(p, Rect::MakeXYWH(float(x), float(y), 40, 40));
    }
  }
}

void colorfulStuff(Canvas& c, float x, float y, float w, float h) {
  Paint p;
  for (int i = 0; i < 7; i++) {
    p.color = hsv(i / 7.0f, 0.8f, 1.0f);
    c.drawCircle(p, {x + 30 + i * (w - 60) / 6.0f, y + h * 0.5f + std::sin(i * 1.3f) * h * 0.25f}, 26);
  }
  p.color = RG_WHITE;
  for (int i = 0; i < 12; i++) {
    c.drawRect(p, Rect::MakeXYWH(x + i * w / 12.0f, y + 6, 3, h - 12));
  }
}

// --- Paths -----------------------------------------------------------------------------------

auto starPath(float cx, float cy, float r, int points = 5) -> Path {
  Path p;
  for (int i = 0; i < points; i++) {
    const float a = -1.5707963f + 6.2831853f * static_cast<float>(i * 2 % points) / static_cast<float>(points);
    const Point pt {cx + r * std::cos(a), cy + r * std::sin(a)};
    if (i == 0) {
      p.moveTo(pt);
    } else {
      p.lineTo(pt);
    }
  }
  p.close();
  return p;
}

auto blobPath(float cx, float cy, float r, int seed) -> Path {
  Path p;
  const int n = 7;
  auto rad = [&](int k) { return r * (0.75f + 0.25f * std::sin(static_cast<float>(k * 37 + seed * 11))); };
  Point prev {cx + rad(0), cy};
  p.moveTo(prev);
  for (int k = 1; k <= n; k++) {
    const float a0 = 6.2831853f * static_cast<float>(k - 1) / n, a1 = 6.2831853f * static_cast<float>(k) / n;
    const float rr = rad(k % n);
    const Point end {cx + rr * std::cos(a1), cy + rr * std::sin(a1)};
    const float h = r * 0.35f;
    p.cubicTo({prev.x - h * std::sin(a0), prev.y + h * std::cos(a0)}, {end.x + h * std::sin(a1), end.y - h * std::cos(a1)}, end);
    prev = end;
  }
  p.close();
  return p;
}

auto wavePath(float x, float y, float w, float amp) -> Path {
  Path p;
  p.moveTo(x, y);
  const int n = 6;
  for (int i = 0; i < n; i++) {
    const float x0 = x + w * static_cast<float>(i) / n, x1 = x + w * static_cast<float>(i + 1) / n;
    p.quadTo((x0 + x1) * 0.5f, y + ((i & 1) ? amp : -amp), x1, y);
  }
  return p;
}

void scenePaths(Canvas& c, Env& env) {
  background(c, 900, 600);
  Paint p;

  label(c, env, 20, 24, "fill: non-zero / even-odd");
  Path star = starPath(90, 110, 70);
  p.color = Color8(255, 196, 60);
  c.drawPath(p, star);
  star = starPath(250, 110, 70);
  star.setFillRule(FillRule::EvenOdd);
  p.color = Color8(90, 200, 255);
  c.drawPath(p, star);

  label(c, env, 340, 24, "cubics, gradients, alpha");
  Path blob = blobPath(420, 110, 70, 1);
  Gradient g;
  g.start = {350, 40};
  g.end = {490, 180};
  g.stop_count = 3;
  g.stops[0] = 0.0f; g.stops[1] = 0.5f; g.stops[2] = 1.0f;
  g.colors[0] = Color8(255, 80, 120); g.colors[1] = Color8(255, 220, 90); g.colors[2] = Color8(60, 120, 255);
  Paint gp;
  gp.color = RG_WHITE;
  gp.color_source.fill = g;
  c.drawPath(gp, blob);
  Gradient rg;
  rg.radial = true;
  rg.start = {590, 110};
  rg.end = {660, 110};
  rg.stop_count = 2;
  rg.colors[0] = Color8(255, 255, 255); rg.colors[1] = Color8(120, 40, 200);
  gp.color_source.fill = rg;
  c.drawPath(gp, blobPath(590, 110, 70, 5));
  p.color = ColorF(0.2f, 1.0f, 0.5f, 0.5f);
  c.drawPath(p, blobPath(760, 100, 60, 2));
  p.color = ColorF(1.0f, 0.3f, 0.3f, 0.5f);
  c.drawPath(p, blobPath(800, 130, 60, 3));

  label(c, env, 20, 214, "strokes: butt/miter, round/round, square/bevel, hairline");
  const Cap caps[3] = {Cap::Butt, Cap::Round, Cap::Square};
  const Join joins[3] = {Join::Miter, Join::Round, Join::Bevel};
  for (int i = 0; i < 3; i++) {
    Path z;
    const float x = 30.0f + static_cast<float>(i) * 200.0f;
    z.moveTo(x, 300);
    z.lineTo(x + 40, 240);
    z.lineTo(x + 80, 300);
    z.lineTo(x + 120, 240);
    z.lineTo(x + 160, 300);
    Paint sp;
    sp.style = PaintStyle::Stroke;
    sp.stroke.width = 14;
    sp.stroke.cap = caps[i];
    sp.stroke.join = joins[i];
    sp.color = hsv(0.55f + 0.12f * static_cast<float>(i), 0.6f, 1.0f);
    c.drawPath(sp, z);
    sp.stroke.width = 0;
    sp.color = RG_BLACK;
    c.drawPath(sp, z);
  }
  {
    Paint sp;
    sp.style = PaintStyle::Stroke;
    sp.color = RG_WHITE;
    for (int i = 0; i < 6; i++) {
      sp.stroke.width = 0.5f + static_cast<float>(i);
      sp.stroke.cap = Cap::Round;
      c.drawPath(sp, wavePath(640, 235.0f + static_cast<float>(i) * 13.0f, 230, 14));
    }
  }

  label(c, env, 20, 344, "transforms, rounded clip, dashed-size detail, blend modes");
  c.save();
  c.translate(110, 470);
  for (int i = 0; i < 12; i++) {
    c.save();
    c.rotate(static_cast<float>(i) * 0.5235988f);
    c.scale(1.0f, 0.35f);
    Path petal;
    petal.addOval({10, -30, 100, 30});
    p.color = hsv(static_cast<float>(i) / 12.0f, 0.7f, 1.0f).alpha(0.8f);
    c.drawPath(p, petal);
    c.restore();
  }
  c.restore();

  c.save();
  c.clipRoundedRect({Rect::MakeXYWH(240, 370, 200, 200), Rounding(40)});
  p.color = Color8(250, 250, 255);
  c.drawPath(p, starPath(340, 470, 150, 7));
  c.restore();

  // Tiny shapes: glyph-sized geometry stays crisp.
  for (int j = 0; j < 6; j++) {
    for (int i = 0; i < 12; i++) {
      p.color = hsv(static_cast<float>(i + j) / 18.0f, 0.5f, 1.0f);
      c.drawPath(p, starPath(470.0f + static_cast<float>(i) * 16.3f, 380.0f + static_cast<float>(j) * 16.7f, 3.0f + static_cast<float>(j), 5));
    }
  }
  {
    Path ring;
    ring.addCircle({570, 530}, 34);
    ring.addCircle({570, 530}, 20);
    ring.setFillRule(FillRule::EvenOdd);
    p.color = Color8(255, 255, 255);
    c.drawPath(p, ring);
    Path rr;
    rr.addRRect({Rect::MakeXYWH(620, 498, 40, 64), Rounding(4, 20, 20, 4)});
    c.drawPath(p, rr);
  }

  // Coverage-sensitive and advanced blend modes go through the same paths as SDF shapes.
  Paint base;
  base.color = Color8(255, 255, 0);
  c.drawRect(base, Rect::MakeXYWH(690, 370, 190, 200));
  Paint bm;
  bm.color = ColorF(0.0f, 0.4f, 1.0f, 1.0f);
  bm.blend_mode = BlendMode::SrcOut;
  c.drawPath(bm, starPath(740, 420, 44));
  bm.blend_mode = BlendMode::Multiply;
  c.drawPath(bm, starPath(830, 420, 44));
  bm.blend_mode = BlendMode::Clear;
  c.drawPath(bm, starPath(740, 520, 44));
  bm.blend_mode = BlendMode::SrcOver;
  bm.mask_filter = MaskFilter::Blur(BlurStyle::Normal, 4.0f);
  c.drawPath(bm, starPath(830, 520, 40));
}

// Rounded clips (and a shape) asked for with radii larger than half the shorter side: they
// are fitted to it, so a large radius makes a capsule end. Whole fills under such a clip, and
// pieces that reach one corner, one edge or nothing of its outline, upright and turned.
void sceneClipsLargeRadii(Canvas& c, Env& env) {
  background(c, 900, 600);
  Paint p;
  auto stripes = [&](float x, float y, float w, float h) {
    for (int i = 0; i < 14; i++) {
      p.color = hsv(static_cast<float>(i) / 14.0f, 0.75f, 1.0f);
      c.drawRect(p, Rect::MakeXYWH(x + static_cast<float>(i) * w / 14.0f, y, w / 14.0f, h));
    }
    p.color = ColorF(0, 0, 0, 0.35f);
    c.drawCircle(p, {x + w * 0.5f, y + h * 0.5f}, h * 0.3f);
  };
  // Pieces that reach one corner, one edge each, and nothing of the outline.
  auto pieces = [&](float x, float y, float w, float h) {
    p.color = ColorF(0.9f, 0.2f, 0.2f, 1.0f);
    c.drawRect(p, Rect::MakeXYWH(x - 6, y - 6, 34, 30));
    p.color = ColorF(0.2f, 0.6f, 0.9f, 1.0f);
    c.drawRect(p, Rect::MakeXYWH(x + w - 22, y + h * 0.5f - 8, 40, 16));
    p.color = ColorF(0.2f, 0.75f, 0.3f, 1.0f);
    c.drawRect(p, Rect::MakeXYWH(x + w * 0.5f - 20, y + h - 12, 40, 30));
    p.color = ColorF(0.95f, 0.75f, 0.1f, 1.0f);
    c.drawRect(p, Rect::MakeXYWH(x - 10, y + h - 20, 22, 14));
    p.color = ColorF(0.5f, 0.3f, 0.8f, 1.0f);
    c.drawRoundedRect(p, RRect {Rect::MakeXYWH(x + w * 0.5f - 18, y + h * 0.5f - 10, 36, 20), Rounding(6)});
  };

  label(c, env, 20, 24, "radii larger than the rect takes: capsule / one corner / turned / stretched / turned draws");
  c.save();
  c.clipRoundedRect(RRect {Rect::MakeXYWH(20.5f, 40.5f, 200, 60), Rounding(45)});
  stripes(10, 30, 230, 90);
  c.restore();

  c.save();
  c.clipRoundedRect(RRect {Rect::MakeXYWH(250.5f, 40.25f, 200, 60), Rounding(45, 0, 0, 0)});
  stripes(240, 30, 230, 90);
  c.restore();

  c.save();
  c.clipRoundedRect(RRect {Rect::MakeXYWH(480.5f, 40.25f, 200, 60), Rounding(45, 0, 0, 0)});
  pieces(480.5f, 40.25f, 200, 60);
  c.restore();

  c.save();
  c.clipRoundedRect(RRect {Rect::MakeXYWH(700, 40, 180, 60), Rounding(0, 50, 50, 0)});
  pieces(700, 40, 180, 60);
  label(c, env, 730, 76, "text under the clip");
  c.restore();

  c.save();
  c.translate(130, 240);
  c.rotate(0.35f);
  c.clipRoundedRect(RRect {Rect::MakeXYWH(-100, -35, 200, 70), Rounding(60, 0, 0, 60)});
  stripes(-120, -60, 240, 120);
  c.restore();

  c.save();
  c.translate(380, 240);
  c.rotate(-0.2f);
  c.clipRoundedRect(RRect {Rect::MakeXYWH(-100, -35, 200, 70), Rounding(50, 0, 0, 0)});
  pieces(-100, -35, 200, 70);
  c.restore();

  c.save();
  c.translate(530, 190);
  c.scale(1.6f, 0.7f);
  c.clipRoundedRect(RRect {Rect::MakeXYWH(0, 0, 200, 140), Rounding(90, 0, 0, 0)});
  stripes(-10, -10, 220, 160);
  c.restore();

  // Draws turned against an upright clip.
  c.save();
  c.clipRoundedRect(RRect {Rect::MakeXYWH(40.5f, 340.5f, 260, 80), Rounding(55, 0, 0, 0)});
  c.translate(170, 380);
  c.rotate(0.5f);
  stripes(-160, -40, 320, 80);
  c.restore();

  // A clip inside a clip, and a path and an image-like gradient under one.
  c.save();
  c.clipRoundedRect(RRect {Rect::MakeXYWH(340.25f, 340.75f, 240, 80), Rounding(60, 0, 0, 60)});
  c.clipRoundedRect(RRect {Rect::MakeXYWH(380, 330, 240, 70), Rounding(0, 50, 0, 0)});
  stripes(330, 320, 300, 110);
  c.restore();

  c.save();
  c.clipRoundedRect(RRect {Rect::MakeXYWH(640.5f, 340.5f, 220, 80), Rounding(55)});
  p.color = ColorF(0.15f, 0.4f, 0.8f, 1.0f);
  c.drawPath(p, starPath(750, 380, 90));
  c.restore();
  // The same radii on a shape: it is the shape of the clip.
  p.color = ColorF(1.0f, 1.0f, 1.0f, 0.5f);
  c.drawRoundedRect(p, RRect {Rect::MakeXYWH(660.5f, 430.5f, 180, 24), Rounding(1000)});

  // Many pieces along the outline of one clip: small masks shared between them.
  c.save();
  c.clipRoundedRect(RRect {Rect::MakeXYWH(40.5f, 460.5f, 820, 110), Rounding(80, 0, 0, 0)});
  for (int i = 0; i < 40; i++) {
    p.color = hsv(static_cast<float>(i) / 40.0f, 0.6f, 0.95f);
    const float x = 30.0f + static_cast<float>(i) * 21.0f;
    c.drawRect(p, Rect::MakeXYWH(x, 450, 16, 26));
    c.drawRect(p, Rect::MakeXYWH(x, 556, 16, 26));
    c.drawRect(p, Rect::MakeXYWH(x, 500, 16, 30));
  }
  c.restore();
}

void scenePathsClip(Canvas& c, Env& env) {
  background(c, 900, 600);
  Paint p;

  auto stripes = [&](float x, float y, float w, float h) {
    for (int i = 0; i < 14; i++) {
      p.color = hsv(static_cast<float>(i) / 14.0f, 0.75f, 1.0f);
      c.drawRect(p, Rect::MakeXYWH(x + static_cast<float>(i) * w / 14.0f, y, w / 14.0f, h));
    }
    p.color = ColorF(0, 0, 0, 0.35f);
    c.drawCircle(p, {x + w * 0.5f, y + h * 0.5f}, h * 0.3f);
  };

  label(c, env, 20, 24, "clipPath: intersect / difference / even-odd / nested with rotated rrect");
  c.save();
  c.clipPath(starPath(110, 130, 95));
  stripes(10, 30, 200, 200);
  c.restore();

  c.save();
  c.clipRect(Rect::MakeXYWH(230, 35, 200, 190));
  c.clipPath(blobPath(330, 130, 70, 3), ClipOp::Difference);
  stripes(230, 30, 200, 200);
  c.restore();

  c.save();
  Path ring;
  ring.addCircle({550, 130}, 95);
  ring.addCircle({550, 130}, 55);
  ring.addRect({520, 100, 580, 160});
  ring.setFillRule(FillRule::EvenOdd);
  c.clipPath(ring);
  stripes(450, 30, 200, 200);
  c.restore();

  c.save();
  c.translate(770, 130);
  c.rotate(0.5f);
  c.clipRoundedRect({Rect::MakeXYWH(-80, -60, 160, 120), Rounding(30)});
  c.rotate(-0.5f);
  c.clipPath(starPath(0, 0, 100, 7));
  c.translate(-770, -130);
  stripes(670, 30, 200, 200);
  c.restore();

  label(c, env, 20, 264, "dashes: butt / round / square, dots, phase, curves, closed contour");
  const Cap caps[3] = {Cap::Butt, Cap::Round, Cap::Square};
  for (int i = 0; i < 3; i++) {
    Paint sp;
    sp.style = PaintStyle::Stroke;
    sp.stroke.width = 8;
    sp.stroke.cap = caps[i];
    sp.stroke.dash = Dash(24, 16);
    sp.color = hsv(0.55f + 0.1f * static_cast<float>(i), 0.6f, 1.0f);
    Path l;
    l.moveTo(30, 290.0f + static_cast<float>(i) * 22.0f);
    l.lineTo(430, 290.0f + static_cast<float>(i) * 22.0f);
    c.drawPath(sp, l);
  }
  {
    Paint sp;
    sp.style = PaintStyle::Stroke;
    sp.color = RG_WHITE;
    sp.stroke.width = 6;
    sp.stroke.cap = Cap::Round;
    sp.stroke.dash = Dash(0, 14);
    c.drawPath(sp, wavePath(30, 380, 400, 30));
    sp.stroke.width = 3;
    sp.stroke.cap = Cap::Butt;
    sp.stroke.dash = Dash();
    sp.stroke.dash.count = 4;
    sp.stroke.dash.intervals[0] = 18;
    sp.stroke.dash.intervals[1] = 6;
    sp.stroke.dash.intervals[2] = 3;
    sp.stroke.dash.intervals[3] = 6;
    sp.color = Color8(255, 200, 80);
    c.drawPath(sp, wavePath(30, 440, 400, 30));
    for (int i = 0; i < 4; i++) {
      sp.stroke.dash = Dash(20, 20, static_cast<float>(i) * 10.0f);
      sp.stroke.width = 5;
      sp.color = hsv(static_cast<float>(i) * 0.2f, 0.6f, 1.0f);
      Path l;
      l.moveTo(30, 490.0f + static_cast<float>(i) * 14.0f);
      l.lineTo(430, 490.0f + static_cast<float>(i) * 14.0f);
      c.drawPath(sp, l);
    }
  }
  {
    Paint sp;
    sp.style = PaintStyle::Stroke;
    sp.color = Color8(120, 255, 180);
    sp.stroke.width = 10;
    sp.stroke.join = Join::Round;
    sp.stroke.dash = Dash(40, 14, 20);
    Path sq;
    sq.addRRect({Rect::MakeXYWH(470, 290, 170, 130), Rounding(30)});
    c.drawPath(sp, sq);
    sp.stroke.width = 4;
    sp.stroke.cap = Cap::Round;
    sp.stroke.dash = Dash(1, 9);
    sp.color = Color8(255, 120, 160);
    Path circle;
    circle.addCircle({555, 500}, 60);
    c.drawPath(sp, circle);
    sp.stroke.width = 12;
    sp.stroke.cap = Cap::Butt;
    sp.stroke.dash = Dash(3, 3);
    sp.color = Color8(140, 170, 255);
    c.drawPath(sp, blobPath(770, 420, 110, 6));
    sp.stroke.width = 0;
    sp.stroke.dash = Dash(6, 4);
    sp.color = RG_WHITE;
    c.drawPath(sp, starPath(770, 420, 70));
  }
}

// --- Scenes ----------------------------------------------------------------------------------

// Text quality sheet: the same lines dark-on-light and light-on-dark over a range of sizes,
// fractional baselines, then transformed / stroked / path-rendered text.
void sceneText(Canvas& c, Env& env) {
  c.clearColor(RG_WHITE);
  Paint dark_bg;
  dark_bg.color = Color8(18, 18, 20);
  c.drawRect(dark_bg, Rect::MakeXYWH(450, 0, 450, 600));
  if (!env.font) return;
  const char* sample = "Hamburgefonstiv illumination 0123456789 fi ffl";
  const float sizes[] = {9, 10, 11, 12, 13, 14, 16, 18, 24, 32};
  for (int side = 0; side < 2; side++) {
    Paint p;
    p.color = side == 0 ? Color8(0, 0, 0) : Color8(255, 255, 255);
    const float x0 = side == 0 ? 12.0f : 462.0f;
    float y = 18.0f;
    for (float size : sizes) {
      Font f(env.font.face, size);
      c.save();
      c.clipRect(Rect::MakeXYWH(x0 - 4, 0, 440, 600));
      c.drawText(p, f, {x0, y}, sample);
      c.restore();
      y += size * 1.35f + 2.0f;
    }
    // Fractional baselines and pen positions: every line must look the same weight.
    Font f13(env.font.face, 13);
    for (int i = 0; i < 4; i++) {
      c.drawText(p, f13, {x0 + i * 0.25f, y + i * 16.25f}, "Fractional origin: minimum illumination");
    }
    y += 4 * 16.25f + 6.0f;
    // Scaled by the matrix (1.5x) and rotated.
    c.save();
    c.translate(x0, y + 10);
    c.scale(1.5f, 1.5f);
    c.drawText(p, f13, {0, 0}, "Scaled 1.5x by the matrix");
    c.restore();
    y += 34.0f;
    c.save();
    c.translate(x0, y);
    c.rotate(0.12f);
    c.drawText(p, Font(env.font.face, 18), {0, 0}, "Rotated text stays sharp");
    c.restore();
    y += 70.0f;
    Paint stroke = p;
    stroke.style = PaintStyle::Stroke;
    stroke.stroke.width = 1.25f;
    c.drawText(stroke, Font(env.font.face, 40), {x0, y}, "Stroke");
    Font pf(env.font.face, 40);
    pf.mode = FontMode::Path;
    c.drawText(p, pf, {x0 + 150, y}, "Path");
    Font pf13(env.font.face, 13);
    pf13.mode = FontMode::Path;
    c.drawText(p, pf13, {x0 + 250, y}, "Path renderer at 13 px");
    c.drawText(p, f13, {x0 + 250, y - 18}, "Atlas renderer at 13 px");
  }
}

// The sheet tests/reference/skia_text_ref.cpp draws with Skia (see text_contrast_sheet.hpp).
void sceneTextContrast(Canvas& c, Env& env) {
  using namespace contrast_sheet;
  c.clearColor(RG_BLACK);
  if (!env.font) return;
  // Plain advance sums, like SkCanvas::drawSimpleText.
  const FontFeature plain[] = {{CreateAxisTag("kern"), 0}, {CreateAxisTag("liga"), 0}, {CreateAxisTag("clig"), 0},
                               {CreateAxisTag("calt"), 0}};
  for (int p = 0; p < 4; p++) {
    const Panel& panel = PANELS[p];
    const float px = static_cast<float>((p % 2) * PANEL_W);
    const float py = static_cast<float>((p / 2) * PANEL_H);
    Paint bg;
    bg.color = Color8(panel.background.r, panel.background.g, panel.background.b);
    c.drawRect(bg, Rect::MakeXYWH(px, py, PANEL_W, PANEL_H));
    Paint paint;
    paint.color = Color8(panel.text.r, panel.text.g, panel.text.b);
    int row = 0;
    for (float size : SIZES) {
      Font font(env.font.face, size);
      ShapedText shaped = ShapeText(nullptr, font, SAMPLE, plain);
      c.drawGlyphs(paint, font, {px + LEFT, py + rowBaseline(row)}, shaped.glyphs, shaped.positions);
      row++;
    }
  }
}

// How the font's own spacing settings change a line (run with REGFX_GM_FONT set to a font that
// has an `opsz` axis and a `trak` table, e.g. SF Pro): optical size and tracking on and off.
void sceneTextOptical(Canvas& c, Env& env) {
  c.clearColor(RG_WHITE);
  if (!env.font) return;
  const char* sample = "Hamburgevons minimum illumination 0123";
  VariationAxisInfo opsz;
  bool has_opsz = false;
  for (const auto& axis : env.font.face->getVariationAxes()) {
    if (axis.tag == CreateAxisTag("opsz")) {
      opsz = axis;
      has_opsz = true;
    }
  }
  const FontFeature no_trak[] = {{CreateAxisTag("trak"), 0}};
  Paint ink;
  ink.color = Color8(0, 0, 0);
  Paint note;
  note.color = Color8(150, 30, 30);
  float y = 24.0f;
  for (float size : {11.0f, 13.0f, 15.0f, 17.0f, 20.0f}) {
    struct Row {
      const char* label;
      bool auto_opsz;
      bool trak;
    };
    const Row rows[] = {{"opsz auto + trak (regfx)", true, true},
                        {"opsz default + trak", false, true},
                        {"opsz auto, no trak", true, false},
                        {"opsz default, no trak", false, false}};
    for (const Row& row : rows) {
      Font font(env.font.face, size);
      if (!row.auto_opsz && has_opsz) {
        font.axes = {{opsz.tag, opsz.def}};
      }
      ShapedText shaped = ShapeText(nullptr, font, sample, row.trak ? std::span<const FontFeature>() : no_trak);
      c.drawGlyphs(ink, font, {12, y}, shaped.glyphs, shaped.positions);
      char text[96];
      std::snprintf(text, sizeof(text), "%.0f px  %s  = %.1f px wide", size, row.label, shaped.width);
      c.drawText(note, Font(env.font.face, 11), {520, y}, text);
      y += size * 1.25f + 3.0f;
    }
    y += 8.0f;
  }
}

void sceneShadows(Canvas& c, Env& env) {
  background(c, 900, 600);
  label(c, env, 20, 30, "BoxShadow (analytic): outer, spread, offset, inset, clip_to_box=false; MaskFilter styles");
  struct S {
    BoxShadow s;
    const char* name;
  };
  std::vector<S> shadows = {
      {{{0, 8}, 24, 0, ColorF(0, 0, 0, 0.6f), false, true}, "drop"},
      {{{0, 0}, 8, 10, ColorF(0.3f, 0.6f, 1.0f, 0.9f), false, true}, "glow+spread"},
      {{{12, 12}, 0, 0, ColorF(1, 0.4f, 0.2f, 1), false, true}, "hard"},
      {{{6, 6}, 16, 0, ColorF(0, 0, 0, 0.8f), true, true}, "inset"},
      {{{0, 10}, 30, -6, ColorF(0, 0, 0, 0.9f), false, false}, "unclipped"},
  };
  for (size_t i = 0; i < shadows.size(); i++) {
    const float x = 40 + i * 170.0f, y = 80;
    RRect box {Rect::MakeXYWH(x, y, 120, 90), Rounding(18)};
    c.drawBoxShadow(box, shadows[i].s);
    Paint p;
    p.color = i == 4 ? ColorF(0.95f, 0.95f, 1.0f, 0.35f) : Color8(236, 238, 245);
    c.drawRoundedRect(p, box);
    if (i == 3) {
      c.drawBoxShadow(box, shadows[i].s);
    }
    label(c, env, x, y + 125, shadows[i].name);
  }
  const BlurStyle styles[] = {BlurStyle::Normal, BlurStyle::Solid, BlurStyle::Outer, BlurStyle::Inner};
  const char* names[] = {"Normal", "Solid", "Outer", "Inner"};
  for (int i = 0; i < 4; i++) {
    Paint p;
    p.color = hsv(i / 4.0f + 0.05f, 0.7f, 1.0f);
    p.mask_filter = MaskFilter::Blur(styles[i], 10);
    const float x = 60 + i * 210.0f;
    c.drawRoundedRect(p, {Rect::MakeXYWH(x, 300, 140, 100), Rounding(30, 4, 4, 30)});
    label(c, env, x, 450, names[i]);
  }
  // Rotated + scaled shadow
  c.save();
  c.translate(450, 530);
  c.rotate(0.3f);
  c.scale(1.5f, 1.0f);
  c.drawBoxShadow({Rect::MakeXYWH(-60, -25, 120, 50), Rounding(25)}, {{0, 6}, 18, 0, ColorF(0, 0, 0, 0.7f)});
  Paint p;
  p.color = Color8(255, 210, 90);
  c.drawRoundedRect(p, {Rect::MakeXYWH(-60, -25, 120, 50), Rounding(25)});
  c.restore();
}

// Coverage-sensitive Porter-Duff modes (regfx::isCoverageUnsafeBlendMode). Their
// fixed-function form would also change pixels the shape does not cover, so they are drawn
// either with dual-source blending (one pass) or through two offscreen layers. The colours are
// chosen so that the expected result is the same in any working colour space: every component
// is 0 or 1, and both the source and the destination are opaque.
//
//   dst = yellow (1,1,0,1), src = magenta (1,0,1,1), full coverage
//     Clear    -> 0            SrcOut  -> src * (1 - Da) = 0
//     Src      -> magenta      DstATop -> dst * Sa = yellow
//     SrcIn    -> src * Da = magenta   Modulate -> src * dst = red
//     DstIn    -> dst * Sa = yellow
// Outside the shape the destination must survive unchanged (yellow) in all seven cases.
constexpr BlendMode COVERAGE_MODES[] = {
    BlendMode::Clear, BlendMode::Src, BlendMode::SrcIn, BlendMode::DstIn,
    BlendMode::SrcOut, BlendMode::DstATop, BlendMode::Modulate,
};
constexpr const char* COVERAGE_MODE_NAMES[] = {"Clear", "Src", "SrcIn", "DstIn", "SrcOut", "DstATop", "Modulate"};
constexpr Color COVERAGE_EXPECT[] = {
    {0, 0, 0, 0}, {1, 0, 1, 1}, {1, 0, 1, 1}, {1, 1, 0, 1}, {0, 0, 0, 0}, {1, 1, 0, 1}, {1, 0, 0, 1},
};
constexpr float COVERAGE_CELL = 120.0f;

void sceneBlendCoverage(Canvas& c, Env& env) {
  c.clearColor(Color8(20, 22, 28));
  label(c, env, 20, 26, "Coverage-sensitive blend modes: isolated (top) and overlapping (bottom)");
  for (int i = 0; i < 7; i++) {
    const float x = 20 + static_cast<float>(i) * COVERAGE_CELL;
    for (int row = 0; row < 2; row++) {
      const float y = 60 + static_cast<float>(row) * 200.0f;
      Paint dst;
      dst.color = ColorF(1, 1, 0, 1);
      c.drawRect(dst, Rect::MakeXYWH(x, y, 100, 100));
      Paint src;
      src.color = ColorF(1, 0, 1, 1);
      src.blend_mode = COVERAGE_MODES[i];
      // Row 0: one shape per destination rect, so the copies / passes can be shared.
      // Row 1: a second shape over the first, which must see the first one's result.
      c.drawRoundedRect(src, {Rect::MakeXYWH(x + 10, y + 10, 80, 80), Rounding(30)});
      if (row == 1) {
        Paint over;
        over.color = ColorF(0, 1, 1, 1);
        over.blend_mode = BlendMode::SrcOver;
        c.drawRect(over, Rect::MakeXYWH(x + 40, y + 40, 30, 30));
      }
    }
    label(c, env, x + 6, 50, COVERAGE_MODE_NAMES[i]);
  }
}

void sceneLayers(Canvas& c, Env& env) {
  background(c, 900, 600);
  label(c, env, 20, 30, "Group opacity: no layer vs saveLayerAlpha(0.5)");
  for (int k = 0; k < 2; k++) {
    const float ox = 40 + k * 260.0f;
    if (k == 1) {
      c.saveLayerAlpha(std::nullopt, 0.5f);
    }
    Paint p;
    p.color = ColorF(1, 0.2f, 0.3f, k == 0 ? 0.5f : 1.0f);
    c.drawCircle(p, {ox + 70, 120}, 55);
    p.color = ColorF(0.2f, 0.5f, 1, k == 0 ? 0.5f : 1.0f);
    c.drawCircle(p, {ox + 140, 120}, 55);
    if (k == 1) {
      c.restore();
    }
  }
  label(c, env, 560, 30, "Layer + DstIn mask (vignette)");
  {
    c.saveLayer(LayerRec {.bounds = Rect::MakeXYWH(560, 50, 300, 140)});
    colorfulStuff(c, 560, 50, 300, 140);
    Paint mask;
    mask.blend_mode = BlendMode::DstIn;
    mask.color_source.fill = Gradient {.radial = true, .start = {150, 70}, .end = {0, 0}, .stop_count = 2,
                                       .colors = {ColorF(0, 0, 0, 1), ColorF(0, 0, 0, 0)}};
    c.drawRect(mask, Rect::MakeXYWH(560, 50, 300, 140));
    c.restore();
  }

  label(c, env, 20, 225, "All 29 blend modes (src circle over dst gradient), advanced ones read the destination");
  static const char* NAMES[] = {"Clear", "Src", "Dst", "SrcOver", "DstOver", "SrcIn", "DstIn", "SrcOut", "DstOut", "SrcATop",
                                 "DstATop", "Xor", "Plus", "Modulate", "Screen", "Overlay", "Darken", "Lighten",
                                 "ColorDodge", "ColorBurn", "HardLight", "SoftLight", "Difference", "Exclusion",
                                 "Multiply", "Hue", "Saturation", "Color", "Luminosity"};
  for (int m = 0; m < 29; m++) {
    const float x = 20 + (m % 10) * 87.0f, y = 245 + (m / 10) * 112.0f;
    c.saveLayer(LayerRec {.bounds = Rect::MakeXYWH(x, y, 80, 80)});
    Paint d;
    d.color_source.fill = Gradient {.end = {80, 0}, .stop_count = 2, .colors = {ColorF(0.1f, 0.6f, 0.9f), ColorF(0.95f, 0.85f, 0.2f)}};
    c.drawRect(d, Rect::MakeXYWH(x, y, 80, 80));
    Paint s;
    s.color = ColorF(0.9f, 0.2f, 0.5f, 0.85f);
    s.blend_mode = static_cast<BlendMode>(m);
    c.drawCircle(s, {x + 48, y + 48}, 30);
    c.restore();
    label(c, env, x, y + 96, NAMES[m]);
  }
}

void sceneFilters(Canvas& c, Env& env) {
  background(c, 900, 600);
  colorfulStuff(c, 20, 60, 860, 140);
  label(c, env, 20, 30, "Backdrop: blur 4 / blur 12 + saturation / frosted glass with rounded clip");
  {
    LayerRec rec;
    rec.bounds = Rect::MakeXYWH(40, 80, 200, 100);
    rec.backdrop = ImageFilter::Blur(4, 4);
    c.saveLayer(rec);
    c.restore();
  }
  {
    LayerRec rec;
    rec.bounds = Rect::MakeXYWH(320, 80, 220, 100);
    rec.backdrop = ImageFilter::ColorFilter(ColorFilter::Matrix(ColorMatrix::Saturation(1.8f)), ImageFilter::Blur(12, 12));
    c.saveLayer(rec);
    c.restore();
  }
  {
    c.save();
    const RRect panel {Rect::MakeXYWH(620, 70, 230, 120), Rounding(24)};
    c.drawBoxShadow(panel, {{0, 10}, 30, 0, ColorF(0, 0, 0, 0.5f)});
    c.clipRoundedRect(panel);
    LayerRec rec;
    rec.backdrop = ImageFilter::Blur(20, 20);
    c.saveLayer(rec);
    Paint tint;
    tint.color = ColorF(1, 1, 1, 0.18f);
    c.drawRect(tint, panel.rect);
    label(c, env, 640, 135, "Frosted glass");
    c.restore();
    c.restore();
  }

  label(c, env, 20, 240, "Layer image filters: blur, drop shadow, dilate, erode, color matrices, offset, merge");
  auto star = [&](float x, float y) {
    Paint p;
    p.color = Color8(255, 200, 60);
    c.drawImageRect(env.alpha_mask, Rect::MakeXYWH(x, y, 90, 90), SamplingOptions::Linear(), &p);
  };
  std::vector<std::pair<const char*, regfx::Arc<ImageFilter>>> filters = {
      {"Blur 6", ImageFilter::Blur(6, 6)},
      {"DropShadow", ImageFilter::DropShadow(6, 8, 5, 5, ColorF(0, 0, 0, 0.8f))},
      {"Dilate 4", ImageFilter::Dilate(4, 4)},
      {"Erode 3", ImageFilter::Erode(3, 3)},
      {"Hue 120", ImageFilter::ColorFilter(ColorFilter::Matrix(ColorMatrix::HueRotate(2.094f)))},
      {"Sepia", ImageFilter::ColorFilter(ColorFilter::Matrix(ColorMatrix::Sepia(1)))},
      {"Glow", ImageFilter::Merge({ImageFilter::ColorFilter(ColorFilter::Blend(ColorF(0.3f, 0.8f, 1), BlendMode::SrcIn), ImageFilter::Blur(8, 8)), nullptr})},
      {"Offset+Blur", ImageFilter::Offset(10, 10, ImageFilter::Blur(3, 3))},
  };
  for (size_t i = 0; i < filters.size(); i++) {
    const float x = 20 + i * 108.0f, y = 270;
    LayerRec rec;
    rec.image_filter = filters[i].second;
    c.saveLayer(rec);
    star(x, y);
    c.restore();
    label(c, env, x, y + 115, filters[i].first);
  }

  label(c, env, 20, 430, "Text with blur mask filter (glow) / image filter drop shadow / huge blur sigma 60");
  {
    Paint glow;
    glow.color = ColorF(0.2f, 0.9f, 1.0f);
    glow.mask_filter = MaskFilter::Blur(BlurStyle::Normal, 6);
    c.drawText(glow, env.big_font, {30, 500}, "NEON");
    Paint p;
    p.color = RG_WHITE;
    c.drawText(p, env.big_font, {30, 500}, "NEON");
    Paint shadowed;
    shadowed.color = Color8(255, 220, 120);
    shadowed.image_filter = ImageFilter::DropShadow(3, 4, 3, 3, ColorF(0, 0, 0, 0.9f));
    c.drawText(shadowed, env.big_font, {260, 500}, "Shadow");
    LayerRec rec;
    rec.image_filter = ImageFilter::Blur(60, 60);
    c.saveLayer(rec);
    colorfulStuff(c, 560, 450, 300, 120);
    c.restore();
  }
}

// ---------------------------------------------------------------------------------------------
// Text shadows: TextStyle::shadows (hard copies of the glyphs) and Paint::image_filter (soft)
// ---------------------------------------------------------------------------------------------

auto textStyle(Env& env, float size, Color color) -> TextStyle {
  TextStyle ts;
  ts.font_families = {env.family};
  ts.font_size = size;
  ts.foreground.color = color;
  return ts;
}

auto paragraphOf(Env& env, std::string_view text, const TextStyle& style, float width = 1e9f)
    -> std::unique_ptr<Paragraph> {
  ParagraphStyle ps;
  ps.text_style = style;
  ParagraphBuilder b(env.collection, ps);
  b.addText(text);
  auto p = b.build();
  p->layout(width);
  return p;
}

/// A soft shadow under the source, the graph an embedder builds from a CSS-like shadow list.
auto shadowUnder(float dx, float dy, float sigma, Color color) -> regfx::Arc<ImageFilter> {
  return ImageFilter::Merge({ImageFilter::DropShadowOnly(dx, dy, sigma, sigma, color), nullptr});
}

/// Three fragments in two colours that change in the middle of a word, wrapped at `width`;
/// `filter` is on every fragment's paint.
auto twoToneParagraph(Env& env, float size, const regfx::Arc<ImageFilter>& filter, float width)
    -> std::unique_ptr<Paragraph> {
  TextStyle white = textStyle(env, size, RG_WHITE);
  white.foreground.image_filter = filter;
  TextStyle amber = textStyle(env, size, Color8(255, 200, 80));
  amber.foreground.image_filter = filter;
  ParagraphStyle ps;
  ps.text_style = white;
  ParagraphBuilder b(env.collection, ps);
  b.addText("Glow ov");
  b.pushStyle(amber);
  b.addText("er two sty");
  b.pop();
  b.addText("les and two lines");
  auto p = b.build();
  p->layout(width);
  return p;
}

void sceneTextShadow(Canvas& c, Env& env) {
  c.clearColor(Color8(232, 234, 238));
  Paint dark;
  dark.color = Color8(24, 26, 32);
  c.drawRect(dark, Rect::MakeXYWH(0, 300, 900, 300));
  if (!env.font || !env.collection) return;
  Paint cap;
  cap.color = Color8(90, 96, 110);
  const Color ink = Color8(30, 30, 36);

  c.drawText(cap, env.font, {20, 22}, "TextStyle::shadows: one hard shadow / two shadows / 13 px with a 1 px highlight");
  {
    TextStyle one = textStyle(env, 48, ink);
    one.shadows = {{ColorF(0, 0, 0, 0.35f), {3, 3}}};
    c.drawParagraph(*paragraphOf(env, "Hard shadow", one), {20, 28});
    TextStyle two = textStyle(env, 48, RG_WHITE);
    two.shadows = {{ColorF(0.9f, 0.1f, 0.2f, 1), {-2, -2}}, {ColorF(0.1f, 0.3f, 0.9f, 1), {2, 2}}};
    c.drawParagraph(*paragraphOf(env, "Two", two), {330, 28});
    TextStyle tiny = textStyle(env, 13, ink);
    tiny.shadows = {{ColorF(1, 1, 1, 1), {0, 1}}};
    c.drawParagraph(*paragraphOf(env, "Thirteen pixel label with a one pixel highlight", tiny), {460, 50});
  }

  c.drawText(cap, env.font, {20, 122}, "Paint::image_filter: DropShadow on drawText / shadow under a paragraph / translucent text / 13 px");
  {
    Paint shadowed;
    shadowed.color = ink;
    shadowed.image_filter = ImageFilter::DropShadow(3, 4, 3, 3, ColorF(0, 0, 0, 0.6f));
    c.drawText(shadowed, env.big_font, {20, 185}, "Shadow");
    TextStyle soft = textStyle(env, 48, ink);
    soft.foreground.image_filter = shadowUnder(0, 6, 8, ColorF(0, 0, 0, 0.5f));
    c.drawParagraph(*paragraphOf(env, "Paragraph", soft), {230, 130});
    TextStyle alpha = textStyle(env, 48, ColorF(0.1f, 0.3f, 0.9f, 0.4f));
    alpha.foreground.image_filter = shadowUnder(4, 4, 2, ColorF(0, 0, 0, 0.6f));
    c.drawParagraph(*paragraphOf(env, "Alpha", alpha), {480, 130});
    TextStyle tiny = textStyle(env, 13, ink);
    tiny.foreground.image_filter = shadowUnder(0, 1, 1, ColorF(0, 0, 0, 0.5f));
    c.drawParagraph(*paragraphOf(env, "Thirteen pixel label, soft shadow", tiny), {640, 150});
  }

  c.drawText(cap, env.font, {20, 222}, "Under a transform: scaled 1.5x / rotated / clipped to the outlined box");
  {
    TextStyle st = textStyle(env, 24, ink);
    st.foreground.image_filter = shadowUnder(2, 3, 2, ColorF(0, 0, 0, 0.6f));
    auto scaled = paragraphOf(env, "Scaled", st);
    c.save();
    c.translate(20, 232);
    c.scale(1.5f, 1.5f);
    c.drawParagraph(*scaled, {0, 0});
    c.restore();
    auto rotated = paragraphOf(env, "Rotated shadow", st);
    c.save();
    c.translate(240, 236);
    c.rotate(0.12f);
    c.drawParagraph(*rotated, {0, 0});
    c.restore();
    TextStyle big = textStyle(env, 36, ink);
    big.foreground.image_filter = shadowUnder(6, 6, 4, ColorF(0, 0, 0, 0.7f));
    const Rect box = Rect::MakeXYWH(520, 238, 200, 36);
    Paint outline;
    outline.color = Color8(200, 60, 60);
    outline.style = PaintStyle::Stroke;
    outline.stroke.width = 1;
    c.drawRect(outline, box);
    c.save();
    c.clipRect(box);
    c.drawParagraph(*paragraphOf(env, "Clipped text", big), {510, 228});
    c.restore();
  }

  cap.color = Color8(150, 156, 170);
  c.drawText(cap, env.font, {20, 322}, "Glow (offset 0) over three fragments on two lines / spread: dilate + blur + offset, tinted");
  {
    c.drawParagraph(*twoToneParagraph(env, 40, shadowUnder(0, 0, 6, ColorF(0.2f, 0.8f, 1.0f, 1)), 420), {20, 332});
    TextStyle spread = textStyle(env, 44, RG_WHITE);
    spread.foreground.image_filter = ImageFilter::Merge(
        {ImageFilter::ColorFilter(ColorFilter::Blend(ColorF(1.0f, 0.45f, 0.1f, 1), BlendMode::SrcIn),
                                  ImageFilter::Offset(3, 4, ImageFilter::Blur(3, 3, TileMode::Decal, ImageFilter::Dilate(2, 2)))),
         nullptr});
    c.drawParagraph(*paragraphOf(env, "Spread shadow", spread), {480, 340});
  }

  c.drawText(cap, env.font, {20, 472}, "drawText glow / stroked text with a shadow / FontMode::Path with a shadow");
  {
    Paint neon;
    neon.color = RG_WHITE;
    neon.image_filter = ImageFilter::DropShadow(0, 0, 8, 8, ColorF(0.2f, 0.9f, 1.0f, 1));
    c.drawText(neon, env.big_font, {20, 550}, "NEON");
    Paint stroke;
    stroke.color = RG_WHITE;
    stroke.style = PaintStyle::Stroke;
    stroke.stroke.width = 1.5f;
    stroke.image_filter = ImageFilter::DropShadow(4, 4, 2, 2, ColorF(1.0f, 0.3f, 0.5f, 1));
    c.drawText(stroke, env.big_font, {250, 550}, "Stroke");
    Font path_font = env.big_font;
    path_font.mode = FontMode::Path;
    Paint p;
    p.color = Color8(255, 220, 120);
    p.image_filter = ImageFilter::DropShadow(4, 5, 3, 3, ColorF(0, 0, 0, 1));
    c.drawText(p, path_font, {520, 550}, "Path");
  }
}

void sceneImages(Canvas& c, Env& env) {
  background(c, 900, 600);
  label(c, env, 20, 30, "Magnify 8x8: nearest / linear / Mitchell / Catmull-Rom");
  const SamplingOptions mags[] = {SamplingOptions::Nearest(), SamplingOptions::Linear(), SamplingOptions::Cubic(CubicResampler::Mitchell()),
                                  SamplingOptions::Cubic(CubicResampler::CatmullRom())};
  for (int i = 0; i < 4; i++) {
    c.drawImageRect(env.checker, Rect::MakeXYWH(20 + i * 130.0f, 45, 120, 120), mags[i]);
  }

  label(c, env, 560, 30, "Minify 512px stripes: linear / mipmap");
  c.drawImageRect(env.stripes, Rect::MakeXYWH(560, 45, 120, 120), SamplingOptions::Linear());
  c.drawImageRect(env.stripes, Rect::MakeXYWH(700, 45, 120, 120), SamplingOptions::Mipmap());

  label(c, env, 20, 200, "Nine-patch (3 sizes), rounded image, subset (strict), alpha8 tinted, P3 red vs sRGB red");
  c.drawImageNine(env.nine, IRect {12, 12, 36, 36}, Rect::MakeXYWH(20, 215, 60, 60));
  c.drawImageNine(env.nine, IRect {12, 12, 36, 36}, Rect::MakeXYWH(90, 215, 160, 90));
  c.drawImageNine(env.nine, IRect {12, 12, 36, 36}, Rect::MakeXYWH(20, 315, 230, 40));
  c.drawImageRRect(env.photo, Rect {0, 0, 256, 256}, {Rect::MakeXYWH(270, 215, 140, 140), Rounding(70)}, SamplingOptions::Mipmap());
  c.drawImageRect(env.photo, Rect {128, 0, 256, 128}, Rect::MakeXYWH(420, 215, 140, 140), SamplingOptions::Cubic());
  Paint tint;
  tint.color = Color8(120, 255, 140);
  c.drawImageRect(env.alpha_mask, Rect::MakeXYWH(570, 215, 140, 140), SamplingOptions::Linear(), &tint);
  c.drawImageRect(env.p3_red, Rect::MakeXYWH(720, 215, 70, 140), SamplingOptions::Nearest());
  Paint red;
  red.color = RG_RED;
  c.drawRect(red, Rect::MakeXYWH(790, 215, 70, 140));

  label(c, env, 20, 390, "Tiled: repeat / mirror / decal (rotated local matrix); orientation 6 & 3; image + color filter + alpha");
  Matrix2D local;
  local.translate(20, 405);
  local.rotate(0.3f);
  local.scale(0.25f, 0.25f);
  c.drawImageTiled(env.photo, Rect::MakeXYWH(20, 405, 160, 160), TileMode::Repeat, TileMode::Repeat, local, SamplingOptions::Mipmap());
  Matrix2D local2;
  local2.translate(200, 405);
  local2.scale(0.3f, 0.3f);
  c.drawImageTiled(env.photo, Rect::MakeXYWH(200, 405, 160, 160), TileMode::Mirror, TileMode::Mirror, local2, SamplingOptions::Mipmap());
  Matrix2D local3;
  local3.translate(410, 440);
  local3.scale(0.35f, 0.35f);
  c.drawImageTiled(env.photo, Rect::MakeXYWH(380, 405, 160, 160), TileMode::Decal, TileMode::Decal, local3, SamplingOptions::Linear());
  c.drawImageRect(env.photo->withOrientation(Orientation::RightTop), Rect::MakeXYWH(560, 405, 90, 90), SamplingOptions::Mipmap());
  c.drawImageRect(env.photo->withOrientation(Orientation::BottomRight), Rect::MakeXYWH(660, 405, 90, 90), SamplingOptions::Mipmap());
  Paint gray;
  gray.color = ColorF(1, 1, 1, 0.7f);
  gray.color_filter = ColorFilter::Matrix(ColorMatrix::Grayscale(1));
  c.drawImageRect(env.photo, Rect::MakeXYWH(760, 405, 120, 120), SamplingOptions::Mipmap(), &gray);
  Paint diff;
  diff.blend_mode = BlendMode::Difference;
  c.drawImageRect(env.photo, Rect::MakeXYWH(800, 470, 80, 80), SamplingOptions::Mipmap(), &diff);
}

// ---------------------------------------------------------------------------------------------

#if defined(_WIN32) && defined(REGFX_GPU_D3D12)

using Microsoft::WRL::ComPtr;

struct Gpu {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  std::unique_ptr<DX12Device> backend;
  ComPtr<ID3D12InfoQueue> info;

  auto init() -> bool {
    ComPtr<ID3D12Debug> debug;
    const bool want_debug = std::getenv("REGFX_GM_NO_DEBUG") == nullptr;
    if (want_debug && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
    }
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return false;
    if (want_debug) {
      device.As(&info);
    }
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return false;
    backend.reset(DX12Device::Create(device.Get(), queue.Get()));
    return backend != nullptr;
  }

  auto drainMessages() -> int {
    if (!info) return 0;
    int errors = 0;
    const UINT64 n = info->GetNumStoredMessages();
    for (UINT64 i = 0; i < n; i++) {
      SIZE_T len = 0;
      info->GetMessage(i, nullptr, &len);
      std::vector<uint8_t> buf(len);
      auto* msg = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
      info->GetMessage(i, msg, &len);
      // Clear-value mismatch warnings are expected (pooled layers, wrapped surfaces).
      if (msg->ID == D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE) continue;
      if (msg->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
        std::fprintf(stderr, "D3D12 %s: %s\n", msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR ? "ERROR" : "warning", msg->pDescription);
        if (msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
          errors++;
        }
      }
    }
    info->ClearStoredMessages();
    return errors;
  }

  auto makeTarget(uint32_t w, uint32_t h, DXGI_FORMAT fmt) -> ComPtr<ID3D12Resource> {
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = fmt;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> res;
    device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&res));
    return res;
  }

  // Returns tightly packed pixels (4 or 8 bytes per pixel).
  auto readback(ID3D12Resource* tex, uint32_t w, uint32_t h, uint32_t bpp) -> std::vector<uint8_t> {
    D3D12_RESOURCE_DESC rd = tex->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size, total;
    device->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &row_size, &total);
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buf;
    device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buf));
    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> list;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = tex;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst = {};
    dst.pResource = buf.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src = {};
    src.pResource = tex;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    queue->Signal(fence.Get(), 1);
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    fence->SetEventOnCompletion(1, ev);
    WaitForSingleObject(ev, INFINITE);
    CloseHandle(ev);
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * bpp);
    uint8_t* mapped = nullptr;
    buf->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
    for (uint32_t y = 0; y < h; y++) {
      std::memcpy(&out[y * w * bpp], mapped + y * fp.Footprint.RowPitch, w * bpp);
    }
    buf->Unmap(0, nullptr);
    return out;
  }
};

int g_failures = 0;

auto renderScene(Gpu& gpu, Env& env, const std::function<void(Canvas&, Env&)>& scene, uint32_t w, uint32_t h,
                 DXGI_FORMAT fmt, const SurfaceProps& props) -> std::vector<uint8_t> {
  auto res = gpu.makeTarget(w, h, fmt);
  regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(res.Get());
  auto cmd = gpu.backend->createCommandBuffer();
  auto fence = gpu.backend->createFence();
  // Two frames: the first uploads images lazily, the second exercises the texture pool reuse.
  for (int frame = 0; frame < 2; frame++) {
    Canvas canvas;
    canvas.setContext(env.context);
    canvas.setSurface(surface, props);
    scene(canvas, env);
    cmd->reset();
    cmd->begin();
    canvas.encodeCommands(cmd.get());
    cmd->end();
    gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
    fence->wait();
    fence->reset();
    canvas.reset();
    env.context->resetTransientsBuffers();
    env.context->processEvents();
  }
  gpu.backend->getGraphicsQueue()->waitIdle();
  const uint32_t bpp = fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
  auto px = gpu.readback(res.Get(), w, h, bpp);
  g_failures += gpu.drainMessages();
  return px;
}

auto toRgba8(const std::vector<uint8_t>& px, DXGI_FORMAT fmt) -> std::vector<uint8_t> {
  std::vector<uint8_t> out(px.size());
  if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM) {
    for (size_t i = 0; i < px.size(); i += 4) {
      out[i] = px[i + 2];
      out[i + 1] = px[i + 1];
      out[i + 2] = px[i];
      out[i + 3] = 255;
    }
  } else {
    out = px;
    for (size_t i = 3; i < out.size(); i += 4) {
      out[i] = 255;
    }
  }
  return out;
}

void probe(const char* what, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t x, uint32_t y, int r, int g, int b, int tol) {
  const uint8_t* p = &rgba[(y * w + x) * 4];
  const bool ok = std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol;
  std::printf("  probe %-32s (%3u,%3u) = %3d %3d %3d  expect %3d %3d %3d  %s\n", what, x, y, p[0], p[1], p[2], r, g, b, ok ? "ok" : "FAIL");
  if (!ok) {
    g_failures++;
  }
}

// ---------------------------------------------------------------------------------------------
// SVG benchmark (tiger, paris-30k): the same scenes and frames as tests/bench/skia_bench.cpp.
// ---------------------------------------------------------------------------------------------

void runSvgBench(Gpu& gpu, Env& env, const std::filesystem::path& assets, const std::filesystem::path& out_dir) {
  const uint32_t W = 1920, H = 1080;
  auto res = gpu.makeTarget(W, H, DXGI_FORMAT_B8G8R8A8_UNORM);
  regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(res.Get());
  auto cmd = gpu.backend->createCommandBuffer();
  auto fence = gpu.backend->createFence();
  const char* files[] = {"Ghostscript_Tiger.svg", "paris-30k.svg"};
  const char* names[] = {"tiger", "paris-30k"};
  const char* modes[] = {"static", "pan (whole px)", "zoom + rotate"};
  for (int si = 0; si < 2; si++) {
    svgscene::Scene scene;
    if (!svgscene::load((assets / files[si]).string(), scene)) {
      std::printf("%s: not found in %s\n", files[si], assets.string().c_str());
      continue;
    }
    struct Item {
      Path path;
      Matrix2D m;
      Paint fill, stroke;
      bool has_fill, has_stroke;
    };
    std::vector<Item> items;
    for (const svgscene::Shape& sh : scene.shapes) {
      Item it;
      const float* p = sh.pts.data();
      for (uint8_t v : sh.verbs) {
        switch (v) {
          case svgscene::MOVE: it.path.moveTo(p[0], p[1]); p += 2; break;
          case svgscene::LINE: it.path.lineTo(p[0], p[1]); p += 2; break;
          case svgscene::CUBIC: it.path.cubicTo(p[0], p[1], p[2], p[3], p[4], p[5]); p += 6; break;
          default: it.path.close(); break;
        }
      }
      if (sh.even_odd) {
        it.path.setFillRule(FillRule::EvenOdd);
      }
      it.m = Matrix2D(sh.m[0], sh.m[1], sh.m[2], sh.m[3], sh.m[4], sh.m[5]);
      it.has_fill = sh.has_fill;
      it.has_stroke = sh.has_stroke;
      it.fill.color = ColorF(sh.fill[0], sh.fill[1], sh.fill[2], sh.fill[3]);
      it.stroke.color = ColorF(sh.stroke[0], sh.stroke[1], sh.stroke[2], sh.stroke[3]);
      it.stroke.style = PaintStyle::Stroke;
      it.stroke.stroke.width = sh.stroke_width;
      items.push_back(std::move(it));
    }
    std::printf("%s: %zu paths, %zu segments, %.0f x %.0f -> %ux%u\n", names[si], items.size(), scene.segments,
                scene.width, scene.height, W, H);

    double rec = 0.0, enc = 0.0, wait = 0.0;
    auto frame = [&](int mode, int f) {
      const auto t0 = std::chrono::steady_clock::now();
      Canvas c;
      c.setContext(env.context);
      c.setSurface(surface);
      c.clearColor(RG_WHITE);
      float v[6];
      svgscene::viewMatrix(scene, mode, f, static_cast<float>(W), static_cast<float>(H), v);
      c.concat(Matrix2D(v[0], v[1], v[2], v[3], v[4], v[5]));
      for (const Item& it : items) {
        c.save();
        c.concat(it.m);
        if (it.has_fill) {
          c.drawPath(it.fill, it.path);
        }
        if (it.has_stroke) {
          c.drawPath(it.stroke, it.path);
        }
        c.restore();
      }
      const auto t1 = std::chrono::steady_clock::now();
      cmd->reset();
      cmd->begin();
      c.encodeCommands(cmd.get());
      cmd->end();
      const auto t2 = std::chrono::steady_clock::now();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      const auto t3 = std::chrono::steady_clock::now();
      rec += std::chrono::duration<double, std::milli>(t1 - t0).count();
      enc += std::chrono::duration<double, std::milli>(t2 - t1).count();
      wait += std::chrono::duration<double, std::milli>(t3 - t2).count();
      c.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
    };
    if (std::getenv("REGFX_BENCH_BREAKDOWN")) {
      // What the canvas state calls alone cost (no drawPath).
      Canvas c;
      c.setContext(env.context);
      c.setSurface(surface);
      const auto t0 = std::chrono::steady_clock::now();
      for (int r = 0; r < 20; r++) {
        for (const Item& it : items) {
          c.save();
          c.concat(it.m);
          c.restore();
        }
      }
      std::printf("  save + concat + restore alone: %.2f ms per frame\n",
                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 20);
      c.reset();
    }
    for (int mode = 0; mode < 3; mode++) {
      for (int f = 0; f < 10; f++) {
        frame(mode, f);
      }
      // REGFX_PROFILE=<scene>:<mode>, e.g. paris-30k:2 - sample this run instead of timing it.
      if (const char* want = std::getenv("REGFX_PROFILE"); want && std::string(want) == std::string(names[si]) + ":" + std::to_string(mode)) {
        StackSampler sampler;
        sampler.start();
        for (int f = 0; f < 300; f++) {
          frame(mode, 10 + f % 60);
        }
        sampler.stop();
        sampler.report(28);
      }
      rec = enc = wait = 0.0;
      const int frames = 60;
      const PathStore::Stats before = env.context->getPrivate()->getPathStore().getStats();
      const auto t0 = std::chrono::steady_clock::now();
      for (int f = 0; f < frames; f++) {
        frame(mode, 10 + f);
      }
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
      const PathStore::Stats& after = env.context->getPrivate()->getPathStore().getStats();
      std::printf("  regfx D3D12   %-16s %7.2f ms/frame  (CPU record %.2f + encode %.2f [tiling %.2f, upload %.2f], submit + GPU %.2f)\n",
                  modes[mode], ms, rec / frames, enc / frames, (after.build_ms - before.build_ms) / frames,
                  (after.upload_ms - before.upload_ms) / frames, wait / frames);
      {
        const PathStore::Memory mem = env.context->getPrivate()->getPathStore().getMemory(env.context->getPrivate()->path_frame);
        const double mb = 1.0 / (1024.0 * 1024.0);
        std::printf("    path memory: CPU %.1f MB (meshes %.1f, draws %.1f, instances %.1f, scratch %.1f)  GPU %.1f MB (page %.1f, of which in use %.1f; staging %.1f)"
                    "  [%llu sweeps, %llu pages]\n",
                    mem.cpu() * mb, mem.meshes * mb, mem.draws * mb, mem.instances * mb, mem.scratch * mb, mem.gpu() * mb,
                    mem.gpu_pages * mb, mem.points * mb, mem.gpu_staging * mb,
                    static_cast<unsigned long long>(after.sweeps - before.sweeps), static_cast<unsigned long long>(after.pages - before.pages));
      }
      if (mode == 0) {
        auto rgba = toRgba8(gpu.readback(res.Get(), W, H, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
        svgscene::writePng((out_dir / (std::string(names[si]) + "_regfx.png")).string(), W, H, rgba.data());
        svgscene::writeRaw((out_dir / (std::string(names[si]) + "_regfx.rgba")).string(), rgba);
        // Against Skia's CPU rasterizer, if regfx_skia_bench has written its image here.
        const auto ref = svgscene::readRaw((out_dir / (std::string(names[si]) + "_skia_cpu.rgba")).string());
        if (ref.size() == rgba.size()) {
          double sum = 0.0;
          size_t over8 = 0;
          int worst = 0;
          for (size_t i = 0; i < rgba.size(); i++) {
            const int d = std::abs(static_cast<int>(rgba[i]) - static_cast<int>(ref[i]));
            sum += d;
            worst = std::max(worst, d);
            if (d > 8) {
              over8++;
            }
          }
          std::printf("  image vs Skia CPU raster: mean |diff| %.4f / 255, %.3f%% of channels differ by more than 8, max %d\n",
                      sum / static_cast<double>(rgba.size()), 100.0 * static_cast<double>(over8) / static_cast<double>(rgba.size()), worst);
        }
      }
    }

    // REGFX_PATH_STRESS=1: the point page under pressure - a part of the scene that is tiled
    // again every frame, draws that come and go, everything moving, a scene that shrinks.
    // After every phase the last frame is drawn once more from nothing (PathStore::clear)
    // and has to come out the same, bit for bit: whatever the page went through, every draw
    // still reads its own points.
    if (std::getenv("REGFX_PATH_STRESS")) {
      PathStore& store = env.context->getPrivate()->getPathStore();
      const char* phases[] = {"a third moves", "sliding half", "everything moves", "1% left", "all back"};
      const int phase_frames[] = {60, 60, 60, 400, 20};
      auto draw = [&](int phase, int f) {
        Canvas c;
        c.setContext(env.context);
        c.setSurface(surface);
        c.clearColor(RG_WHITE);
        float v[6];
        svgscene::viewMatrix(scene, 0, 0, static_cast<float>(W), static_cast<float>(H), v);
        c.concat(Matrix2D(v[0], v[1], v[2], v[3], v[4], v[5]));
        const size_t n = items.size();
        for (size_t i = 0; i < n; i++) {
          const Item& it = items[i];
          bool visible = true;
          float jitter = 0.0f;
          switch (phase) {
            case 0: jitter = i % 3 == 0 ? 0.37f * static_cast<float>(f % 7) : 0.0f; break;
            case 1: visible = (i + static_cast<size_t>(f) * 997) % n < n / 2; break;
            case 2: jitter = 0.11f * static_cast<float>(f % 9); break;
            case 3: visible = i % 100 == 0; break;
            default: break;
          }
          if (!visible) continue;
          c.save();
          c.concat(it.m);
          if (jitter != 0.0f) {
            c.concat(Matrix2D(1.0f, 0.0f, 0.0f, 1.0f, jitter, 0.0f));
          }
          if (it.has_fill) {
            c.drawPath(it.fill, it.path);
          }
          if (it.has_stroke) {
            c.drawPath(it.stroke, it.path);
          }
          c.restore();
        }
        cmd->reset();
        cmd->begin();
        c.encodeCommands(cmd.get());
        cmd->end();
        gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
        fence->wait();
        fence->reset();
        c.reset();
        env.context->resetTransientsBuffers();
        env.context->processEvents();
      };
      for (int phase = 0; phase < 5; phase++) {
        const PathStore::Stats before = store.getStats();
        size_t peak_gpu = 0, peak_cpu = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int f = 0; f < phase_frames[phase]; f++) {
          draw(phase, f);
          const PathStore::Memory mem = store.getMemory(env.context->getPrivate()->path_frame);
          peak_gpu = std::max(peak_gpu, mem.gpu());
          peak_cpu = std::max(peak_cpu, mem.cpu());
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / phase_frames[phase];
        const PathStore::Stats after = store.getStats();
        const PathStore::Memory mem = store.getMemory(env.context->getPrivate()->path_frame);
        const auto kept = gpu.readback(res.Get(), W, H, 4);
        store.clear();
        draw(phase, phase_frames[phase] - 1);
        const auto fresh = gpu.readback(res.Get(), W, H, 4);
        size_t differ = 0;
        for (size_t i = 0; i < kept.size() && i < fresh.size(); i++) {
          differ += kept[i] != fresh[i];
        }
        const double mb = 1.0 / (1024.0 * 1024.0);
        std::printf("  stress %-18s %6.2f ms/frame, %llu builds, %llu sweeps, %llu pages; now CPU %.1f MB, page %.1f MB (in use %.1f), "
                    "peak CPU %.1f / GPU %.1f MB; %zu bytes differ from a fresh page  %s\n",
                    phases[phase], ms, static_cast<unsigned long long>(after.builds - before.builds),
                    static_cast<unsigned long long>(after.sweeps - before.sweeps), static_cast<unsigned long long>(after.pages - before.pages),
                    mem.cpu() * mb, mem.gpu_pages * mb, mem.points * mb, peak_cpu * mb, peak_gpu * mb, differ, differ == 0 ? "ok" : "FAIL");
        if (differ != 0) {
          g_failures++;
        }
      }
    }
    g_failures += gpu.drainMessages();
  }
}

// ---------------------------------------------------------------------------------------------
// UI benchmark: a music player window (sidebar of playlists, a grid of cards, a track list,
// a player bar). Nothing in it is heavy; it is what a frame of an ordinary application costs.
// ---------------------------------------------------------------------------------------------

void runUiBench(Gpu& gpu, Env& env, const std::filesystem::path& out_dir) {
  const uint32_t W = 1920, H = 1080;
  auto res = gpu.makeTarget(W, H, DXGI_FORMAT_B8G8R8A8_UNORM);
  regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(res.Get());
  auto cmd = gpu.backend->createCommandBuffer();
  auto fence = gpu.backend->createFence();

  // Every cover is a texture of its own, as covers fetched from a server are.
  std::vector<regfx::Arc<Image>> covers;
  for (int i = 0; i < 64; i++) {
    const uint32_t n = 64;
    std::vector<uint8_t> px(n * n * 4);
    const Color a = hsv(static_cast<float>(i) * 0.137f, 0.7f, 0.9f);
    const Color b = hsv(static_cast<float>(i) * 0.137f + 0.3f, 0.6f, 0.5f);
    for (uint32_t y = 0; y < n; y++) {
      for (uint32_t x = 0; x < n; x++) {
        const float t = static_cast<float>(x + y) / static_cast<float>(2 * n);
        uint8_t* p = &px[(y * n + x) * 4];
        p[0] = static_cast<uint8_t>((a.r + (b.r - a.r) * t) * 255);
        p[1] = static_cast<uint8_t>((a.g + (b.g - a.g) * t) * 255);
        p[2] = static_cast<uint8_t>((a.b + (b.b - a.b) * t) * 255);
        p[3] = 255;
      }
    }
    covers.push_back(Image::MakeRaster(ImageInfo::Make(n, n, ColorType::RGBA8888), px.data(), 0, {}));
  }
  const Font title_font(env.font.face, 15);
  const Font small_font(env.font.face, 12);
  const Font head_font(env.font.face, 28);

  auto solid = [](float r, float g, float b, float a = 1.0f) {
    Paint p;
    p.color = ColorF(r, g, b, a);
    return p;
  };
  const Paint white = solid(1, 1, 1);
  const Paint dim = solid(0.7f, 0.7f, 0.7f);
  const Paint panel = solid(0.07f, 0.07f, 0.07f);
  const Paint card = solid(0.11f, 0.11f, 0.11f);
  const Paint hover = solid(1, 1, 1, 0.07f);
  const Paint green = solid(0.11f, 0.73f, 0.33f);

  size_t commands = 0;
  auto scene = [&](Canvas& c, float scroll) {
    c.clearColor(RG_BLACK);
    int cover = 0;
    auto nextCover = [&]() -> const regfx::Arc<Image>& { return covers[static_cast<size_t>(cover++) % covers.size()]; };
    auto image = [&](const Rect& dst, float radius) {
      const regfx::Arc<Image>& img = nextCover();
      c.drawImageRRect(img, Rect {0, 0, 64, 64}, RRect {dst, Rounding(radius)}, SamplingOptions::Linear(), nullptr);
      commands++;
    };
    auto text = [&](const Paint& p, const Font& f, float x, float y, const char* s) {
      c.drawText(p, f, {x, y}, s);
      commands++;
    };

    // Sidebar: a rounded panel that clips a scrolling list of playlists.
    {
      const Rect r = Rect::MakeXYWH(8, 8, 320, 976);
      c.drawRoundedRect(panel, RRect {r, Rounding(8)});
      const uint32_t s = c.save();
      c.clipRoundedRect(RRect {r, Rounding(8)});
      text(white, title_font, 28, 44, "Your Library");
      for (int i = 0; i < 4; i++) {
        c.drawRoundedRect(card, RRect {Rect::MakeXYWH(24.0f + 74.0f * i, 64, 66, 30), Rounding(15)});
        text(white, small_font, 36.0f + 74.0f * i, 84, i % 2 ? "Artists" : "Playlists");
      }
      for (int i = 0; i < 16; i++) {
        const float y = 110.0f + 64.0f * i - scroll * 0.5f;
        if (i == 3) {
          c.drawRoundedRect(hover, RRect {Rect::MakeXYWH(16, y, 304, 60), Rounding(6)});
        }
        image(Rect::MakeXYWH(24, y + 6, 48, 48), i % 3 == 0 ? 24.0f : 4.0f);
        text(i == 3 ? green : white, title_font, 84, y + 26, "Liked Songs and other things");
        text(dim, small_font, 84, y + 46, "Playlist \xE2\x80\xA2 1,204 songs");
      }
      c.restore(s);
    }

    // Main view.
    {
      const Rect r = Rect::MakeXYWH(336, 8, 1576, 976);
      c.drawRoundedRect(panel, RRect {r, Rounding(8)});
      const uint32_t s = c.save();
      c.clipRoundedRect(RRect {r, Rounding(8)});
      c.translate(0, -scroll);
      text(white, head_font, 360, 60, "Good evening");
      // Shortcut tiles.
      for (int row = 0; row < 2; row++) {
        for (int col = 0; col < 4; col++) {
          const float x = 360.0f + 384.0f * col, y = 84.0f + 72.0f * row;
          c.drawRoundedRect(card, RRect {Rect::MakeXYWH(x, y, 372, 64), Rounding(6)});
          image(Rect::MakeXYWH(x, y, 64, 64), 6.0f);
          text(white, title_font, x + 80, y + 38, "Daily Mix 1");
        }
      }
      // Two shelves of cards.
      for (int shelf = 0; shelf < 2; shelf++) {
        const float sy = 250.0f + 330.0f * shelf;
        text(white, head_font, 360, sy + 20, shelf ? "Recently played" : "Made for you");
        text(dim, small_font, 1820, sy + 16, "Show all");
        for (int i = 0; i < 7; i++) {
          const float x = 360.0f + 220.0f * i, y = sy + 40;
          BoxShadow shadow;
          shadow.offset = {0, 8};
          shadow.blur_radius = 24;
          c.drawBoxShadow(RRect {Rect::MakeXYWH(x, y, 208, 270), Rounding(8)}, shadow);
          c.drawRoundedRect(card, RRect {Rect::MakeXYWH(x, y, 208, 270), Rounding(8)});
          image(Rect::MakeXYWH(x + 16, y + 16, 176, 176), i == 2 ? 88.0f : 6.0f);
          c.drawCircle(green, {x + 164, y + 164}, 22);
          text(white, title_font, x + 16, y + 220, "Discover Weekly");
          text(dim, small_font, x + 16, y + 242, "Your weekly mixtape of fresh");
          text(dim, small_font, x + 16, y + 258, "music. Enjoy new discoveries");
        }
      }
      // Track list.
      for (int i = 0; i < 12; i++) {
        const float y = 920.0f + 56.0f * i;
        if (i == 5) {
          c.drawRoundedRect(hover, RRect {Rect::MakeXYWH(352, y, 1544, 54), Rounding(4)});
        }
        text(dim, title_font, 372, y + 32, "12");
        image(Rect::MakeXYWH(408, y + 7, 40, 40), 4.0f);
        text(white, title_font, 460, y + 24, "A song with a fairly long title");
        text(dim, small_font, 460, y + 44, "Some Artist, Another Artist");
        text(dim, small_font, 1000, y + 32, "The Album It Came From (Deluxe)");
        text(dim, small_font, 1500, y + 32, "3 days ago");
        text(dim, small_font, 1840, y + 32, "3:45");
      }
      c.restore(s);
    }

    // Player bar.
    {
      image(Rect::MakeXYWH(16, 1000, 56, 56), 4.0f);
      text(white, title_font, 84, 1024, "Currently playing track");
      text(dim, small_font, 84, 1044, "Its Artist");
      for (int i = 0; i < 5; i++) {
        c.drawCircle(i == 2 ? white : dim, {880.0f + 40.0f * i, 1018}, i == 2 ? 16.0f : 8.0f);
      }
      text(dim, small_font, 640, 1058, "1:23");
      c.drawRoundedRect(solid(0.3f, 0.3f, 0.3f), RRect {Rect::MakeXYWH(680, 1052, 560, 4), Rounding(2)});
      c.drawRoundedRect(white, RRect {Rect::MakeXYWH(680, 1052, 200, 4), Rounding(2)});
      text(dim, small_font, 1252, 1058, "3:45");
      for (int i = 0; i < 6; i++) {
        c.drawCircle(dim, {1600.0f + 32.0f * i, 1028}, 8);
      }
      c.drawRoundedRect(white, RRect {Rect::MakeXYWH(1800, 1026, 90, 4), Rounding(2)});
    }
  };

  double rec = 0.0, enc = 0.0, wait = 0.0;
  // One canvas for every frame, bound to the surface again after each reset: how an
  // application that keeps its canvas (a compositor plane) records.
  Canvas ui_canvas;
  ui_canvas.setContext(env.context);
  auto frame = [&](int f) {
    const auto t0 = std::chrono::steady_clock::now();
    Canvas& c = ui_canvas;
    c.setSurface(surface);
    // Scrolls by whole pixels, back and forth.
    scene(c, static_cast<float>(f % 40 < 20 ? f % 40 : 40 - f % 40) * 6.0f);
    const auto t1 = std::chrono::steady_clock::now();
    cmd->reset();
    cmd->begin();
    const auto t1b = std::chrono::steady_clock::now();
    c.encodeCommands(cmd.get());
    const auto t2 = std::chrono::steady_clock::now();
    cmd->end();
    gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
    fence->wait();
    fence->reset();
    const auto t3 = std::chrono::steady_clock::now();
    rec += std::chrono::duration<double, std::milli>(t1 - t0).count();
    enc += std::chrono::duration<double, std::milli>(t2 - t1b).count();
    wait += std::chrono::duration<double, std::milli>(t3 - t2).count();
    c.reset();
    env.context->resetTransientsBuffers();
    env.context->processEvents();
  };
  for (int f = 0; f < 20; f++) {
    frame(f);
  }
  if (std::getenv("REGFX_PROFILE")) {
    StackSampler sampler;
    sampler.start();
    for (int f = 0; f < 3000; f++) {
      frame(f);
    }
    sampler.stop();
    sampler.report(40);
  }
  rec = enc = wait = 0.0;
  commands = 0;
  const int frames = 500;
  for (int f = 0; f < frames; f++) {
    frame(f);
  }
  std::printf("ui: %zu image/text draws per frame; record %.3f ms, encodeCommands %.3f ms, submit + GPU %.3f ms\n",
              commands / frames, rec / frames, enc / frames, wait / frames);
  // Covers arriving: every image is new, so the frame that first draws them converts their
  // pixels, builds their mips and records their uploads. Premultiplied sRGB with mipmaps, as
  // an application hands over what it decoded.
  // A wall of thumbnails, every one a texture of its own and none over another: no two draws
  // can share a batch, which is the case where looking for a batch to join must not cost a
  // walk over all of them.
  {
    const int THUMBS = 3000;
    std::vector<regfx::Arc<Image>> thumbs;
    for (int i = 0; i < THUMBS; i++) {
      uint8_t px[8 * 8 * 4];
      for (int k = 0; k < 64; k++) {
        px[k * 4 + 0] = static_cast<uint8_t>(i * 37);
        px[k * 4 + 1] = static_cast<uint8_t>(i * 11 + k);
        px[k * 4 + 2] = static_cast<uint8_t>(i >> 4);
        px[k * 4 + 3] = 255;
      }
      thumbs.push_back(Image::MakeRaster(ImageInfo::Make(8, 8, ColorType::RGBA8888, AlphaType::Premul), px, 0, {}));
    }
    double wall_record = 0.0, wall_encode = 0.0;
    const int wall_frames = std::getenv("REGFX_PROFILE_WALL") ? 600 : 30;
    StackSampler wall_sampler;
    if (std::getenv("REGFX_PROFILE_WALL")) {
      wall_sampler.start();
    }
    for (int f = 0; f < wall_frames + 3; f++) {
      const auto t0 = std::chrono::steady_clock::now();
      Canvas& c = ui_canvas;
      c.setSurface(surface);
      c.clearColor(RG_BLACK);
      for (int i = 0; i < THUMBS; i++) {
        c.drawImageRect(thumbs[static_cast<size_t>(i)], Rect::MakeXYWH(4.0f + 24.0f * static_cast<float>(i % 78), 4.0f + 24.0f * static_cast<float>(i / 78), 20, 20),
                        SamplingOptions::Nearest());
      }
      const auto t1 = std::chrono::steady_clock::now();
      cmd->reset();
      cmd->begin();
      const auto t2 = std::chrono::steady_clock::now();
      c.encodeCommands(cmd.get());
      const auto t3 = std::chrono::steady_clock::now();
      cmd->end();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      c.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
      if (f >= 3) {
        wall_record += std::chrono::duration<double, std::milli>(t1 - t0).count();
        wall_encode += std::chrono::duration<double, std::milli>(t3 - t2).count();
      }
    }
    if (std::getenv("REGFX_PROFILE_WALL")) {
      wall_sampler.stop();
      wall_sampler.report(30);
    }
    std::printf("ui: %d draws that share nothing: record %.3f ms, encodeCommands %.3f ms\n", THUMBS, wall_record / wall_frames,
                wall_encode / wall_frames);
    auto shot = toRgba8(gpu.readback(res.Get(), W, H, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
    svgscene::writeRaw((out_dir / "ui_wall.rgba").string(), shot);
  }

  // What recording alone costs: a grid of cards, each a save, a rounded clip, a background
  // that the clip's corners cut and a couple of dozen shapes inside it. Nothing is encoded
  // in the timed frames, so this is the canvas's own bookkeeping per draw: the command, its
  // clip, the state stack. Once with a canvas that is kept, once with a new one every frame.
  {
    const int CARDS = 400, PER_CARD = 24;
    auto cards = [&](Canvas& c) {
      c.clearColor(RG_BLACK);
      Paint p;
      for (int i = 0; i < CARDS; i++) {
        c.save();
        c.translate(4.0f + 96.0f * static_cast<float>(i % 20), 4.0f + 54.0f * static_cast<float>(i / 20));
        c.clipRoundedRect(RRect {Rect::MakeXYWH(0, 0, 90, 48), Rounding(8.0f)});
        p.color = hsv(static_cast<float>(i) * 0.013f, 0.5f, 0.35f);
        c.drawRect(p, Rect::MakeXYWH(0, 0, 90, 48));
        for (int k = 0; k < PER_CARD; k++) {
          p.color = hsv(static_cast<float>(i + k) * 0.031f, 0.7f, 0.9f);
          const Rect r = Rect::MakeXYWH(10.0f + 12.0f * static_cast<float>(k % 6), 6.0f + 9.0f * static_cast<float>(k / 6), 9, 6);
          if (k & 1) {
            c.drawRoundedRect(p, RRect {r, Rounding(2.0f)});
          } else {
            c.drawRect(p, r);
          }
        }
        c.restore();
      }
    };
    const int record_frames = std::getenv("REGFX_PROFILE_RECORD") ? 3000 : 300;
    StackSampler record_sampler;
    double kept = 0.0, fresh = 0.0;
    for (int f = 0; f < record_frames + 3; f++) {
      if (f == 3 && std::getenv("REGFX_PROFILE_RECORD")) {
        record_sampler.start();
      }
      const auto t0 = std::chrono::steady_clock::now();
      ui_canvas.setSurface(surface);
      cards(ui_canvas);
      const auto t1 = std::chrono::steady_clock::now();
      if (f >= 3) {
        kept += std::chrono::duration<double, std::milli>(t1 - t0).count();
      }
    }
    if (std::getenv("REGFX_PROFILE_RECORD")) {
      record_sampler.stop();
      record_sampler.report(30);
    }
    for (int f = 0; f < record_frames + 3; f++) {
      const auto t0 = std::chrono::steady_clock::now();
      {
        Canvas c;
        c.setContext(env.context);
        c.setSurface(surface);
        cards(c);
      }
      const auto t1 = std::chrono::steady_clock::now();
      if (f >= 3) {
        fresh += std::chrono::duration<double, std::milli>(t1 - t0).count();
      }
    }
    // The picture of the last kept frame, and what sorting its commands into batches costs.
    double record_encode = 0.0;
    for (int f = 0; f < 10; f++) {
      ui_canvas.setSurface(surface);
      cards(ui_canvas);
      cmd->reset();
      cmd->begin();
      const auto t2 = std::chrono::steady_clock::now();
      ui_canvas.encodeCommands(cmd.get());
      const auto t3 = std::chrono::steady_clock::now();
      cmd->end();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      ui_canvas.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
      if (f >= 3) {
        record_encode += std::chrono::duration<double, std::milli>(t3 - t2).count();
      }
    }
    std::printf("ui: %d draws in %d clipped cards, record only: %.3f ms (canvas kept), %.3f ms (new canvas every frame); encodeCommands %.3f ms\n",
                CARDS * (PER_CARD + 1), CARDS, kept / record_frames, fresh / record_frames, record_encode / 7.0);
    auto shot = toRgba8(gpu.readback(res.Get(), W, H, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
    svgscene::writeRaw((out_dir / "ui_record.rgba").string(), shot);
  }

  StackSampler upload_sampler;
  if (std::getenv("REGFX_PROFILE_UPLOAD")) {
    upload_sampler.start();
  }
  for (const uint32_t n : {300u, 640u, 1000u, 3001u}) {
    const int count = n >= 2000 ? 2 : 16; // the big one is a photo opened, not a page of covers
    std::vector<uint8_t> px(static_cast<size_t>(n) * n * 4);
    for (uint32_t y = 0; y < n; y++) {
      for (uint32_t x = 0; x < n; x++) {
        uint8_t* p = &px[(static_cast<size_t>(y) * n + x) * 4];
        p[0] = static_cast<uint8_t>(x * 255 / n);
        p[1] = static_cast<uint8_t>(y * 255 / n);
        p[2] = static_cast<uint8_t>((x * 7 + y * 13) & 255);
        p[3] = 255;
      }
    }
    double make = 0.0, first = 0.0;
    for (int round = 0; round < 4; round++) {
      std::vector<regfx::Arc<Image>> fresh;
      ImageOptions o;
      o.mipmaps = true;
      const auto t0 = std::chrono::steady_clock::now();
      for (int i = 0; i < count; i++) {
        px[static_cast<size_t>(i) * 4 + 2] = static_cast<uint8_t>(i + round);
        fresh.push_back(Image::MakeRaster(ImageInfo::Make(n, n, ColorType::RGBA8888, AlphaType::Premul), px.data(), 0, o));
      }
      const auto t1 = std::chrono::steady_clock::now();
      Canvas c;
      c.setContext(env.context);
      c.setSurface(surface);
      c.clearColor(RG_BLACK);
      for (int i = 0; i < count; i++) {
        c.drawImageRect(fresh[static_cast<size_t>(i)], Rect::MakeXYWH(16.0f + 118.0f * i, 16.0f, 110.0f, 110.0f), SamplingOptions::Mipmap());
      }
      c.drawImageRect(fresh[0], Rect::MakeXYWH(16, 140, 700, 700), SamplingOptions::Mipmap());
      cmd->reset();
      cmd->begin();
      const auto t2 = std::chrono::steady_clock::now();
      c.encodeCommands(cmd.get());
      const auto t3 = std::chrono::steady_clock::now();
      cmd->end();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      c.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
      if (round > 0) {
        make += std::chrono::duration<double, std::milli>(t1 - t0).count();
        first += std::chrono::duration<double, std::milli>(t3 - t2).count();
      }
    }
    std::printf("ui: %d new %ux%u images with mipmaps: MakeRaster %.2f ms, encodeCommands of their first frame %.2f ms (%.2f ms per image)\n",
                count, n, n, make / 3, first / 3, first / 3 / count);
    auto shot = toRgba8(gpu.readback(res.Get(), W, H, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
    svgscene::writeRaw((out_dir / ("ui_upload_" + std::to_string(n) + ".rgba")).string(), shot);
    svgscene::writePng((out_dir / ("ui_upload_" + std::to_string(n) + ".png")).string(), W, H, shot.data());
  }

  // The mips themselves, every level of several kinds of image (opaque and translucent,
  // premultiplied and not, RGBA and BGRA, sRGB and linear, even and odd sizes), drawn texel for
  // texel: ui_mips.rgba is compared between builds when the upload path is touched.
  {
    std::vector<regfx::Arc<Image>> kinds;
    for (const uint32_t n : {256u, 301u}) {
      for (int kind = 0; kind < 6; kind++) {
        std::vector<uint8_t> px(static_cast<size_t>(n) * n * 4);
        const bool translucent = kind >= 2;
        const bool premul = kind != 3;
        for (uint32_t y = 0; y < n; y++) {
          for (uint32_t x = 0; x < n; x++) {
            uint8_t* p = &px[(static_cast<size_t>(y) * n + x) * 4];
            const uint32_t a = translucent ? ((x * 3 + y) % 64 < 20 ? 255u : (x * 255 / n)) : 255u;
            const uint32_t c[3] = {x * 255 / n, y * 255 / n, (x * 7 + y * 13) & 255u};
            for (int k = 0; k < 3; k++) {
              p[k] = static_cast<uint8_t>(premul ? c[k] * a / 255 : c[k]);
            }
            p[3] = static_cast<uint8_t>(a);
          }
        }
        ImageOptions o;
        o.mipmaps = true;
        const ColorType ct = kind == 1 || kind == 4 ? ColorType::BGRA8888 : ColorType::RGBA8888;
        const ColorSpace cs = kind == 5 ? ColorSpace::SRGBLinear() : ColorSpace::SRGB();
        kinds.push_back(Image::MakeRaster(ImageInfo::Make(n, n, ct, premul ? AlphaType::Premul : AlphaType::Unpremul, cs), px.data(), 0, o));
      }
    }
    Canvas c;
    c.setContext(env.context);
    c.setSurface(surface);
    c.clearColor(RG_BLACK);
    for (size_t k = 0; k < kinds.size(); k++) {
      float x = 8.0f;
      for (uint32_t size = static_cast<uint32_t>(kinds[k]->width()) / 2; size >= 1; size /= 2) {
        // Exactly one level per draw: a level's texels land on pixels one to one.
        c.drawImageRect(kinds[k], Rect::MakeXYWH(x, 8.0f + 86.0f * static_cast<float>(k), static_cast<float>(size), static_cast<float>(size)),
                        SamplingOptions::Mipmap());
        x += static_cast<float>(size) + 4.0f;
        if (size > 75) {
          size = 150; // the big levels do not fit a row; 75 and below do
        }
      }
    }
    cmd->reset();
    cmd->begin();
    c.encodeCommands(cmd.get());
    cmd->end();
    gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
    fence->wait();
    fence->reset();
    c.reset();
    env.context->resetTransientsBuffers();
    env.context->processEvents();
    auto shot = toRgba8(gpu.readback(res.Get(), W, H, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
    svgscene::writeRaw((out_dir / "ui_mips.rgba").string(), shot);
    svgscene::writePng((out_dir / "ui_mips.png").string(), W, H, shot.data());
  }

  if (std::getenv("REGFX_PROFILE_UPLOAD")) {
    upload_sampler.stop();
    upload_sampler.report(30);
  }
  auto rgba = toRgba8(gpu.readback(res.Get(), W, H, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
  svgscene::writePng((out_dir / "ui_bench.png").string(), W, H, rgba.data());
  svgscene::writeRaw((out_dir / "ui_bench.rgba").string(), rgba);
  g_failures += gpu.drainMessages();
}

#endif

// ---------------------------------------------------------------------------------------------
// Fill benchmark: what a pixel of each kind of draw costs the GPU. Every scene is the same
// draw over the whole of a 2560x1440 target, a number of times; run with REGFX_GPU_TRACE=60
// and the backend prints the GPU time of each scene by program (see DX12GpuTrace).
// ---------------------------------------------------------------------------------------------

void runFillBench(Gpu& gpu, Env& env) {
  const uint32_t W = 2560, H = 1440;
  const int LAYERS = 10;
  auto res = gpu.makeTarget(W, H, DXGI_FORMAT_B8G8R8A8_UNORM);
  regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(res.Get());
  auto cmd = gpu.backend->createCommandBuffer();
  auto fence = gpu.backend->createFence();

  // A plane as an application's compositor keeps one: a texture of the size of the window.
  TextureDesc plane_desc;
  plane_desc.size = {W, H};
  plane_desc.pixel_format = PixelFormat::R8G8B8A8Unorm;
  plane_desc.usage = RG_TEXTURE_USAGE_RENDER_TARGET | RG_TEXTURE_USAGE_SHADER_READ;
  plane_desc.label = "plane";
  regfx::Arc<Texture> plane = gpu.backend->createTexture(plane_desc);
  regfx::Arc<Image> plane_image = Image::MakeFromTexture(plane, AlphaType::Premul, ColorSpace::SRGB());

  const Rect full = Rect::MakeXYWH(0, 0, static_cast<float>(W), static_cast<float>(H));
  struct Fill {
    const char* name;
    std::function<void(Canvas&, int)> draw;
    bool warm = false;    // drawn after a load of images that keeps the GPU busy
    bool partial = false; // no clear: an update of part of the surface
  };
  // Mostly edge, and few draws: the recording does not leave the GPU waiting for it.
  const auto rings = [&](Canvas& c, int i) {
    Paint p;
    p.color = hsv(static_cast<float>(i) * 0.1f, 0.5f, 0.8f);
    p.style = PaintStyle::Stroke;
    p.stroke.width = 2.5f;
    for (float y = 32.3f; y < static_cast<float>(H); y += 64.0f) {
      for (float x = 32.6f + static_cast<float>(i % 3); x < static_cast<float>(W); x += 64.0f) {
        c.drawCircle(p, {x, y}, 30.0f);
      }
    }
  };
  // Hairlines: thinner than a pixel.
  const auto thinRings = [&](Canvas& c, int i) {
    Paint p;
    p.color = hsv(static_cast<float>(i) * 0.1f, 0.5f, 0.8f);
    p.style = PaintStyle::Stroke;
    p.stroke.width = 0.75f;
    for (float y = 32.3f; y < static_cast<float>(H); y += 64.0f) {
      for (float x = 32.6f + static_cast<float>(i % 3); x < static_cast<float>(W); x += 64.0f) {
        c.drawCircle(p, {x, y}, 30.0f);
      }
    }
  };
  // Cards with a 1 px border inside their edge: the border's quad is the whole card.
  const auto cardBorders = [&](Canvas& c, int i) {
    Paint p;
    p.color = hsv(static_cast<float>(i) * 0.1f, 0.5f, 0.8f);
    p.style = PaintStyle::Stroke;
    p.stroke.width = 1.0f;
    for (float y = 8.0f; y + 160.0f < static_cast<float>(H); y += 176.0f) {
      for (float x = 8.0f + static_cast<float>(i % 3); x + 240.0f < static_cast<float>(W); x += 256.0f) {
        c.drawRoundedRect(p, RRect {Rect::MakeXYWH(x, y, 240, 160), Rounding(12)});
      }
    }
  };
  const auto turnedFrames = [&](Canvas& c, int i) {
    Paint p;
    p.color = hsv(static_cast<float>(i) * 0.1f, 0.5f, 0.8f);
    p.style = PaintStyle::Stroke;
    p.stroke.width = 2.5f;
    for (float y = 32.3f; y < static_cast<float>(H); y += 64.0f) {
      for (float x = 32.6f + static_cast<float>(i % 3); x < static_cast<float>(W); x += 64.0f) {
        c.save();
        c.translate(x, y);
        c.rotate(0.3f);
        c.drawRect(p, Rect::MakeXYWH(-22, -22, 44, 44));
        c.restore();
      }
    }
  };
  const Fill fills[] = {
      {"small update, no clear", [&](Canvas& c, int i) { rings(c, i); }, false, true},
      {"rings r30 w2.5 (mostly edge)", rings, true},
      {"rings r30 w0.75 (hairlines)", thinRings, true},
      {"card borders 1 px, 240x160", cardBorders, true},
      {"turned frames 44 w2.5 (mostly edge)", turnedFrames, true},
      {"rect, opaque, src-over", [&](Canvas& c, int i) {
         Paint p;
         p.color = hsv(static_cast<float>(i) * 0.1f, 0.5f, 0.8f);
         c.drawRect(p, full);
       }},
      {"rect, alpha 0.5, src-over", [&](Canvas& c, int i) {
         Paint p;
         p.color = hsv(static_cast<float>(i) * 0.1f, 0.5f, 0.8f);
         p.color.a = 0.5f;
         c.drawRect(p, full);
       }},
      {"rounded rect, opaque", [&](Canvas& c, int i) {
         Paint p;
         p.color = hsv(static_cast<float>(i) * 0.1f, 0.5f, 0.8f);
         c.drawRoundedRect(p, RRect {full, Rounding(40.0f)});
       }},
      {"rect, linear gradient", [&](Canvas& c, int i) {
         Paint p;
         Gradient g;
         g.start = {0, 0};
         g.end = {static_cast<float>(W), static_cast<float>(H)};
         g.stop_count = 2;
         g.stops[0] = 0.0f;
         g.stops[1] = 1.0f;
         g.colors[0] = hsv(static_cast<float>(i) * 0.1f, 0.5f, 0.8f);
         g.colors[1] = hsv(static_cast<float>(i) * 0.1f + 0.5f, 0.5f, 0.8f);
         p.color = RG_WHITE;
         p.color_source.fill = g;
         c.drawRect(p, full);
       }},
      {"rect, transparent, Src (a compositor's clear)", [&](Canvas& c, int) {
         Paint p;
         p.color = RG_TRANSPARENT;
         p.blend_mode = BlendMode::Src;
         c.drawRect(p, full);
       }},
      {"plane image, nearest, 1:1 (a compositor's stack)", [&](Canvas& c, int) {
         c.drawImageRect(plane_image, full, full, SamplingOptions::Nearest(), nullptr, SrcRectConstraint::Strict);
       }},
      {"image, linear, enlarged", [&](Canvas& c, int) { c.drawImageRect(env.photo, full, SamplingOptions::Linear()); }},
      {"image, mipmap, reduced x4 (tiled 16x9)", [&](Canvas& c, int) {
         for (int y = 0; y < 9; y++) {
           for (int x = 0; x < 16; x++) {
             c.drawImageRect(env.stripes, Rect::MakeXYWH(160.0f * x, 160.0f * y, 160, 160), SamplingOptions {FilterQuality::Mipmap});
           }
         }
       }},
      {"box shadow, blur 40, box 2000x1000 r24", [&](Canvas& c, int) {
         BoxShadow shadow;
         shadow.blur_radius = 40.0f;
         shadow.offset = {0, 8};
         shadow.color = ColorF(0, 0, 0, 0.5f);
         c.drawBoxShadow(RRect {Rect::MakeXYWH(280, 220, 2000, 1000), Rounding(24.0f)}, shadow);
       }},
      {"text, 13 px, 60 lines", [&](Canvas& c, int) {
         Paint p;
         p.color = RG_WHITE;
         for (int y = 0; y < 60; y++) {
           c.drawText(p, env.font, {8, 20.0f + 23.0f * static_cast<float>(y)},
                      "The quick brown fox jumps over the lazy dog 0123456789 The quick brown fox jumps over the lazy dog 0123456789 "
                      "The quick brown fox jumps over the lazy dog 0123456789 The quick brown fox jumps over the lazy dog 0123456789");
         }
       }},
  };

  Canvas canvas;
  canvas.setContext(env.context);
  {
    // The plane holds rings, mostly edge: what the stack of it reads.
    canvas.setSurface(plane);
    canvas.clearColor(Color8(24, 26, 32));
    rings(canvas, 0);
    cmd->reset();
    cmd->begin();
    canvas.encodeCommands(cmd.get());
    cmd->end();
    gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
    fence->wait();
    fence->reset();
    canvas.reset();
    env.context->resetTransientsBuffers();
    env.context->processEvents();
  }
  const auto c_warm = [&](Canvas& c) { c.drawImageRect(env.photo, full, SamplingOptions::Linear()); };
  // REGFX_FILL_ONLY=<part of a name>: that fill alone. Its second report of
  // REGFX_GPU_TRACE=60 then covers its own frames 60..119 and nothing else.
  const char* only = std::getenv("REGFX_FILL_ONLY");
  for (const Fill& fill : fills) {
    if (only && !std::strstr(fill.name, only)) continue;
    std::fprintf(stderr, "fill: %s, x%d over %ux%u\n", fill.name, LAYERS, W, H);
    double wall = 0.0;
    double record = 0.0;
    // 60 frames are one report of REGFX_GPU_TRACE=60: the second report is of frames 62..121,
    // after the uploads have settled.
    for (int f = 0; f < 122; f++) {
      canvas.setSurface(surface);
      if (fill.partial) {
        // One ring of the rings, the rest of the surface is kept.
        canvas.clipRect(Rect::MakeXYWH(0, 0, 70, 70));
      } else {
        canvas.clearColor(Color8(24, 26, 32));
      }
      if (fill.warm) {
        for (int i = 0; i < 4; i++) {
          c_warm(canvas);
        }
      }
      const auto r0 = std::chrono::steady_clock::now();
      for (int i = 0; i < LAYERS; i++) {
        fill.draw(canvas, i);
      }
      if (f >= 2) {
        record += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();
      }
      cmd->reset();
      cmd->begin();
      canvas.encodeCommands(cmd.get());
      cmd->end();
      const auto t0 = std::chrono::steady_clock::now();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      if (f >= 2) {
        wall += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      }
      canvas.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
    }
    // The last buffer is only read when it is reset.
    cmd->reset();
    cmd->end();
    std::fprintf(stderr, "  submit + wait %.3f ms per frame, drawing recorded in %.3f ms\n", wall / 120.0, record / 120.0);
  }
  gpu.backend->getGraphicsQueue()->waitIdle();
}

// ---------------------------------------------------------------------------------------------
// Text shadow checks: where the shadow lands, how much of it there is, and what cuts it
// ---------------------------------------------------------------------------------------------

struct Ink {
  double sum = 0.0, cx = 0.0, cy = 0.0;
};

/// Amount and centroid of the red channel (white ink on black).
auto inkOf(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) -> Ink {
  Ink ink;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      const double v = rgba[(y * w + x) * 4];
      ink.sum += v;
      ink.cx += v * (x + 0.5);
      ink.cy += v * (y + 0.5);
    }
  }
  if (ink.sum > 0.0) {
    ink.cx /= ink.sum;
    ink.cy /= ink.sum;
  }
  return ink;
}

struct Diff {
  int worst = 0;
  size_t over = 0; // channels further apart than `tol`
};

auto diffOf(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int tol) -> Diff {
  Diff d;
  if (a.size() != b.size()) return {255, a.size()};
  for (size_t i = 0; i < a.size(); i++) {
    const int delta = std::abs(int(a[i]) - int(b[i]));
    d.worst = std::max(d.worst, delta);
    d.over += delta > tol;
  }
  return d;
}

// A partial redraw must reproduce the full blurred image inside the damage
// rectangle and leave everything outside it alone, including the edge pixels.
void runImageBlurDamageChecks(Gpu& gpu, Env& env) {
  // Odd dimensions exercise fractional edges in the reduced blur levels.
  constexpr uint32_t W = 319, H = 197;
  std::vector<uint8_t> white(512 * 512 * 4, 255);
  auto image = Image::MakeRaster(
      ImageInfo::Make(512, 512, ColorType::RGBA8888, AlphaType::Opaque), white.data());
  // A compositor keeps its logical viewport inside a texture with allocation slack.
  for (uint32_t padding : {0u, 64u}) {
    const uint32_t PW = W + padding, PH = H + padding;
    for (float sigma : {0.0f, 1.0f, 4.0f, 8.0f, 16.0f, 32.0f}) {
      const auto draw = [&](bool partial) {
        return renderScene(gpu, env, [&](Canvas& c, Env&) {
          c.clearColor(RG_BLACK);
          c.save();
          c.clipRect(Rect::MakeXYWH(0, 0, W, H));
          if (partial) {
            c.clipRect(Rect::MakeXYWH(73, 61, 127, 53));
          }
          Paint paint;
          if (sigma > 0.0f) {
            paint.image_filter = ImageFilter::Blur(sigma, sigma, TileMode::Clamp);
          }
          c.drawImageRect(image, Rect::MakeXYWH(0, 0, 512, 512),
                          Rect::MakeXYWH(0, 0, W, H), SamplingOptions::Linear(), &paint);
          c.restore();
        }, PW, PH, DXGI_FORMAT_B8G8R8A8_UNORM, {});
      };
      const auto full = draw(false);
      const auto partial = draw(true);
      int worst = 0;
      int edge_darkening = 0;
      size_t changed = 0;
      for (uint32_t y = 0; y < PH; ++y) {
        for (uint32_t x = 0; x < PW; ++x) {
          const bool inside = x >= 73 && x < 200 && y >= 61 && y < 114;
          const auto i = (y * PW + x) * 4;
          for (size_t channel = 0; channel < 3; ++channel) {
            // An opaque white input must stay white right up to every surface edge.
            if (x < W && y < H) {
              edge_darkening = std::max(edge_darkening, 255 - int(full[i + channel]));
            }
            const int expected = inside ? full[i + channel] : 0;
            const int delta = std::abs(expected - int(partial[i + channel]));
            worst = std::max(worst, delta);
            if (delta > 2) {
              ++changed;
            }
          }
        }
      }
      std::printf("image blur damage, padding %u, sigma %.0f: worst %d, %zu differing channels %s\n",
                  padding, sigma, worst, changed, changed == 0 ? "ok" : "FAIL");
      std::printf("  full-frame edge darkening: %d %s\n",
                  edge_darkening, edge_darkening <= 2 ? "ok" : "FAIL");
      if (changed != 0 || edge_darkening > 2) {
        ++g_failures;
      }
    }
  }
}

void runTextShadowChecks(Gpu& gpu, Env& env, const std::filesystem::path& out_dir) {
  std::printf("text shadow:\n");
  auto shot = [&](uint32_t w, uint32_t h, const std::function<void(Canvas&, Env&)>& fn) {
    return toRgba8(renderScene(gpu, env, fn, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, {}), DXGI_FORMAT_B8G8R8A8_UNORM);
  };
  auto verdict = [](bool ok) {
    if (!ok) {
      g_failures++;
    }
    return ok ? "ok" : "FAIL";
  };

  // 1. TextStyle::shadows is the paragraph in the shadow colour at the offset, under the text.
  {
    const TextShadow sh {ColorF(0, 0, 0, 0.5f), {3.0f, 2.0f}};
    const Color text = ColorF(0.1f, 0.3f, 0.9f, 1);
    const auto with = shot(400, 120, [&](Canvas& c, Env& e) {
      c.clearColor(RG_WHITE);
      TextStyle st = textStyle(e, 40, text);
      st.shadows = {sh};
      c.drawParagraph(*paragraphOf(e, "Hard shadow", st), {10, 20});
    });
    const auto ref = shot(400, 120, [&](Canvas& c, Env& e) {
      c.clearColor(RG_WHITE);
      c.drawParagraph(*paragraphOf(e, "Hard shadow", textStyle(e, 40, sh.color)), {10 + sh.offset.x, 20 + sh.offset.y});
      c.drawParagraph(*paragraphOf(e, "Hard shadow", textStyle(e, 40, text)), {10, 20});
    });
    const auto plain = shot(400, 120, [&](Canvas& c, Env& e) {
      c.clearColor(RG_WHITE);
      c.drawParagraph(*paragraphOf(e, "Hard shadow", textStyle(e, 40, text)), {10, 20});
    });
    const Diff d = diffOf(with, ref, 0);
    const Diff visible = diffOf(with, plain, 8);
    std::printf("  TextStyle::shadows vs two paragraphs: worst %d, %zu channels differ; shadow adds %zu channels  %s\n",
                d.worst, d.over, visible.over, verdict(d.worst == 0 && visible.over > 500));
  }

  // 2. A filter shadow is the text moved by the offset, with as much ink as the text has.
  {
    struct Case {
      float dx, dy, sigma, scale;
    };
    const Case cases[] = {{5, 7, 0, 1}, {5, 7, 3, 1}, {-12, 9, 8, 1}, {20, -15, 2, 1}, {0.5f, 1, 0.5f, 1}, {5, 7, 3, 2}};
    for (const Case& k : cases) {
      const uint32_t W = 360, H = 180;
      auto draw = [&](const regfx::Arc<ImageFilter>& filter) {
        return shot(W, H, [&](Canvas& c, Env& e) {
          c.clearColor(RG_BLACK);
          c.scale(k.scale, k.scale);
          Paint p;
          p.color = RG_WHITE;
          p.image_filter = filter;
          c.drawText(p, Font(e.font.face, 40 / k.scale), {60 / k.scale, 100 / k.scale}, "Shadow");
        });
      };
      const Ink text = inkOf(draw(nullptr), W, H);
      const Ink shadow = inkOf(draw(ImageFilter::DropShadowOnly(k.dx, k.dy, k.sigma, k.sigma, RG_WHITE)), W, H);
      const double ex = k.dx * k.scale, ey = k.dy * k.scale;
      const double mx = shadow.cx - text.cx, my = shadow.cy - text.cy;
      const double amount = text.sum > 0.0 ? shadow.sum / text.sum : 0.0;
      const bool ok = std::abs(mx - ex) < 0.2 && std::abs(my - ey) < 0.2 && std::abs(amount - 1.0) < 0.03;
      std::printf("  offset (%5.1f,%5.1f) sigma %3.1f scale %.0f: moved (%6.2f,%6.2f) expect (%6.2f,%6.2f), ink x%.3f  %s\n",
                  k.dx, k.dy, k.sigma, k.scale, mx, my, ex, ey, amount, verdict(ok));
    }
  }

  // 3. The layer a filtered draw makes for itself is large enough: the same picture as one
  //    unbounded layer around the plain draw.
  {
    const auto filter = ImageFilter::DropShadow(30, 25, 10, 10, ColorF(1, 1, 1, 1));
    const auto implicit = shot(260, 160, [&](Canvas& c, Env& e) {
      c.clearColor(RG_BLACK);
      Paint p;
      p.color = Color8(255, 120, 60);
      p.image_filter = filter;
      c.drawText(p, e.font, {60, 50}, "Small label, far shadow");
    });
    const auto explicit_layer = shot(260, 160, [&](Canvas& c, Env& e) {
      c.clearColor(RG_BLACK);
      LayerRec rec;
      rec.image_filter = filter;
      c.saveLayer(rec);
      Paint p;
      p.color = Color8(255, 120, 60);
      c.drawText(p, e.font, {60, 50}, "Small label, far shadow");
      c.restore();
    });
    const Diff d = diffOf(implicit, explicit_layer, 1);
    std::printf("  13 px text, shadow 30 px away, sigma 10: own layer vs unbounded layer: worst %d, %zu channels  %s\n",
                d.worst, d.over, verdict(d.over == 0));
  }

  // Partial redraw must be a crop of the full filtered image: the damage
  // rectangle clips the output, not the glyphs used as input to the blur.
  {
    constexpr uint32_t W = 360, H = 160;
    auto draw = [&](bool clipped) {
      return shot(W, H, [&](Canvas& c, Env& e) {
        c.clearColor(RG_BLACK);
        c.save();
        if (clipped) c.clipRect(Rect::MakeXYWH(90, 78, 90, 18));
        LayerRec rec;
        rec.image_filter = ImageFilter::DropShadow(0, 6, 6, 6, RG_WHITE);
        c.saveLayer(rec);
        Paint p;
        p.color = Color8(255, 120, 60);
        c.drawText(p, Font(e.font.face, 40), {60, 90}, "Shadow");
        c.restore();
        c.restore();
      });
    };
    auto reference = draw(false);
    for (uint32_t y = 0; y < H; ++y) {
      for (uint32_t x = 0; x < W; ++x) {
        if (x >= 90 && x < 180 && y >= 78 && y < 96) continue;
        const size_t i = (size_t(y) * W + x) * 4;
        reference[i] = reference[i + 1] = reference[i + 2] = 0;
        reference[i + 3] = 255;
      }
    }
    const Diff d = diffOf(draw(true), reference, 2);
    std::printf("  partial redraw of a shadow vs crop of full render: worst %d, %zu channels  %s\n",
                d.worst, d.over, verdict(d.over == 0));
  }

  // 4. Merge(DropShadowOnly, source) is DropShadow.
  {
    auto draw = [&](const regfx::Arc<ImageFilter>& filter) {
      return shot(400, 120, [&](Canvas& c, Env& e) {
        c.clearColor(Color8(232, 234, 238));
        TextStyle st = textStyle(e, 40, Color8(30, 30, 36));
        st.foreground.image_filter = filter;
        c.drawParagraph(*paragraphOf(e, "Paragraph", st), {20, 20});
      });
    };
    const Diff d = diffOf(draw(shadowUnder(3, 4, 3, ColorF(0, 0, 0, 0.6f))),
                          draw(ImageFilter::DropShadow(3, 4, 3, 3, ColorF(0, 0, 0, 0.6f))), 1);
    std::printf("  Merge(DropShadowOnly, source) vs DropShadow on a paragraph: worst %d, %zu channels  %s\n", d.worst,
                d.over, verdict(d.over == 0));
  }

  // 5. A paragraph of several fragments: each fragment is filtered by itself, so the shadow of
  //    a later fragment is drawn over the glyphs of an earlier one. The reference is the whole
  //    paragraph in one layer. Reported, not failed: this is how Paint::image_filter is defined.
  {
    struct Case {
      const char* name;
      float dx, dy, sigma;
      Color color;
    };
    const Case cases[] = {{"glow sigma 6", 0, 0, 6, ColorF(0.2f, 0.8f, 1.0f, 1)},
                          {"ui shadow (1,2) sigma 2", 1, 2, 2, ColorF(0, 0, 0, 0.6f)},
                          {"shadow up-left (-4,-4) sigma 3", -4, -4, 3, ColorF(0, 0, 0, 0.8f)}};
    int index = 0;
    for (const Case& k : cases) {
      const auto filter = shadowUnder(k.dx, k.dy, k.sigma, k.color);
      const Color bg = k.color.r > 0.1f ? Color8(24, 26, 32) : Color8(110, 120, 140);
      const auto per_fragment = shot(460, 140, [&](Canvas& c, Env& e) {
        c.clearColor(bg);
        c.drawParagraph(*twoToneParagraph(e, 40, filter, 420), {20, 14});
      });
      const auto one_layer = shot(460, 140, [&](Canvas& c, Env& e) {
        c.clearColor(bg);
        LayerRec rec;
        rec.image_filter = filter;
        c.saveLayer(rec);
        c.drawParagraph(*twoToneParagraph(e, 40, nullptr, 420), {20, 14});
        c.restore();
      });
      const Diff d = diffOf(per_fragment, one_layer, 8);
      std::printf("  fragments, %-30s per fragment vs one layer: worst %3d, %5zu channels off by more than 8\n", k.name,
                  d.worst, d.over);
      writePng((out_dir / ("text_shadow_fragments_" + std::to_string(index) + "_per_fragment.png")).string(), 460, 140, per_fragment);
      writePng((out_dir / ("text_shadow_fragments_" + std::to_string(index) + "_one_layer.png")).string(), 460, 140, one_layer);
      index++;
    }
  }

  // 6. What it costs: 60 labels of 14 px on 1280x720, per frame, submit + wait.
  {
    const uint32_t W = 1280, H = 720;
    auto res = gpu.makeTarget(W, H, DXGI_FORMAT_B8G8R8A8_UNORM);
    regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(res.Get());
    auto cmd = gpu.backend->createCommandBuffer();
    auto fence = gpu.backend->createFence();
    struct Variant {
      const char* name;
      std::vector<TextShadow> hard;
      regfx::Arc<ImageFilter> filter;
    };
    const Variant variants[] = {
        {"no shadow", {}, nullptr},
        {"TextStyle::shadows", {{ColorF(0, 0, 0, 0.5f), {0, 1}}}, nullptr},
        {"image_filter, sigma 2", {}, shadowUnder(0, 1, 2, ColorF(0, 0, 0, 0.5f))},
    };
    for (const Variant& v : variants) {
      std::vector<std::unique_ptr<Paragraph>> labels;
      for (int i = 0; i < 60; i++) {
        TextStyle st = textStyle(env, 14, RG_WHITE);
        st.shadows = v.hard;
        st.foreground.image_filter = v.filter;
        labels.push_back(paragraphOf(env, "Label number " + std::to_string(i) + " with a shadow", st));
      }
      const int frames = 120, warmup = 20;
      double wall = 0.0;
      for (int frame = 0; frame < frames + warmup; frame++) {
        const auto t0 = std::chrono::steady_clock::now();
        Canvas canvas;
        canvas.setContext(env.context);
        canvas.setSurface(surface, {});
        canvas.clearColor(Color8(40, 44, 52));
        for (int i = 0; i < 60; i++) {
          canvas.drawParagraph(*labels[i], {20.0f + (i % 4) * 310.0f, 20.0f + (i / 4) * 44.0f});
        }
        cmd->reset();
        cmd->begin();
        canvas.encodeCommands(cmd.get());
        cmd->end();
        gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
        fence->wait();
        fence->reset();
        canvas.reset();
        env.context->resetTransientsBuffers();
        env.context->processEvents();
        if (frame >= warmup) {
          wall += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
      }
      std::printf("  60 labels, %-22s %.3f ms/frame\n", v.name, wall / frames);
    }
    gpu.backend->getGraphicsQueue()->waitIdle();
  }
  g_failures += gpu.drainMessages();
}

// ---------------------------------------------------------------------------------------------
// Fill + border (PAPER.md, section 3.3): a stroke drawn right after a fill of the same rect is
// drawn with it as one shape, without the fringe of the fill colour two shapes leave along the
// outer edge. Each case is drawn merged and as two shapes (a draw that changes nothing between
// the fill and the border keeps them apart), against a reference drawn 16x larger and
// box-filtered down (merged too: at that size its edges are a sixteenth of a pixel, the fringe
// two shapes would leave as well). Writes fill_border_{merged,apart,ref}.png.
// ---------------------------------------------------------------------------------------------

namespace fill_border {

constexpr uint32_t COLS = 7;      // the border cases
constexpr uint32_t SMALL_ROWS = 5; // small shapes, one row each, in cells of CELL x CELL_H
constexpr uint32_t CELL = 48;
constexpr uint32_t CELL_H = 44;
constexpr uint32_t BIG_COLS = 3; // a large rounded rect (split, PAPER.md 4.1) per case
constexpr uint32_t BIG_ROWS = 3;
constexpr uint32_t BIG_W = 112, BIG_H = 96;
constexpr uint32_t W = COLS * CELL; // 336, BIG_COLS * BIG_W too
// 508: drawn 16 times larger it stays within the 8192 the canvas clips to.
constexpr uint32_t H = SMALL_ROWS * CELL_H + BIG_ROWS * BIG_H;
constexpr uint32_t S = 16;
static_assert(BIG_COLS * BIG_W <= W && BIG_COLS * BIG_ROWS >= COLS && H * S <= 8192 && W * S <= 8192);

struct Case {
  const char* name;
  float width;
  float dx, dy; // off whole pixels
  Color border;
  Color fill;
};

const Case CASES[COLS] = {
    {"1px", 1.0f, 0.0f, 0.0f, Color8(240, 140, 20), Color8(30, 40, 90)},
    {"1px off", 1.0f, 0.37f, 0.61f, Color8(240, 140, 20), Color8(30, 40, 90)},
    {"0.5px off", 0.5f, 0.25f, 0.5f, Color8(240, 140, 20), Color8(30, 40, 90)},
    {"2px", 2.0f, 0.0f, 0.0f, Color8(240, 140, 20), Color8(30, 40, 90)},
    {"2px off", 2.0f, 0.5f, 0.3f, Color8(240, 140, 20), Color8(30, 40, 90)},
    {"1.5px a=0.5 off", 1.5f, 0.2f, 0.7f, Color8(240, 140, 20, 128), Color8(30, 40, 90)},
    {"1px, fill a=0.6 off", 1.0f, 0.45f, 0.15f, Color8(20, 20, 20), Color8(40, 160, 90, 153)},
};

struct Shape {
  const char* name;
  float w, h, r; // r < 0: a circle w across
};

const Shape SMALL_SHAPES[SMALL_ROWS] = {
    {"rect", 36, 30, 0},
    {"rrect r4", 36, 30, 4},
    {"rrect r8", 36, 30, 8},
    {"rrect r12", 36, 36, 12},
    {"circle d36", 36, 36, -1},
};

// Its inside is at least 4096 pixels for every width above: split.
const Shape BIG {"rrect 100x84 r10 (split)", 100, 84, 10};

constexpr Color PAGE = Color8(236, 236, 236);

/// The cell of case `i` in row `row`: rows past SMALL_ROWS are the large shape, BIG_COLS a row.
void cellOf(uint32_t row, uint32_t i, uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) {
  if (row < SMALL_ROWS) {
    x = i * CELL;
    y = row * CELL_H;
    w = CELL;
    h = CELL_H;
  } else {
    x = (i % BIG_COLS) * BIG_W;
    y = SMALL_ROWS * CELL_H + (i / BIG_COLS) * BIG_H;
    w = BIG_W;
    h = BIG_H;
  }
}

/// `up`: drawn that much larger. `merge` false puts a draw of the page colour on the page
/// between each fill and its border, which changes no pixel but keeps the two apart.
void scene(Canvas& c, float up, bool merge) {
  c.clearColor(PAGE);
  c.scale(up, up);
  Paint separator;
  separator.color = PAGE;
  for (uint32_t row = 0; row < SMALL_ROWS + 1; ++row) {
    const Shape& s = row < SMALL_ROWS ? SMALL_SHAPES[row] : BIG;
    for (uint32_t i = 0; i < COLS; ++i) {
      const Case& k = CASES[i];
      uint32_t x, y, w, h;
      cellOf(row, i, x, y, w, h);
      c.save();
      c.translate(float(x) + (float(w) - s.w) * 0.5f + k.dx, float(y) + (float(h) - s.h) * 0.5f + k.dy);
      Paint fill;
      fill.color = k.fill;
      Paint border;
      border.color = k.border;
      border.style = PaintStyle::Stroke;
      border.stroke.width = k.width;
      const Rect rect = Rect::MakeXYWH(0, 0, s.w, s.h);
      const auto draw = [&](const Paint& p) {
        if (s.r < 0) {
          c.drawCircle(p, {s.w * 0.5f, s.h * 0.5f}, s.w * 0.5f);
        } else if (s.r == 0) {
          c.drawRect(p, rect);
        } else {
          c.drawRoundedRect(p, RRect {rect, Rounding(s.r)});
        }
      };
      draw(fill);
      if (!merge) {
        c.drawRect(separator, Rect::MakeXYWH(-4, -4, 1, 1));
      }
      draw(border);
      c.restore();
    }
  }
}

struct CellError {
  double mean = 0;
  int worst = 0;
};

auto cellError(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint32_t row, uint32_t i) -> CellError {
  uint32_t x0, y0, w, h;
  cellOf(row, i, x0, y0, w, h);
  CellError e;
  double sum = 0;
  for (uint32_t y = y0; y < y0 + h; ++y) {
    for (uint32_t x = x0; x < x0 + w; ++x) {
      for (int k = 0; k < 3; ++k) {
        const size_t o = (size_t(y) * W + x) * 4 + k;
        const int d = std::abs(int(a[o]) - int(b[o]));
        sum += d;
        e.worst = std::max(e.worst, d);
      }
    }
  }
  e.mean = sum / (double(w) * h * 3);
  return e;
}

} // namespace fill_border

void runFillBorderChecks(Gpu& gpu, Env& env, const std::filesystem::path& out_dir) {
  using namespace fill_border;
  const auto render = [&](uint32_t w, uint32_t h, float up, bool merge) {
    return toRgba8(renderScene(gpu, env, [&](Canvas& c, Env&) { scene(c, up, merge); }, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, {}),
                   DXGI_FORMAT_B8G8R8A8_UNORM);
  };
  const auto merged = render(W, H, 1.0f, true);
  const auto apart = render(W, H, 1.0f, false);
  const auto big = render(W * S, H * S, float(S), true);
  std::vector<uint8_t> ref(size_t(W) * H * 4, 255);
  for (uint32_t y = 0; y < H; ++y) {
    for (uint32_t x = 0; x < W; ++x) {
      for (int k = 0; k < 3; ++k) {
        uint32_t sum = 0;
        for (uint32_t sy = 0; sy < S; ++sy) {
          for (uint32_t sx = 0; sx < S; ++sx) {
            sum += big[(size_t(y * S + sy) * W * S + x * S + sx) * 4 + k];
          }
        }
        ref[(size_t(y) * W + x) * 4 + k] = static_cast<uint8_t>((sum + S * S / 2) / (S * S));
      }
    }
  }
  writePng((out_dir / "fill_border_merged.png").string(), W, H, merged);
  writePng((out_dir / "fill_border_apart.png").string(), W, H, apart);
  writePng((out_dir / "fill_border_ref.png").string(), W, H, ref);

  // Merged: what is left is the curvature of small arcs (Vulkan, Radeon 890M: 4 levels at most,
  // at radius 4 off whole pixels). Two shapes: the fringe, 44 to 52 levels on every edge that is
  // not on whole pixels. Without the sdf_border program (an old resource bundle) the two are the
  // same picture and the merged one fails.
  std::printf("fill_border: |error| against a 16x reference, mean / max: merged | two shapes\n");
  for (uint32_t row = 0; row < SMALL_ROWS + 1; ++row) {
    const Shape& s = row < SMALL_ROWS ? SMALL_SHAPES[row] : BIG;
    for (uint32_t i = 0; i < COLS; ++i) {
      const CellError m = cellError(merged, ref, row, i);
      const CellError a = cellError(apart, ref, row, i);
      const bool ok = m.worst <= 8 && m.mean <= 0.25;
      std::printf("  %-26s %-20s %6.3f / %3d | %6.3f / %3d  %s\n", s.name, CASES[i].name, m.mean, m.worst, a.mean, a.worst,
                  ok ? "ok" : "FAIL");
      if (!ok) {
        ++g_failures;
      }
    }
  }
  g_failures += gpu.drainMessages();
}

} // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(_WIN32) && defined(REGFX_GPU_D3D12)
  // regfx_effects_gm --scene <name> [out_dir]: only that scene.
  const char* only_scene = argc > 2 && std::string(argv[1]) == "--scene" ? argv[2] : nullptr;
  const std::filesystem::path out_dir = only_scene ? (argc > 3 ? argv[3] : "effects_gm") : (argc > 1 ? argv[1] : "effects_gm");
  std::filesystem::create_directories(out_dir);

  Gpu gpu;
  if (!gpu.init()) {
    std::fprintf(stderr, "D3D12 unavailable\n");
    return 0;
  }
  std::unique_ptr<Context> context(Context::Create(gpu.backend.get()));
  if (!context->createObjects({nullptr, shaderLoader}, {nullptr, errorCallback})) {
    std::fprintf(stderr, "createObjects failed\n");
    return 1;
  }
  gpu.backend->getGraphicsQueue()->waitIdle();
  FtLibrary ft;
  FontManager fonts(&ft, gpu.backend.get());
  context->setFontManager(&fonts);

  Env env;
  env.context = context.get();
  // REGFX_GM_FONT=<file> replaces the font of every scene (e.g. to look at the text sheets in
  // a particular font).
  std::vector<uint8_t> face_data;
  if (const char* custom = std::getenv("REGFX_GM_FONT")) {
    face_data = loadFile(custom);
  }
  if (face_data.empty()) {
    face_data = loadFile(R"(C:\Windows\Fonts\segoeui.ttf)");
  }
  if (face_data.empty()) {
    face_data = loadFile(R"(C:\Windows\Fonts\arial.ttf)");
  }
  if (!face_data.empty()) {
    auto face = fonts.loadTypeface(face_data);
    env.font = Font(face, 13);
    env.big_font = Font(face, 56);
    env.collection = FontCollection::Create(&fonts);
    env.collection->addTypeface(face);
    env.family = std::string(face->getFamilyName());
  }
  makeImages(env);

  // regfx_effects_gm --svg-bench <assets dir> [out dir]: only the SVG benchmark.
  if (argc > 2 && std::string(argv[1]) == "--svg-bench") {
    const std::filesystem::path bench_out = argc > 3 ? argv[3] : "svg_bench";
    std::filesystem::create_directories(bench_out);
    runSvgBench(gpu, env, argv[2], bench_out);
    return g_failures ? 1 : 0;
  }

  // REGFX_GPU_TRACE=60 regfx_effects_gm --fill-bench: the GPU cost of a pixel of each draw
  // (in a build configured with -DREGFX_GPU_TRACE=ON).
  if (argc > 1 && std::string(argv[1]) == "--fill-bench") {
    runFillBench(gpu, env);
    return 0;
  }

  // regfx_effects_gm --ui-bench [out dir]: what a frame of an ordinary application costs.
  if (argc > 1 && std::string(argv[1]) == "--ui-bench") {
    const std::filesystem::path bench_out = argc > 2 ? argv[2] : "ui_bench";
    std::filesystem::create_directories(bench_out);
    runUiBench(gpu, env, bench_out);
    return g_failures ? 1 : 0;
  }

  if (argc > 2 && std::string(argv[1]) == "--svg-clip-test") {
    SvgDemo demo;
    if (!demo.load(argv[2])) return 1;
    for (float scale : {1.0f, 2.0f, 5.0f, 10.0f}) {
      auto draw = [&](Canvas& c, Env&) { c.translate(-150 * scale, -100 * scale); c.scale(scale, scale); demo.draw(c, 900, 600); };
      auto full = renderScene(gpu, env, draw, 900, 600, DXGI_FORMAT_B8G8R8A8_UNORM, {});
      for (int pass = 0; pass < 3; ++pass) {
        auto crop = renderScene(gpu, env, draw, 300, 200, DXGI_FORMAT_B8G8R8A8_UNORM, {});
        size_t errors = 0;
        for (int y = 0; y < 200; ++y) {
          for (int x = 0; x < 300; ++x) {
            for (int k = 0; k < 4; ++k) {
              if (std::abs(int(full[(y * 900 + x) * 4 + k]) - int(crop[(y * 300 + x) * 4 + k])) > 2) {
                ++errors;
              }
            }
          }
        }
        std::printf("viewport crop scale %.0f pass %d: %zu mismatched channels\n", scale, pass, errors);
        if (errors) {
          ++g_failures;
        }
      }
    }
    return g_failures ? 1 : 0;
  }

  if (only_scene && std::string(only_scene) == "svg_opacity") {
    auto drawable = context->createSvg(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="16">
      <path fill="currentColor" d="M0 0h32v16H0z"/>
      <path fill="currentColor" d="M16 0h32v16H16z"/>
      <path fill="#ff0000" fill-opacity="0.5" d="M48 0h16v16H48z"/>
    </svg>)svg");
    if (!drawable) return 1;
    auto px = renderScene(gpu, env, [&](Canvas& c, Env&) {
      c.clearColor(RG_BLACK);
      drawable->draw(c, {0, 0}, Color8(255, 128, 0, 128));
      drawable->draw(c, {0, 16}, Color8(255, 128, 0));
      drawable->draw(c, {0, 32}, Color8(0, 128, 255, 128));
    }, 64, 48, DXGI_FORMAT_B8G8R8A8_UNORM, {});
    auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
    for (uint32_t x : {8u, 24u, 40u}) {
      probe("SVG half opacity / overlap", rgba, 64, x, 8, 128, 64, 0, 1);
      probe("SVG cached full opacity", rgba, 64, x, 24, 255, 128, 0, 1);
      probe("SVG changed currentColor", rgba, 64, x, 40, 0, 64, 128, 1);
    }
    probe("SVG intrinsic + draw opacity", rgba, 64, 56, 8, 64, 0, 0, 1);
    writePng((out_dir / "svg_opacity.png").string(), 64, 48, rgba);
    return g_failures ? 1 : 0;
  }

  if (only_scene && std::string(only_scene) == "svg_colors") {
    auto drawable = context->createSvg(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="16">
      <path fill="#ff8000" d="M0 0h16v16H0z"/>
      <path fill="#ff0000" d="M16 0h16v16H16z"/>
      <path fill="#0000ff" d="M32 0h16v16H32z"/>
      <path fill="#ff8000" fill-opacity="0.5" d="M48 0h16v16H48z"/>
      <path fill="currentColor" d="M64 0h16v16H64z"/>
    </svg>)svg");
    if (!drawable) return 1;
    auto px = renderScene(gpu, env, [&](Canvas& c, Env&) {
      c.clearColor(RG_BLACK);
      drawable->draw(c, {0, 0}, Color8(255, 128, 0));
    }, 80, 16, DXGI_FORMAT_B8G8R8A8_UNORM, {});
    auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
    probe("SVG orange", rgba, 80, 8, 8, 255, 128, 0, 1);
    probe("SVG red", rgba, 80, 24, 8, 255, 0, 0, 1);
    probe("SVG blue", rgba, 80, 40, 8, 0, 0, 255, 1);
    probe("SVG premultiplied orange", rgba, 80, 56, 8, 128, 64, 0, 1);
    probe("SVG currentColor", rgba, 80, 72, 8, 255, 128, 0, 1);
    writePng((out_dir / "svg_colors.png").string(), 80, 16, rgba);
    return g_failures ? 1 : 0;
  }

  // SvgRendering::Paths against Raster (lunasvg) on the same documents: the tiger, and a sheet
  // of what the path form covers (gradients under transforms, clips, masks, group opacity,
  // dashes, even-odd, currentColor). Writes <name>_raster.png / <name>_paths.png.
  if (only_scene && std::string(only_scene) == "svg_paths") {
    const std::string sheet = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="240" height="240" viewBox="0 0 120 120">
      <defs>
        <linearGradient id="lg" x1="0" y1="0" x2="1" y2="0" gradientTransform="rotate(30 .5 .5)">
          <stop offset="0" stop-color="#f00"/><stop offset=".5" stop-color="#0f0"/><stop offset="1" stop-color="#00f"/>
        </linearGradient>
        <linearGradient id="ls" gradientUnits="userSpaceOnUse" x1="84" y1="84" x2="116" y2="116">
          <stop offset="0" stop-color="#0ff"/><stop offset="1" stop-color="#f80"/>
        </linearGradient>
        <radialGradient id="rg">
          <stop offset="0" stop-color="#ff0"/><stop offset="1" stop-color="#f0f" stop-opacity=".3"/>
        </radialGradient>
        <clipPath id="cs"><circle cx="20" cy="60" r="16"/></clipPath>
        <clipPath id="cm"><circle cx="54" cy="54" r="12"/><rect x="50" y="62" width="26" height="12"/></clipPath>
        <mask id="mk">
          <rect x="82" y="42" width="36" height="36" fill="#fff"/>
          <circle cx="100" cy="56" r="8" fill="#000"/>
          <rect x="82" y="68" width="36" height="10" fill="#808080"/>
        </mask>
      </defs>
      <rect x="2" y="2" width="36" height="36" fill="url(#lg)"/>
      <rect x="42" y="10" width="36" height="20" fill="url(#rg)"/>
      <g opacity=".5"><circle cx="94" cy="20" r="12" fill="#f00"/><circle cx="106" cy="20" r="12" fill="#00f"/></g>
      <g clip-path="url(#cs)">
        <rect x="0" y="40" width="40" height="40" fill="#246"/>
        <path d="M0 44h40M0 52h40M0 60h40M0 68h40M0 76h40" stroke="#fc0" stroke-width="3"/>
      </g>
      <rect x="40" y="40" width="40" height="40" fill="#3a3" clip-path="url(#cm)"/>
      <rect x="80" y="40" width="40" height="40" fill="#c30" mask="url(#mk)"/>
      <path d="M6 112L20 86L34 112" fill="none" stroke="#fff" stroke-width="3"
            stroke-dasharray="6 3" stroke-linecap="round" stroke-linejoin="round"/>
      <path d="M60 84L67 106L48 92L72 92L53 106Z" fill="#0af" fill-rule="evenodd"/>
      <rect x="86" y="86" width="28" height="28" rx="4" fill="currentColor" stroke="url(#ls)" stroke-width="4"/>
    </svg>)svg";
    std::vector<std::pair<std::string, std::string>> docs;
    docs.emplace_back("svg_paths_sheet", sheet);
    // A pattern has no path form: the document is rasterized as with Raster.
    docs.emplace_back("svg_paths_fallback", R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">
      <defs><pattern id="p" width="8" height="8" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="#f80"/><rect x="4" y="4" width="4" height="4" fill="#08f"/>
      </pattern></defs>
      <circle cx="32" cy="32" r="28" fill="url(#p)"/>
    </svg>)svg");
    const std::filesystem::path tiger = std::filesystem::path(__FILE__).parent_path().parent_path() / "assets" / "Ghostscript_Tiger.svg";
    if (auto bytes = loadFile(tiger.string()); !bytes.empty()) {
      docs.emplace_back("svg_paths_tiger", std::string(bytes.begin(), bytes.end()));
    } else {
      std::printf("%s: not found\n", tiger.string().c_str());
      ++g_failures;
    }
    for (const auto& [name, text] : docs) {
      std::vector<uint8_t> images[2];
      for (int mode = 0; mode < 2; ++mode) {
        auto drawable = context->createSvg(text, mode ? SvgRendering::Paths : SvgRendering::Raster);
        if (!drawable) return 1;
        const Point size = drawable->getSize();
        const float scale = 480.0f / std::max(size.x, size.y);
        auto px = renderScene(gpu, env, [&](Canvas& c, Env&) {
          c.clearColor(RG_BLACK);
          c.scale(scale, scale);
          drawable->draw(c, {0, 0}, Color8(255, 255, 255));
        }, 480, 480, DXGI_FORMAT_B8G8R8A8_UNORM, {});
        images[mode] = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
        writePng((out_dir / (name + (mode ? "_paths.png" : "_raster.png"))).string(), 480, 480, images[mode]);
      }
      // Both anti-alias, differently: a thin line or an edge differs pixel by pixel, but hardly
      // over a 4x4 block, where a wrong paint, clip or mask shows as it is.
      constexpr int BLOCK = 4;
      int worst = 0;
      double total = 0.0;
      int blocks = 0;
      for (int by = 0; by < 480; by += BLOCK) {
        for (int bx = 0; bx < 480; bx += BLOCK) {
          for (int k = 0; k < 3; ++k) {
            int sum[2] = {0, 0};
            for (int y = by; y < by + BLOCK; ++y) {
              for (int x = bx; x < bx + BLOCK; ++x) {
                for (int m = 0; m < 2; ++m) {
                  sum[m] += images[m][(static_cast<size_t>(y) * 480 + x) * 4 + k];
                }
              }
            }
            const int d = std::abs(sum[0] - sum[1]) / (BLOCK * BLOCK);
            worst = std::max(worst, d);
            total += d;
            ++blocks;
          }
        }
      }
      const double mean = total / blocks;
      const bool ok = mean < 1.5 && worst <= 32;
      std::printf("  %-24s 4x4 blocks: mean |diff| %.3f, worst %d  %s\n", name.c_str(), mean, worst, ok ? "ok" : "FAIL");
      if (!ok) ++g_failures;
    }
    return g_failures ? 1 : 0;
  }

  // regfx_effects_gm --scene svg_icons <out dir> <icons dir>: every .svg of a directory of
  // icons, drawn as paths at their own size (and at 3/4 and 1.5 of it), against a reference
  // drawn 16x larger and box-filtered down. Writes svg_icons_<scale>_{off,ref}.png.
  if (only_scene && std::string(only_scene) == "svg_icons" && argc > 4) {
    std::vector<std::string> texts;
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(argv[4])) {
      if (entry.path().extension() != ".svg") continue;
      const auto bytes = loadFile(entry.path().string());
      texts.emplace_back(bytes.begin(), bytes.end());
      names.push_back(entry.path().stem().string());
    }
    std::vector<regfx::Arc<Drawable>> icons;
    for (const auto& text : texts) {
      icons.push_back(context->createSvg(text, SvgRendering::Paths));
    }
    constexpr uint32_t COLS = 10;
    const uint32_t rows = (static_cast<uint32_t>(icons.size()) + COLS - 1) / COLS;
    for (float scale : {0.75f, 1.0f, 1.5f}) {
      const uint32_t cell = static_cast<uint32_t>(std::ceil(24.0f * scale)) + 8;
      const uint32_t W = cell * COLS, H = cell * rows;
      const auto scene = [&](Canvas& c, float up) {
        c.clearColor(Color8(24, 26, 32));
        c.scale(up, up);
        for (size_t i = 0; i < icons.size(); ++i) {
          if (!icons[i]) continue;
          c.save();
          c.translate(float((i % COLS) * cell) + 4.0f, float((i / COLS) * cell) + 4.0f);
          // Each as 24 px (a few are drawn at 128).
          const Point size = icons[i]->getSize();
          const float fit = scale * 24.0f / std::max(size.x, size.y);
          c.scale(fit, fit);
          icons[i]->draw(c, {0, 0}, Color8(255, 255, 255));
          c.restore();
        }
      };
      const auto off = toRgba8(renderScene(gpu, env, [&](Canvas& c, Env&) { scene(c, 1.0f); }, W, H, DXGI_FORMAT_B8G8R8A8_UNORM, {}),
                               DXGI_FORMAT_B8G8R8A8_UNORM);
      constexpr uint32_t S = 16;
      const auto big = toRgba8(renderScene(gpu, env, [&](Canvas& c, Env&) { scene(c, float(S)); }, W * S, H * S, DXGI_FORMAT_B8G8R8A8_UNORM, {}),
                               DXGI_FORMAT_B8G8R8A8_UNORM);
      std::vector<uint8_t> ref(size_t(W) * H * 4, 255);
      for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
          for (int k = 0; k < 3; ++k) {
            uint32_t sum = 0;
            for (uint32_t sy = 0; sy < S; ++sy) {
              for (uint32_t sx = 0; sx < S; ++sx) {
                sum += big[(size_t(y * S + sy) * W * S + x * S + sx) * 4 + k];
              }
            }
            ref[(size_t(y) * W + x) * 4 + k] = static_cast<uint8_t>((sum + S * S / 2) / (S * S));
          }
        }
      }
      char tag[32];
      std::snprintf(tag, sizeof tag, "svg_icons_%g", scale);
      writePng((out_dir / (std::string(tag) + "_off.png")).string(), W, H, off);
      writePng((out_dir / (std::string(tag) + "_ref.png")).string(), W, H, ref);
      std::printf("%s: mean / max |error| against the reference, per icon\n", tag);
      double all = 0;
      for (size_t i = 0; i < icons.size(); ++i) {
        const uint32_t ax = static_cast<uint32_t>(i % COLS) * cell, ay = static_cast<uint32_t>(i / COLS) * cell;
        double sum = 0;
        int worst = 0;
        for (uint32_t y = ay; y < ay + cell; ++y) {
          for (uint32_t x = ax; x < ax + cell; ++x) {
            for (int k = 0; k < 3; ++k) {
              const size_t o = (size_t(y) * W + x) * 4 + k;
              const int d = std::abs(int(off[o]) - int(ref[o]));
              sum += d;
              worst = std::max(worst, d);
            }
          }
        }
        const double n = double(cell) * cell * 3;
        all += sum / n;
        std::printf("  %-22s %6.3f / %3d\n", names[i].c_str(), sum / n, worst);
      }
      std::printf("  %-22s %6.3f\n", "(all, mean)", all / icons.size());
    }
    return g_failures ? 1 : 0;
  }

  if (argc > 1 && std::string(argv[1]) == "--aa-test") {
    auto px = renderScene(gpu, env, [](Canvas& c, Env&) {
      c.clearColor(RG_BLACK);
      Paint p; p.color = RG_WHITE;
      for (int i = 1; i <= 3; ++i) {
        Path path;
        path.addRect(Rect::MakeXYWH(float(i * 4), 4, float(i) * 0.25f, 8));
        c.drawPath(p, path);
      }
      Path twice;
      twice.addRect(Rect::MakeXYWH(16, 4, 0.75f, 8));
      twice.addRect(Rect::MakeXYWH(16, 4, 0.75f, 8));
      c.drawPath(p, twice);
      twice.transform(Matrix2D(1, 0, 0, 1, 4, 0));
      twice.setFillRule(FillRule::EvenOdd);
      c.drawPath(p, twice);
      Path opposite;
      opposite.addRect(Rect::MakeXYWH(24, 4, 0.5f, 8));
      opposite.moveTo(24.5f, 4); opposite.lineTo(24.5f, 12);
      opposite.lineTo(25, 12); opposite.lineTo(25, 4); opposite.close();
      c.drawPath(p, opposite);
    }, 32, 16, DXGI_FORMAT_B8G8R8A8_UNORM, {});
    auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
    probe("quarter pixel", rgba, 32, 4, 8, 64, 64, 64, 1);
    probe("half pixel", rgba, 32, 8, 8, 128, 128, 128, 1);
    probe("three quarters pixel", rgba, 32, 12, 8, 191, 191, 191, 1);
    probe("duplicate nonzero", rgba, 32, 16, 8, 191, 191, 191, 1);
    probe("duplicate evenodd", rgba, 32, 20, 8, 0, 0, 0, 1);
    probe("opposite halves", rgba, 32, 24, 8, 255, 255, 255, 1);
    g_failures += gpu.drainMessages();
    return g_failures ? 1 : 0;
  }

  const uint32_t W = 900, H = 600;
  struct SceneDef {
    const char* name;
    std::function<void(Canvas&, Env&)> fn;
  };
  const SceneDef scenes[] = {
      {"shadows", sceneShadows},
      {"layers_blend", sceneLayers},
      {"filters_backdrop", sceneFilters},
      {"images", sceneImages},
      {"blend_coverage", sceneBlendCoverage},
      {"paths", scenePaths},
      {"paths_clip_dash", scenePathsClip},
      {"clips_large_radii", sceneClipsLargeRadii},
      {"text", sceneText},
      {"text_optical", sceneTextOptical},
      {"text_shadow", sceneTextShadow},
  };
  // regfx_effects_gm --scene text_contrast: the sheet to compare with regfx_skia_text_ref,
  // also written as raw RGBA.
  if (only_scene && std::string(only_scene) == "text_contrast") {
    using namespace contrast_sheet;
    auto px = renderScene(gpu, env, sceneTextContrast, WIDTH, HEIGHT, DXGI_FORMAT_B8G8R8A8_UNORM, {});
    auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
    writePng((out_dir / "text_contrast.png").string(), WIDTH, HEIGHT, rgba);
    std::ofstream raw(out_dir / "text_contrast.rgba", std::ios::binary);
    raw.write(reinterpret_cast<const char*>(rgba.data()), static_cast<std::streamsize>(rgba.size()));
    std::printf("text_contrast: written\n");
    g_failures += gpu.drainMessages();
    return g_failures ? 1 : 0;
  }
  for (const auto& sc : scenes) {
    if (only_scene && std::string(sc.name) != only_scene) continue;
    auto px = renderScene(gpu, env, sc.fn, W, H, DXGI_FORMAT_B8G8R8A8_UNORM, {});
    auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
    writePng((out_dir / (std::string(sc.name) + ".png")).string(), W, H, rgba);
    std::printf("%s: written\n", sc.name);
    if (std::string(sc.name) == "layers_blend") {
      // Opaque blue over red inside the layer: the overlap must be 0.5 * blue + 0.5 * background
      // (red fully hidden), unlike per-draw alpha where red shows through.
      probe("group opacity overlap", rgba, W, 300 + 105, 120, 38, 77, 144, 4);
    }
    if (std::string(sc.name) == "blend_coverage") {
      for (int i = 0; i < 7; i++) {
        const uint32_t x = static_cast<uint32_t>(20 + i * COVERAGE_CELL);
        const Color e = COVERAGE_EXPECT[i];
        const auto ch = [](float v) { return static_cast<int>(v * 255.0f + 0.5f); };
        // Centre of the shape: full coverage, so the mode's own result.
        probe((std::string(COVERAGE_MODE_NAMES[i]) + " covered").c_str(), rgba, W, x + 50, 110,
              ch(e.r), ch(e.g), ch(e.b), 2);
        // Rounded corner of the same shape: no coverage, so the destination is untouched.
        probe((std::string(COVERAGE_MODE_NAMES[i]) + " uncovered").c_str(), rgba, W, x + 12, 72,
              255, 255, 0, 2);
      }
    }
    if (std::string(sc.name) == "images") {
      // Display P3 (1,0,0) is outside sRGB: on an sRGB surface it clamps to sRGB red's
      // neighbourhood after gamut mapping (R=255, G=0, B=0 after clipping).
      probe("p3 red on srgb", rgba, W, 750, 280, 255, 0, 0, 2);
    }
  }

  // Context::trimMemory: what it lets go of is made again, so the frame after it is the frame
  // before it, bit for bit - and nothing the GPU still reads is freed (the debug layer).
  if (!only_scene) {
    ContextPrivate* cp = env.context->getPrivate();
    for (const auto& sc : scenes) {
      const std::string name = sc.name;
      if (name != "filters_backdrop" && name != "paths_clip_dash" && name != "clips_large_radii" && name != "text") continue;
      const auto before = renderScene(gpu, env, sc.fn, W, H, DXGI_FORMAT_B8G8R8A8_UNORM, {});
      const size_t pool_before = cp->texture_pool.idleBytes();
      const size_t paths_before = cp->getPathStore().getMemory(cp->path_frame).gpu();
      env.context->trimMemory();
      const size_t pool_after = cp->texture_pool.idleBytes();
      const size_t paths_after = cp->getPathStore().getMemory(cp->path_frame).gpu();
      const auto after = renderScene(gpu, env, sc.fn, W, H, DXGI_FORMAT_B8G8R8A8_UNORM, {});
      size_t differ = before.size() == after.size() ? 0 : 1;
      for (size_t i = 0; i < before.size() && i < after.size(); i++) {
        differ += before[i] != after[i];
      }
      const bool ok = differ == 0 && pool_after == 0 && paths_after == 0;
      const double mb = 1.0 / (1024.0 * 1024.0);
      std::printf("trim_memory %-18s pool %.2f -> %.2f MB, path page %.2f -> %.2f MB, %zu bytes differ after  %s\n", sc.name,
                  pool_before * mb, pool_after * mb, paths_before * mb, paths_after * mb, differ, ok ? "ok" : "FAIL");
      if (!ok) {
        g_failures++;
      }
    }
    g_failures += gpu.drainMessages();
  }

  // Text must move smoothly: slid down in 0.1 px steps (a pan or zoom animation), the ink has to
  // follow the pen within the quarter-pixel positioning grid instead of jumping by whole pixels.
  if (env.font && (!only_scene || std::string(only_scene) == "text")) {
    auto inkCenterY = [&](float y) {
      auto px = renderScene(gpu, env, [y](Canvas& c, Env& e) {
        c.clearColor(RG_BLACK);
        Paint p;
        p.color = RG_WHITE;
        c.drawText(p, Font(e.font.face, 14), {4.3f, y}, "Test Text");
      }, 96, 48, DXGI_FORMAT_B8G8R8A8_UNORM, {});
      auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
      double sum = 0.0, weighted = 0.0;
      for (uint32_t row = 0; row < 48; row++) {
        for (uint32_t col = 0; col < 96; col++) {
          const double v = rgba[(row * 96 + col) * 4];
          sum += v;
          weighted += v * (row + 0.5);
        }
      }
      return sum > 0.0 ? weighted / sum : 0.0;
    };
    const double start = inkCenterY(20.0f);
    double worst = 0.0;
    for (int k = 1; k <= 20; k++) {
      worst = std::max(worst, std::abs(inkCenterY(20.0f + 0.1f * k) - (start + 0.1 * k)));
    }
    // Snapping to whole pixels would give 0.5; the rest is the quarter-pixel grid plus the
    // non-linear coverage correction shifting the centroid a little.
    const bool ok = worst < 0.3;
    std::printf("text motion:\n  worst deviation from the pen while sliding = %.3f px %s\n", worst, ok ? "ok" : "FAIL");
    if (!ok) {
      g_failures++;
    }
  }

  if (env.collection && (!only_scene || std::string(only_scene) == "text_shadow")) {
    runTextShadowChecks(gpu, env, out_dir);
  }

  if (!only_scene || std::string(only_scene) == "image_blur_damage") {
    runImageBlurDamageChecks(gpu, env);
  }

  // regfx_effects_gm --scene fill_border [out dir]: only the fill + border check.
  if (!only_scene || std::string(only_scene) == "fill_border") {
    runFillBorderChecks(gpu, env, out_dir);
  }

  if (only_scene) {
    g_failures += gpu.drainMessages();
    return g_failures ? 1 : 0;
  }

  // P5: the same content on a Display P3 surface. sRGB red must become P3 (0.917, 0.200, 0.139).
  {
    SurfaceProps props;
    props.color_space = ColorSpace::DisplayP3();
    auto px = renderScene(gpu, env, [](Canvas& c, Env&) {
      c.clearColor(RG_BLACK);
      Paint p;
      p.color = RG_RED;
      c.drawRect(p, Rect::MakeXYWH(0, 0, 100, 100));
    }, 128, 128, DXGI_FORMAT_B8G8R8A8_UNORM, props);
    auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
    std::printf("p3_surface:\n");
    probe("sRGB red on P3 surface", rgba, 128, 50, 50, 234, 51, 35, 2);
  }
  // Rects that replace what is under them (CanvasPrivate::drawReplacingRect): an opaque fill
  // of the whole target becomes its clear, and a Src / Clear rect on pixel boundaries is
  // drawn without blending, cut by its own scissor - not a pixel more, not one less.
  {
    auto px = renderScene(gpu, env, [](Canvas& c, Env&) {
      c.clearColor(RG_BLUE);
      Paint p;
      p.color = RG_WHITE;
      c.drawRect(p, Rect::MakeXYWH(10, 10, 50, 50)); // under the fill: never seen
      p.color = RG_RED;
      c.drawRect(p, Rect::MakeXYWH(-4, -4, 200, 200));
      // A compositor wiping its damage: transparent, Src, through a clip.
      c.save();
      c.clipRect(Rect {20, 20, 60, 60});
      p.color = RG_TRANSPARENT;
      p.blend_mode = BlendMode::Src;
      c.drawRect(p, Rect::MakeXYWH(0, 0, 128, 128));
      c.restore();
      // Src with a translucent color, the rect itself on pixel boundaries.
      p.color = ColorF(0.0f, 1.0f, 0.0f, 0.5f);
      c.drawRect(p, Rect {70, 70, 100, 100});
      // Clear, moved by a translation.
      c.save();
      c.translate(70, 10);
      p.blend_mode = BlendMode::Clear;
      c.drawRect(p, Rect {0, 0, 20, 30});
      c.restore();
      // Next to an edge of each, something ordinary that must survive.
      p = {};
      p.color = RG_WHITE;
      c.drawRect(p, Rect {60, 30, 66, 36});
    }, 128, 128, DXGI_FORMAT_B8G8R8A8_UNORM, SurfaceProps {});
    auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
    std::printf("replace_rect:\n");
    probe("opaque fill is the clear", rgba, 128, 5, 5, 255, 0, 0, 0);
    probe("covered rect is gone", rgba, 128, 15, 15, 255, 0, 0, 0);
    probe("wiped: inside", rgba, 128, 40, 40, 0, 0, 0, 0);
    probe("wiped: first column", rgba, 128, 20, 40, 0, 0, 0, 0);
    probe("wiped: left of it", rgba, 128, 19, 40, 255, 0, 0, 0);
    probe("wiped: last row", rgba, 128, 40, 59, 0, 0, 0, 0);
    probe("wiped: below it", rgba, 128, 40, 60, 255, 0, 0, 0);
    probe("wiped: above it", rgba, 128, 40, 19, 255, 0, 0, 0);
    probe("drawn after, beside it", rgba, 128, 60, 32, 255, 255, 255, 0);
    probe("src: inside", rgba, 128, 85, 85, 0, 128, 0, 1);
    probe("src: first column", rgba, 128, 70, 85, 0, 128, 0, 1);
    probe("src: left of it", rgba, 128, 69, 85, 255, 0, 0, 0);
    probe("src: last column", rgba, 128, 99, 85, 0, 128, 0, 1);
    probe("src: right of it", rgba, 128, 100, 85, 255, 0, 0, 0);
    probe("clear: inside", rgba, 128, 80, 25, 0, 0, 0, 0);
    probe("clear: last row", rgba, 128, 80, 39, 0, 0, 0, 0);
    probe("clear: below it", rgba, 128, 80, 40, 255, 0, 0, 0);
    probe("clear: right of it", rgba, 128, 90, 25, 255, 0, 0, 0);
  }
  // HDR: scRGB F16 with SDR white at 203 nits -> sRGB white must read 203/80 = 2.54.
  {
    SurfaceProps props;
    props.color_space = ColorSpace::SRGBLinear();
    props.sdr_white_nits = 203.0f;
    auto px = renderScene(gpu, env, [](Canvas& c, Env&) {
      c.clearColor(RG_BLACK);
      Paint p;
      p.color = RG_WHITE;
      c.drawRect(p, Rect::MakeXYWH(0, 0, 64, 64));
    }, 64, 64, DXGI_FORMAT_R16G16B16A16_FLOAT, props);
    uint16_t h;
    std::memcpy(&h, &px[(32 * 64 + 32) * 8], 2);
    // half -> float
    const uint32_t e = (h >> 10) & 0x1F, m = h & 0x3FF;
    const float v = std::ldexp(1.0f + m / 1024.0f, static_cast<int>(e) - 15);
    const bool ok = std::abs(v - 2.5375f) < 0.01f;
    std::printf("scrgb_surface:\n  probe white = %.4f expect 2.5375 %s\n", v, ok ? "ok" : "FAIL");
    if (!ok) {
      g_failures++;
    }
  }

  // Blur profile: one small dot, sigma 30 via a layer filter (left) and a backdrop (right).
  // The horizontal profile through the centre must be a single smooth bump (monotonic sides).
  {
    auto px = renderScene(gpu, env, [](Canvas& c, Env&) {
      c.clearColor(RG_BLACK);
      Paint p;
      p.color = RG_WHITE;
      LayerRec rec;
      rec.image_filter = ImageFilter::Blur(30, 30);
      c.saveLayer(rec);
      c.drawCircle(p, {200, 200}, 20);
      c.restore();
      c.drawCircle(p, {600, 200}, 20);
      LayerRec back;
      back.bounds = Rect::MakeXYWH(400, 0, 400, 400);
      back.backdrop = ImageFilter::Blur(30, 30);
      c.saveLayer(back);
      c.restore();
    }, 800, 400, DXGI_FORMAT_B8G8R8A8_UNORM, {});
    auto rgba = toRgba8(px, DXGI_FORMAT_B8G8R8A8_UNORM);
    writePng((out_dir / "blur_profile.png").string(), 800, 400, rgba);
    for (int half = 0; half < 2; half++) {
      int reversals = 0;
      int prev = -1, dir = 0;
      std::printf("blur_profile %s:", half ? "backdrop" : "layer");
      for (int x = half * 400 + 60; x < half * 400 + 340; x += 1) {
        const int v = rgba[(200 * 800 + x) * 4];
        if (x % 20 == 0) {
          std::printf(" %d", v);
        }
        if (prev >= 0 && v != prev) {
          const int d = v > prev ? 1 : -1;
          if (dir != 0 && d != dir && std::abs(v - prev) > 1) {
            reversals++;
          }
          dir = d;
        }
        prev = v;
      }
      std::printf("  reversals=%d %s\n", reversals, reversals <= 1 ? "ok" : "FAIL");
      if (reversals > 1) {
        g_failures++;
      }
    }
  }

  // Regression: frosted card with a rounded clip dragged half off-screen and back. The
  // centre frame must be identical before and after (shared Context caches, new Canvas per
  // frame, exactly like the example).
  {
    const uint32_t W2 = 800, H2 = 500;
    auto res = gpu.makeTarget(W2, H2, DXGI_FORMAT_B8G8R8A8_UNORM);
    regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(res.Get());
    auto cmd = gpu.backend->createCommandBuffer();
    auto fence = gpu.backend->createFence();
    EffectsDemo demo;
    const float ds = std::getenv("GM_SCALE") ? static_cast<float>(std::atof(std::getenv("GM_SCALE"))) : 1.25f;
    auto frame = [&](float mx, float my) {
      Canvas c;
      c.setContext(env.context);
      c.setSurface(surface);
      c.scale(ds, ds);
      background(c, static_cast<float>(W2), static_cast<float>(H2));
      colorfulStuff(c, 0, 100, static_cast<float>(W2) / ds, 200);
      demo.draw(c, {mx / ds, my / ds}, 0.0f, env.font);
      cmd->reset();
      cmd->begin();
      c.encodeCommands(cmd.get());
      cmd->end();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      c.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
      return toRgba8(gpu.readback(res.Get(), W2, H2, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
    };
    auto before = frame(250, 160);
    writePng((out_dir / "edge_before.png").string(), W2, H2, before);
    std::vector<uint8_t> at_edge;
    // Long wiggle along the edges: every frame has a new layer size and a new clip mask, the
    // way a mouse-driven card behaves. Caches must not grow without bound.
    for (int i = 0; i <= 600; i++) {
      at_edge = frame(560 + 60 * std::sin(i * 0.37f), 120 + 200 * std::sin(i * 0.11f));
    }
    for (int i = 0; i <= 40; i++) {
      at_edge = frame(250 + i * 9.7f, 160 + i * 3.3f);       // to the right edge
    }
    writePng((out_dir / "edge_right.png").string(), W2, H2, at_edge);
    for (int i = 0; i <= 40; i++) {
      at_edge = frame(250 - i * 8.3f, 160 - i * 5.1f);       // to the top-left corner
    }
    writePng((out_dir / "edge_topleft.png").string(), W2, H2, at_edge);
    auto after = frame(250, 160);
    writePng((out_dir / "edge_after.png").string(), W2, H2, after);
    int diff = 0, maxd = 0;
    for (size_t k = 0; k < before.size(); k++) {
      const int d = std::abs(int(before[k]) - int(after[k]));
      maxd = std::max(maxd, d);
      diff += d > 2;
    }
    std::printf("edge_regression: centre frame before/after drag: %d values differ (max %d) %s\n", diff, maxd, diff == 0 ? "ok" : "FAIL");
    if (diff) {
      g_failures++;
    }
    g_failures += gpu.drainMessages();
  }

  // HDR10: Rec.2020 PQ on a 10-bit surface; SDR white (203 nits) must encode to PQ 0.5807.
  {
    SurfaceProps props;
    props.color_space = ColorSpace::Rec2020PQ();
    props.sdr_white_nits = 203.0f;
    auto px = renderScene(gpu, env, [](Canvas& c, Env&) {
      c.clearColor(RG_BLACK);
      Paint p;
      p.color = RG_WHITE;
      c.drawRect(p, Rect::MakeXYWH(0, 0, 64, 64));
    }, 64, 64, DXGI_FORMAT_R10G10B10A2_UNORM, props);
    uint32_t v;
    std::memcpy(&v, &px[(32 * 64 + 32) * 4], 4);
    const int r = static_cast<int>(v & 0x3FF);
    const bool ok = std::abs(r - 594) <= 2;
    std::printf("pq_surface:\n  probe white = %d / 1023 expect 594 %s\n", r, ok ? "ok" : "FAIL");
    if (!ok) {
      g_failures++;
    }
  }

  // Paths: every pixel the GPU draws must equal the CPU evaluation of the same tiled mesh
  // (white on black, so the red channel is the coverage).
  {
    struct Case {
      const char* name;
      Path path;
      Matrix2D matrix;
      bool stroke = false;
      Stroke st;
      int clip = 0; // 1: the path is an intersect clip of a white rect, 2: a difference clip
    };
    std::vector<Case> cases;
    {
      Case k {"star nonzero", starPath(128, 128, 110), {}};
      cases.push_back(k);
      k.name = "star evenodd";
      k.path.setFillRule(FillRule::EvenOdd);
      k.matrix = Matrix2D(1, 0, 0, 1, 0.37f, 0.61f);
      cases.push_back(k);
      Case b {"blob rotated", blobPath(0, 0, 90, 4), {}};
      b.matrix.translate(130.3f, 126.8f);
      b.matrix.rotate(0.7f);
      b.matrix.scale(1.2f, 0.8f);
      cases.push_back(b);
      Case s {"stroke round", wavePath(20, 128, 216, 80), {}, true};
      s.st.width = 9.0f;
      s.st.cap = Cap::Round;
      s.st.join = Join::Round;
      cases.push_back(s);
      Case t {"tiny stars", Path(), {}};
      for (int i = 0; i < 100; i++) {
        t.path.addPath(starPath(14.0f + static_cast<float>(i % 10) * 24.3f, 14.0f + static_cast<float>(i / 10) * 24.1f, 9.0f));
      }
      cases.push_back(t);
      Case big {"clipped huge", blobPath(128, 128, 4000, 2), {}};
      big.path.addPath(starPath(128, 128, 120));
      big.path.setFillRule(FillRule::EvenOdd);
      cases.push_back(big);
      Case d {"dash round", blobPath(128, 128, 100, 7), {}, true};
      d.st.width = 7.0f;
      d.st.cap = Cap::Round;
      d.st.dash = Dash(22.0f, 15.0f, 5.0f);
      cases.push_back(d);
      Case ci {"clip intersect", blobPath(120.4f, 130.7f, 100, 3), {}};
      ci.clip = 1;
      cases.push_back(ci);
      Case cd {"clip difference", starPath(128.3f, 128.6f, 110), {}};
      cd.clip = 2;
      cases.push_back(cd);
    }
    std::printf("path_exact:\n");
    for (const Case& k : cases) {
      auto px = renderScene(gpu, env, [&](Canvas& c, Env&) {
        c.clearColor(RG_BLACK);
        c.concat(k.matrix);
        Paint p;
        p.color = RG_WHITE;
        if (k.stroke) {
          p.style = PaintStyle::Stroke;
          p.stroke = k.st;
        }
        if (k.clip) {
          c.clipPath(k.path, k.clip == 1 ? ClipOp::Intersect : ClipOp::Difference);
          Matrix2D inv = k.matrix;
          if (inv.invert()) {
            c.concat(inv);
          }
          c.drawRect(p, Rect::MakeXYWH(0, 0, 256, 256));
        } else {
          c.drawPath(p, k.path);
        }
      }, 256, 256, DXGI_FORMAT_B8G8R8A8_UNORM, {});
      pathr::Builder builder;
      pathr::Mesh mesh;
      pathr::BuildParams params;
      params.matrix = k.matrix;
      params.stroke = k.stroke ? &k.st : nullptr;
      params.fill_rule = k.path.getFillRule();
      params.has_clip = true;
      params.clip_r = 256;
      params.clip_b = 256;
      builder.build(k.path, params, mesh);
      int worst = 0, wx = 0, wy = 0;
      double sum = 0.0;
      for (int y = 0; y < 256; y++) {
        for (int x = 0; x < 256; x++) {
          float ref = pathr::coverage(mesh, x - mesh.origin_x, y - mesh.origin_y);
          if (k.clip == 2) {
            ref = 1.0f - ref;
          }
          const int want = static_cast<int>(ref * 255.0f + 0.5f);
          const int got = px[(static_cast<size_t>(y) * 256 + x) * 4 + 2];
          sum += ref;
          if (std::abs(got - want) > worst) {
            worst = std::abs(got - want);
            wx = x;
            wy = y;
          }
        }
      }
      // A clip goes through an 8-bit mask: one more rounding step.
      const bool ok = worst <= (k.clip ? 2 : 1) && sum > 100.0;
      std::printf("  %-14s max |gpu - cpu| = %d/255 at (%d,%d), area %.1f px  %s\n", k.name, worst, wx, wy, sum, ok ? "ok" : "FAIL");
      if (!ok) {
        g_failures++;
      }
    }
  }

  // Path throughput: 1080p, 2000 curved paths. "static": the same Path objects every frame
  // (cached tiling, resident segments). "animated": every path rebuilt and re-tiled per frame.
  {
    auto res = gpu.makeTarget(1920, 1080, DXGI_FORMAT_B8G8R8A8_UNORM);
    regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(res.Get());
    auto cmd = gpu.backend->createCommandBuffer();
    auto fence = gpu.backend->createFence();
    const int count = 2000;
    auto make = [&](int i, float t) {
      const float x = 60.0f + static_cast<float>((i * 7919) % 1800);
      const float y = 60.0f + static_cast<float>((i * 104729) % 960);
      return blobPath(x, y, 18.0f + static_cast<float>(i % 9) * 6.0f + t, i);
    };
    std::vector<Path> paths;
    for (int i = 0; i < count; i++) {
      paths.push_back(make(i, 0.0f));
    }
    double record_ms = 0.0, encode_ms = 0.0;
    auto frame = [&](int f, bool animated) {
      const auto r0 = std::chrono::steady_clock::now();
      Canvas c;
      c.setContext(env.context);
      c.setSurface(surface);
      c.clearColor(Color8(24, 26, 32));
      Paint p;
      for (int i = 0; i < count; i++) {
        p.color = hsv(static_cast<float>(i % 97) / 97.0f, 0.7f, 1.0f).alpha(0.85f);
        if (animated) {
          c.drawPath(p, make(i, std::sin(static_cast<float>(f) * 0.2f) * 3.0f));
        } else {
          c.drawPath(p, paths[static_cast<size_t>(i)]);
        }
      }
      const auto r1 = std::chrono::steady_clock::now();
      cmd->reset();
      cmd->begin();
      c.encodeCommands(cmd.get());
      cmd->end();
      record_ms += std::chrono::duration<double, std::milli>(r1 - r0).count();
      encode_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r1).count();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      c.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
    };
    for (int mode = 0; mode < 2; mode++) {
      const bool animated = mode == 1;
      for (int i = 0; i < 10; i++) {
        frame(i, animated);
      }
      record_ms = encode_ms = 0.0;
      const int frames = 60;
      const auto t0 = std::chrono::steady_clock::now();
      for (int i = 0; i < frames; i++) {
        frame(i, animated);
      }
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
      std::printf("perf: 1080p, %d cubic paths, %s: %.2f ms/frame total, %.2f ms CPU record + %.2f ms encode (debug layer %s)\n", count,
                  animated ? "animated (re-tiled every frame)" : "static (cached)", ms, record_ms / frames, encode_ms / frames, gpu.info ? "on" : "off");
    }
    g_failures += gpu.drainMessages();
    auto rgba = toRgba8(gpu.readback(res.Get(), 1920, 1080, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
    writePng((out_dir / "paths_perf_1080p.png").string(), 1920, 1080, rgba);

    // Many small paths (icon / glyph sized): 30000 stars of 5-12 px, 40 distinct shapes.
    std::vector<Path> shapes;
    for (int i = 0; i < 40; i++) {
      shapes.push_back(i & 1 ? starPath(0, 0, 5.0f + static_cast<float>(i % 8), 5 + i % 3) : blobPath(0, 0, 5.0f + static_cast<float>(i % 8), i));
    }
    const int small_count = 30000;
    double rec = 0.0, enc = 0.0, gpu_ms = 0.0;
    auto small_frame = [&](int f) {
      const auto r0 = std::chrono::steady_clock::now();
      Canvas c;
      c.setContext(env.context);
      c.setSurface(surface);
      c.clearColor(Color8(24, 26, 32));
      Paint p;
      for (int i = 0; i < small_count; i++) {
        p.color = hsv(static_cast<float>(i % 61) / 61.0f, 0.6f, 1.0f);
        c.save();
        c.translate(8.0f + static_cast<float>(i % 240) * 7.95f + static_cast<float>(f % 3), 8.0f + static_cast<float>(i / 240) * 8.5f);
        c.drawPath(p, shapes[static_cast<size_t>(i % 40)]);
        c.restore();
      }
      const auto r1 = std::chrono::steady_clock::now();
      cmd->reset();
      cmd->begin();
      c.encodeCommands(cmd.get());
      cmd->end();
      rec += std::chrono::duration<double, std::milli>(r1 - r0).count();
      enc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r1).count();
      const auto g0 = std::chrono::steady_clock::now();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      gpu_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g0).count();
      c.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
    };
    for (int i = 0; i < 10; i++) {
      small_frame(i);
    }
    rec = enc = gpu_ms = 0.0;
    const auto s0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 60; i++) {
      small_frame(i);
    }
    const double sms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count() / 60;
    std::printf("perf: 1080p, %d small paths (scrolling by whole pixels): %.2f ms/frame total, %.2f ms CPU record + %.2f ms encode\n",
                small_count, sms, rec / 60, enc / 60);
    std::printf("      submit + GPU wait: %.2f ms\n", gpu_ms / 60);
    g_failures += gpu.drainMessages();
    writePng((out_dir / "paths_small_1080p.png").string(), 1920, 1080,
             toRgba8(gpu.readback(res.Get(), 1920, 1080, 4), DXGI_FORMAT_B8G8R8A8_UNORM));
  }

  // Backdrop blur throughput: 1080p, a large frosted panel (sigma 30) over busy content, plus a
  // second blurred card and a drop-shadowed layer. Wall time per frame including the GPU.
  {
    auto res = gpu.makeTarget(1920, 1080, DXGI_FORMAT_B8G8R8A8_UNORM);
    regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(res.Get());
    auto cmd = gpu.backend->createCommandBuffer();
    auto fence = gpu.backend->createFence();
    auto frame = [&](int i) {
      Canvas c;
      c.setContext(env.context);
      c.setSurface(surface);
      background(c, 1920, 1080);
      for (int row = 0; row < 6; row++) {
        colorfulStuff(c, 0, row * 180.0f + std::sin(i * 0.1f) * 20, 1920, 180);
      }
      c.save();
      const RRect panel {Rect::MakeXYWH(160, 140, 1600, 800), Rounding(32)};
      c.clipRoundedRect(panel);
      LayerRec rec;
      rec.backdrop = ImageFilter::Blur(30, 30);
      c.saveLayer(rec);
      Paint tint;
      tint.color = ColorF(1, 1, 1, 0.15f);
      c.drawRect(tint, panel.rect);
      c.restore();
      c.restore();
      c.save();
      c.clipRoundedRect({Rect::MakeXYWH(300, 300, 500, 300), Rounding(20)});
      LayerRec card;
      card.backdrop = ImageFilter::Blur(8, 8);
      c.saveLayer(card);
      c.restore();
      c.restore();
      LayerRec shadow;
      shadow.image_filter = ImageFilter::DropShadow(0, 12, 16, 16, ColorF(0, 0, 0, 0.6f));
      c.saveLayer(shadow);
      Paint p;
      p.color = Color8(250, 250, 255);
      c.drawRoundedRect(p, {Rect::MakeXYWH(1000, 400, 500, 300), Rounding(24)});
      c.restore();
      cmd->reset();
      cmd->begin();
      c.encodeCommands(cmd.get());
      cmd->end();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      c.reset();
      env.context->resetTransientsBuffers();
      env.context->processEvents();
    };
    for (int i = 0; i < 10; i++) {
      frame(i); // warm up pipelines and the target pool
    }
    const int frames = 120;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; i++) {
      frame(i);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / frames;
    std::printf("perf: 1080p frosted panel (sigma 30) + card (sigma 8) + drop shadow layer: %.2f ms/frame (%.0f fps, submit+wait serialized, debug layer %s)\n",
                ms, 1000.0 / ms, gpu.info ? "on" : "off");
    g_failures += gpu.drainMessages();
    auto rgba = toRgba8(gpu.readback(res.Get(), 1920, 1080, 4), DXGI_FORMAT_B8G8R8A8_UNORM);
    writePng((out_dir / "perf_1080p.png").string(), 1920, 1080, rgba);
  }

  std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "PASSED", g_failures);
  return g_failures ? 1 : 0;
#else
  (void) argc;
  (void) argv;
  std::printf("effects_gm: D3D12 only\n");
  return 0;
#endif
}
