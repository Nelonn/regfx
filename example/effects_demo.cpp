#include "effects_demo.hpp"

#include <cmath>
#include <vector>

using namespace regfx;

EffectsDemo::EffectsDemo() {
  // Procedural "photo": hue rings, mipmapped so it stays crisp-but-clean when scaled down.
  const uint32_t n = 256;
  std::vector<uint8_t> px(n * n * 4);
  for (uint32_t y = 0; y < n; y++) {
    for (uint32_t x = 0; x < n; x++) {
      const float fx = (x + 0.5f) / n - 0.5f;
      const float fy = (y + 0.5f) / n - 0.5f;
      const float a = std::atan2(fy, fx);
      const float r = std::sqrt(fx * fx + fy * fy);
      uint8_t* p = &px[(y * n + x) * 4];
      p[0] = static_cast<uint8_t>(127 + 127 * std::sin(a * 3 + r * 20));
      p[1] = static_cast<uint8_t>(127 + 127 * std::sin(a * 3 + r * 20 + 2.1f));
      p[2] = static_cast<uint8_t>(127 + 127 * std::sin(a * 3 + r * 20 + 4.2f));
      p[3] = 255;
    }
  }
  ImageOptions options;
  options.mipmaps = true;
  image_ = Image::MakeRaster(ImageInfo::Make(n, n, ColorType::RGBA8888, AlphaType::Opaque), px.data(), 0, options);
}

void EffectsDemo::draw(Canvas& canvas, Point mouse, float time, const Font& font) {
  const float w = 300.0f;
  const float h = 180.0f;
  const Rect card = Rect::MakeXYWH(mouse.x + 24.0f, mouse.y + 24.0f, w, h);
  const RRect rcard {card, Rounding(22)};

  canvas.drawBoxShadow(rcard, {{0, 14}, 40, 0, ColorF(0, 0, 0, 0.45f)});

  const uint32_t saved = canvas.save();
  canvas.clipRoundedRect(rcard);
  LayerRec glass;
  glass.backdrop = ImageFilter::ColorFilter(ColorFilter::Matrix(ColorMatrix::Saturation(1.5f)), ImageFilter::Blur(18, 18));
  canvas.saveLayer(glass);
  Paint tint;
  tint.color = ColorF(1, 1, 1, 0.14f);
  canvas.drawRect(tint, card);
  canvas.drawBoxShadow(rcard, {{0, 1}, 2, 0, ColorF(1, 1, 1, 0.35f), true});

  const float pulse = 0.5f + 0.5f * std::sin(time * 2.0f);
  canvas.drawImageRRect(image_, Rect {0, 0, 256, 256},
                        {Rect::MakeXYWH(card.min_x + 18, card.min_y + 18, 72, 72), Rounding(36)},
                        SamplingOptions::Mipmap());
  Paint badge;
  badge.color = ColorF(1.0f, 0.45f, 0.2f, 0.6f + 0.4f * pulse);
  badge.blend_mode = BlendMode::ColorDodge;
  canvas.drawCircle(badge, {card.min_x + 80, card.min_y + 80}, 12);

  if (font) {
    Paint text;
    text.color = RG_WHITE;
    canvas.drawText(text, font, {card.min_x + 108, card.min_y + 48}, "Frosted glass");
    text.color = ColorF(1, 1, 1, 0.7f);
    canvas.drawText(text, font, {card.min_x + 108, card.min_y + 70}, "backdrop blur + saturate");
    canvas.drawText(text, font, {card.min_x + 108, card.min_y + 90}, "analytic shadows");
  }

  // The Porter-Duff modes whose result depends on how much of a pixel the shape covers: one
  // pass each where the device blends with two sources, two offscreen layers where it does
  // not. The picture is the same either way, and the same on every backend.
  Paint bar;
  bar.color = ColorF(0.2f, 0.6f, 1.0f, 0.9f);
  canvas.drawRoundedRect(bar, {Rect::MakeXYWH(card.min_x + 18, card.min_y + 122, 264, 40), Rounding(8)});
  const BlendMode coverage_modes[] = {BlendMode::Src, BlendMode::SrcIn, BlendMode::SrcOut, BlendMode::DstIn,
                                      BlendMode::DstATop, BlendMode::Modulate, BlendMode::Clear};
  for (int i = 0; i < 7; i++) {
    Paint dot;
    dot.color = ColorF(1.0f, 0.8f, 0.1f, 0.8f);
    dot.blend_mode = coverage_modes[i];
    canvas.drawCircle(dot, {card.min_x + 38.0f + 37.0f * static_cast<float>(i), card.min_y + 138.0f}, 14.0f);
  }
  canvas.restore();
  canvas.restore(saved);
}
