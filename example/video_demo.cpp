#include "video_demo.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace regfx;

namespace {

constexpr uint32_t W = 384;
constexpr uint32_t H = 216;
constexpr double PI = 3.14159265358979323846;

struct Rgb {
  double r, g, b;
};

auto pqEncode(double nits) -> double {
  const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
  const double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
  const double y = std::pow(std::clamp(nits / 10000.0, 0.0, 1.0), m1);
  return std::pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
}

auto hue(double h) -> Rgb {
  h = std::fmod(h, 1.0) * 6.0;
  const double x = 1.0 - std::abs(std::fmod(h, 2.0) - 1.0);
  switch (static_cast<int>(h)) {
    case 0: return {1, x, 0};
    case 1: return {x, 1, 0};
    case 2: return {0, 1, x};
    case 3: return {0, x, 1};
    case 4: return {x, 0, 1};
    default: return {1, 0, x};
  }
}

auto sdrPixel(uint32_t x, uint32_t y) -> Rgb {
  if (y < H / 2) {
    static const Rgb bars[7] = {{.75, .75, .75}, {.75, .75, 0}, {0, .75, .75}, {0, .75, 0}, {.75, 0, .75}, {.75, 0, 0}, {0, 0, .75}};
    return bars[std::min<uint32_t>(x * 7 / W, 6)];
  }
  if (y < H * 3 / 4) {
    const double v = static_cast<double>(x) / (W - 1);
    return {v, v, v};
  }
  if (x < W / 2) { // 1px lines with growing period: aliasing / ringing check
    const uint32_t period = 1 + x / 24;
    const double v = ((x / period) & 1) ? 0.9 : 0.1;
    return {v, v, v};
  }
  const double cx = x - W * 0.75, cy = y - H * 0.875;
  const double v = 0.5 + 0.5 * std::cos((cx * cx + cy * cy) * 0.035);
  return {v, v, v};
}

// Linear BT.2020, nits
auto hdrPixel(uint32_t x, uint32_t y) -> Rgb {
  if (y < H / 2) {
    // White, BT.2020 primaries, BT.709 primaries
    static const Rgb bars[7] = {
        {1000, 1000, 1000},
        {1000, 0, 0},
        {0, 1000, 0},
        {0, 0, 1000},
        {627.4, 69.1, 16.4},
        {329.3, 919.5, 88.0},
        {43.3, 11.4, 895.6},
    };
    return bars[std::min<uint32_t>(x * 7 / W, 6)];
  }
  if (y < H * 3 / 4) { // Luminance ramp 0..4000 nits, perceptually spaced
    const double t = static_cast<double>(x) / (W - 1);
    const double n = 4000.0 * t * t * t;
    return {n, n, n};
  }
  const Rgb c = hue(static_cast<double>(x) / W);
  const double n = 600.0;
  return {c.r * n, c.g * n, c.b * n};
}

struct Ycc {
  double y, cb, cr;
};

auto toYcc(Rgb c, double kr, double kb) -> Ycc {
  const double y = kr * c.r + (1.0 - kr - kb) * c.g + kb * c.b;
  return {y, (c.b - y) / (2.0 * (1.0 - kb)), (c.r - y) / (2.0 * (1.0 - kr))};
}

template<class Sample, class Pixel>
void buildPlanes(Pixel pixel, double kr, double kb, int bits, std::vector<Sample>& luma, std::vector<Sample>& chroma) {
  const double s = std::ldexp(1.0, bits - 8);
  const int shift = static_cast<int>(sizeof(Sample) * 8) - bits;
  auto code = [&](double v) -> Sample { return static_cast<Sample>(static_cast<uint32_t>(std::lround(v)) << shift); };
  luma.resize(W * H);
  chroma.resize(W * H / 2);
  for (uint32_t y = 0; y < H; y++) {
    for (uint32_t x = 0; x < W; x++) {
      luma[y * W + x] = code(16.0 * s + 219.0 * s * std::clamp(toYcc(pixel(x, y), kr, kb).y, 0.0, 1.0));
    }
  }
  for (uint32_t y = 0; y < H / 2; y++) {
    for (uint32_t x = 0; x < W / 2; x++) {
      Ycc a = toYcc(pixel(2 * x, 2 * y), kr, kb);
      Ycc b = toYcc(pixel(2 * x, 2 * y + 1), kr, kb);
      const double cb = (a.cb + b.cb) * 0.5, cr = (a.cr + b.cr) * 0.5;
      chroma[(y * W / 2 + x) * 2 + 0] = code(128.0 * s + 224.0 * s * std::clamp(cb, -0.5, 0.5));
      chroma[(y * W / 2 + x) * 2 + 1] = code(128.0 * s + 224.0 * s * std::clamp(cr, -0.5, 0.5));
    }
  }
}

template<class Sample>
auto upload(Context* ctx, PixelFormat format, uint32_t w, uint32_t h, const std::vector<Sample>& data, const char* label) -> Arc<Texture> {
  TextureDesc desc;
  desc.size = {w, h};
  desc.pixel_format = format;
  desc.usage = RG_TEXTURE_USAGE_SHADER_READ;
  desc.label = label;
  return ctx->createTexture(desc, ByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(Sample)));
}

} // namespace

auto VideoDemo::Create(Context* context, Resources resources, ErrorCallback error) -> std::unique_ptr<VideoDemo> {
  std::unique_ptr<VideoDemo> demo(new VideoDemo());
  demo->sdr_renderer_.reset(video::Renderer::Create(context, resources, error));
  demo->hdr_renderer_.reset(video::Renderer::Create(context, resources, error));
  if (!demo->sdr_renderer_ || !demo->hdr_renderer_) return nullptr;

  {
    std::vector<uint8_t> luma, chroma;
    buildPlanes<uint8_t>(sdrPixel, 0.2126, 0.0722, 8, luma, chroma);
    video::layout::semiPlanar420(demo->sdr_frame_,
                                 upload(context, PixelFormat::R8Unorm, W, H, luma, "sdr_luma"),
                                 upload(context, PixelFormat::R8G8Unorm, W / 2, H / 2, chroma, "sdr_chroma"));
    demo->sdr_frame_.color = video::ColorSpace::BT709();
    demo->sdr_frame_.repr = {video::Matrix::BT709, video::Range::Limited, 8};
  }
  {
    auto pq = [](uint32_t x, uint32_t y) -> Rgb {
      const Rgb n = hdrPixel(x, y);
      return {pqEncode(n.r), pqEncode(n.g), pqEncode(n.b)};
    };
    std::vector<uint16_t> luma, chroma;
    buildPlanes<uint16_t>(pq, 0.2627, 0.0593, 10, luma, chroma);
    video::layout::semiPlanar420(demo->hdr_frame_,
                                 upload(context, PixelFormat::R16Unorm, W, H, luma, "hdr_luma"),
                                 upload(context, PixelFormat::R16G16Unorm, W / 2, H / 2, chroma, "hdr_chroma"));
    demo->hdr_frame_.color = video::ColorSpace::HDR10();
    demo->hdr_frame_.color.hdr.max_luma = 4000.0f;
    demo->hdr_frame_.color.hdr.max_cll = 4000.0f;
    demo->hdr_frame_.repr = {video::Matrix::BT2020_NCL, video::Range::Limited, 10};
  }
  return demo;
}

VideoDemo::~VideoDemo() = default;

void VideoDemo::render(CommandBuffer* cmd, const Arc<Texture>& surface, float time) {
  const Size s = surface->getDesc().size;
  const float margin = 16.0f;
  const float top = s.height * 0.42f;
  const float avail_w = (s.width - margin * 3.0f) * 0.5f;
  const float avail_h = s.height - top - margin;
  // Animated size covers both upscaling and downscaling.
  const float zoom = 0.75f + 0.25f * std::sin(time * 0.7f);
  const float w = std::min(avail_w, avail_h * 16.0f / 9.0f) * zoom;
  const float h = w * 9.0f / 16.0f;

  const video::RenderParams params = video::RenderParams::highQuality();

  video::Target target;
  target.texture = surface;
  target.color = video::ColorSpace::SRGB();
  target.clear = false;

  target.rect = {margin, top, margin + w, top + h};
  sdr_renderer_->render(cmd, sdr_frame_, target, params);

  target.rect = {margin * 2.0f + avail_w, top, margin * 2.0f + avail_w + w, top + h};
  hdr_renderer_->render(cmd, hdr_frame_, target, params);
}
