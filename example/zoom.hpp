#pragma once

#include <algorithm>
#include <cmath>

struct ZoomState {
  float current_scale = 1.0f;
  float target_scale = 1.0f;
  float translate_x = 0.0f;
  float translate_y = 0.0f;
  float target_translate_x = 0.0f;
  float target_translate_y = 0.0f;
  double last_time = 0.0;

  static constexpr float ZOOM_SPEED = 5.0f;
  static constexpr float ZOOM_FACTOR = 1.2f;
  static constexpr float MIN_SCALE = 0.1f;
  static constexpr float MAX_SCALE = 10.0f;

  void update(double current_time) {
    if (last_time == 0.0) {
      last_time = current_time;
      return;
    }

    float dt = static_cast<float>(current_time - last_time);
    last_time = current_time;

    float lerp_factor = 1.0f - expf(-ZOOM_SPEED * dt);

    current_scale += (target_scale - current_scale) * lerp_factor;
    translate_x += (target_translate_x - translate_x) * lerp_factor;
    translate_y += (target_translate_y - translate_y) * lerp_factor;
  }

  void zoom(float mouse_x, float mouse_y, float delta, int window_width, int window_height) {
    if (delta == 0 || !std::isfinite(delta)) return;
    float new_scale = target_scale;
    if (delta > 0) {
      new_scale *= ZOOM_FACTOR;
    } else {
      new_scale /= ZOOM_FACTOR;
    }

    new_scale = std::max(MIN_SCALE, std::min(MAX_SCALE, new_scale));

    if (new_scale != target_scale) {
      float world_x = (mouse_x - translate_x) / current_scale;
      float world_y = (mouse_y - translate_y) / current_scale;

      target_scale = new_scale;
      target_translate_x = mouse_x - world_x * target_scale;
      target_translate_y = mouse_y - world_y * target_scale;
    }
  }
};
