// Skia reference for the text contrast sheet (tests/support/text_contrast_sheet.hpp): the same font
// file, FreeType rasterizer, unhinted glyphs and subpixel positioning as regfx, drawn on a CPU
// raster surface without a color space (blending in the encoded space, like regfx's default
// surface). What differs is Skia's own text gamma / contrast handling, which is the point.
//
// Usage: regfx_skia_text_ref <font file> <out.rgba> [contrast gamma]
//   out.rgba: WIDTH x HEIGHT raw RGBA8. With contrast and gamma given, they replace Skia's
//   defaults (contrast 0, gamma 1 turns the correction off).

#include "support/text_contrast_sheet.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkFontTypes.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkSurface.h"
#include "include/core/SkSurfaceProps.h"
#include "include/core/SkTypeface.h"
#include "include/ports/SkFontMgr_data.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace contrast_sheet;

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: regfx_skia_text_ref <font file> <out.rgba> [contrast gamma]\n");
    return 2;
  }
  sk_sp<SkData> data = SkData::MakeFromFileName(argv[1]);
  if (!data) {
    std::fprintf(stderr, "cannot read %s\n", argv[1]);
    return 1;
  }
  sk_sp<SkData> fonts[] = {data};
  sk_sp<SkFontMgr> mgr = SkFontMgr_New_Custom_Data(fonts);
  sk_sp<SkTypeface> typeface = mgr ? mgr->makeFromData(data) : nullptr;
  if (!typeface) {
    std::fprintf(stderr, "cannot load the typeface\n");
    return 1;
  }

  SkSurfaceProps props;
  if (argc >= 5) {
    props = SkSurfaceProps(0, kUnknown_SkPixelGeometry, static_cast<float>(std::atof(argv[3])),
                           static_cast<float>(std::atof(argv[4])));
  }
  const SkImageInfo info = SkImageInfo::Make(WIDTH, HEIGHT, kRGBA_8888_SkColorType, kPremul_SkAlphaType, nullptr);
  std::vector<uint8_t> pixels(static_cast<size_t>(WIDTH) * HEIGHT * 4);
  sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(info, pixels.data(), static_cast<size_t>(WIDTH) * 4, &props);
  if (!surface) {
    std::fprintf(stderr, "cannot create the surface\n");
    return 1;
  }
  SkCanvas* canvas = surface->getCanvas();

  for (int p = 0; p < 4; p++) {
    const Panel& panel = PANELS[p];
    const float px = static_cast<float>((p % 2) * PANEL_W);
    const float py = static_cast<float>((p / 2) * PANEL_H);
    SkPaint bg;
    bg.setColor(SkColorSetRGB(panel.background.r, panel.background.g, panel.background.b));
    canvas->drawRect(SkRect::MakeXYWH(px, py, PANEL_W, PANEL_H), bg);
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(SkColorSetRGB(panel.text.r, panel.text.g, panel.text.b));
    int row = 0;
    for (float size : SIZES) {
      SkFont font(typeface, size);
      font.setSubpixel(true);
      font.setLinearMetrics(true);
      font.setBaselineSnap(false);
      font.setHinting(SkFontHinting::kNone);
      font.setEdging(SkFont::Edging::kAntiAlias);
      canvas->drawSimpleText(SAMPLE, std::strlen(SAMPLE), SkTextEncoding::kUTF8, px + LEFT, py + rowBaseline(row), font,
                             paint);
      row++;
    }
  }

  FILE* out = std::fopen(argv[2], "wb");
  if (!out) {
    std::fprintf(stderr, "cannot write %s\n", argv[2]);
    return 1;
  }
  std::fwrite(pixels.data(), 1, pixels.size(), out);
  std::fclose(out);
  return 0;
}
