#pragma once

#include <regfx/canvas.hpp>

/// Live showcase of layers and effects: a frosted-glass card following the mouse (backdrop
/// blur + saturation, analytic box shadow, rounded image, advanced blend badge).
class EffectsDemo {
public:
  EffectsDemo();

  void draw(regfx::Canvas& canvas, regfx::Point mouse, float time, const regfx::Font& font);

private:
  regfx::Arc<regfx::Image> image_;
};
