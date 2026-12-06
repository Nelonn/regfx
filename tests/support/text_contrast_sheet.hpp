#pragma once

// Layout of the text contrast sheet, shared by regfx_effects_gm (scene "text_contrast") and
// the Skia reference renderer (tests/reference/skia_text_ref.cpp) so both draw the same thing: the same
// line in several sizes over four text / background color pairs. No kerning or ligatures, so
// glyph positions are plain advance sums in both renderers.

#include <cstdint>

namespace contrast_sheet {

constexpr int WIDTH = 900;
constexpr int HEIGHT = 520;
constexpr int PANEL_W = 450;
constexpr int PANEL_H = 260;

struct Rgb {
  uint8_t r, g, b;
};

struct Panel {
  Rgb text;
  Rgb background;
};

constexpr Panel PANELS[4] = {
    {{0, 0, 0}, {255, 255, 255}},       // black on white
    {{255, 255, 255}, {0, 0, 0}},       // white on black
    {{200, 200, 200}, {40, 40, 40}},    // light gray on dark gray
    {{90, 160, 255}, {16, 20, 24}},     // blue on near black
};

constexpr float SIZES[] = {9, 10, 11, 12, 13, 14, 16, 18, 24, 36};
constexpr const char* SAMPLE = "Hamburgevons minimum 0123456789";

/// Baseline of row `i` inside a panel and the top of its band (the next row's band starts
/// where this one ends).
constexpr float LEFT = 10.0f;

inline auto rowTop(int i) -> int {
  float y = 6.0f;
  for (int k = 0; k < i; k++) {
    y += static_cast<float>(static_cast<int>(SIZES[k] * 1.3f + 4.0f));
  }
  return static_cast<int>(y);
}

inline auto rowBaseline(int i) -> float {
  return static_cast<float>(rowTop(i) + static_cast<int>(SIZES[i]));
}

} // namespace contrast_sheet
