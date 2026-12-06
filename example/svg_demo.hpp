#pragma once

#include "../tests/support/svg_scene.hpp"
#include <regfx/canvas.hpp>
#include <regfx/path.hpp>
#include <iostream>

// Uses the benchmark SVG subset: paths/groups, solid fills and strokes.
class SvgDemo {
  struct Item { regfx::Path path; regfx::Matrix2D m; regfx::Paint fill, stroke; bool has_fill, has_stroke; };
  std::vector<Item> items;
  svgscene::Scene scene;
public:
  bool active() const { return !items.empty(); }
  bool load(const std::string& file) {
    svgscene::Scene next;
    if (!svgscene::load(file, next) || !(next.width > 0) || !(next.height > 0)) {
      std::cerr << "Cannot load SVG path scene: " << file << '\n'; return false;
    }
    std::vector<Item> result;
    for (const auto& sh : next.shapes) {
      Item it;
      const float* p = sh.pts.data();
      for (auto v : sh.verbs) {
        switch (v) {
          case svgscene::MOVE: it.path.moveTo(p[0], p[1]); p += 2; break;
          case svgscene::LINE: it.path.lineTo(p[0], p[1]); p += 2; break;
          case svgscene::CUBIC: it.path.cubicTo(p[0], p[1], p[2], p[3], p[4], p[5]); p += 6; break;
          default: it.path.close(); break;
        }
      }
      if (sh.even_odd) {
        it.path.setFillRule(regfx::FillRule::EvenOdd);
      }
      it.m = regfx::Matrix2D(sh.m[0], sh.m[1], sh.m[2], sh.m[3], sh.m[4], sh.m[5]);
      it.has_fill = sh.has_fill; it.has_stroke = sh.has_stroke;
      it.fill.color = regfx::ColorF(sh.fill[0], sh.fill[1], sh.fill[2], sh.fill[3]);
      it.stroke.color = regfx::ColorF(sh.stroke[0], sh.stroke[1], sh.stroke[2], sh.stroke[3]);
      it.stroke.style = regfx::PaintStyle::Stroke;
      it.stroke.stroke.width = sh.stroke_width;
      result.push_back(std::move(it));
    }
    scene = std::move(next); items = std::move(result); return true;
  }
  void draw(regfx::Canvas& c, float w, float h) const {
    float v[6]; svgscene::viewMatrix(scene, 0, 0, w, h, v);
    c.concat(regfx::Matrix2D(v[0], v[1], v[2], v[3], v[4], v[5]));
    for (const auto& it : items) {
      c.save(); c.concat(it.m);
      if (it.has_fill) {
        c.drawPath(it.fill, it.path);
      }
      if (it.has_stroke) {
        c.drawPath(it.stroke, it.path);
      }
      c.restore();
    }
  }
};
