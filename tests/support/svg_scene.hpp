#pragma once

// Renderer-neutral scene for path benchmarks: a flat list of filled / stroked shapes read
// from the subset of SVG that tiger and paris-30k use (g, path; fill, stroke, stroke-width,
// opacity, fill-opacity, stroke-opacity, fill-rule, transform). Shared by regfx_effects_gm
// and regfx_skia_bench so that both renderers draw exactly the same thing, the same way.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace svgscene {

enum Verb : uint8_t { MOVE, LINE, CUBIC, CLOSE };

struct Shape {
  std::vector<uint8_t> verbs;
  std::vector<float> pts; // x, y pairs: 1 for MOVE / LINE, 3 for CUBIC
  float m[6] = {1, 0, 0, 1, 0, 0}; // a b c d tx ty (x' = a x + c y + tx)
  bool has_fill = true;
  bool has_stroke = false;
  bool even_odd = false;
  float fill[4] = {0, 0, 0, 1};   // unpremultiplied sRGB
  float stroke[4] = {0, 0, 0, 1};
  float stroke_width = 1.0f;
};

struct Scene {
  std::vector<Shape> shapes;
  float width = 0, height = 0;
  size_t segments = 0; // lines + cubics
};

/// View transform of benchmark frame `f` for a `w` x `h` target (a b c d tx ty).
///   mode 0: fixed            the scene fitted to the target
///   mode 1: pan              moves by whole pixels
///   mode 2: zoom + rotate    every frame has a different scale and angle
inline void viewMatrix(const Scene& s, int mode, int f, float w, float h, float out[6]) {
  const float fit = std::min(w / s.width, h / s.height);
  float scale = fit, angle = 0.0f, px = 0.0f, py = 0.0f;
  if (mode == 1) {
    px = static_cast<float>((f * 7) % 90 - 45);
    py = static_cast<float>((f * 3) % 50 - 25);
  } else if (mode == 2) {
    scale = fit * (1.6f + 0.9f * std::sin(static_cast<float>(f) * 0.13f));
    angle = static_cast<float>(f) * 0.021f;
  }
  const float cs = std::cos(angle) * scale, sn = std::sin(angle) * scale;
  const float cx = s.width * 0.5f, cy = s.height * 0.5f;
  out[0] = cs;
  out[1] = sn;
  out[2] = -sn;
  out[3] = cs;
  out[4] = w * 0.5f + px - (cs * cx - sn * cy);
  out[5] = h * 0.5f + py - (sn * cx + cs * cy);
}

namespace detail {

struct State {
  float m[6] = {1, 0, 0, 1, 0, 0};
  bool has_fill = true, has_stroke = false, even_odd = false;
  float fill[3] = {0, 0, 0}, stroke[3] = {0, 0, 0};
  float opacity = 1, fill_opacity = 1, stroke_opacity = 1, stroke_width = 1;
};

inline void mul(const float a[6], const float b[6], float out[6]) {
  const float r[6] = {a[0] * b[0] + a[2] * b[1], a[1] * b[0] + a[3] * b[1], a[0] * b[2] + a[2] * b[3],
                      a[1] * b[2] + a[3] * b[3], a[0] * b[4] + a[2] * b[5] + a[4], a[1] * b[4] + a[3] * b[5] + a[5]};
  std::memcpy(out, r, sizeof(r));
}

inline auto number(const char*& p, const char* end, float& out) -> bool {
  while (p < end && (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r' || *p == '\t')) {
    p++;
  }
  if (p >= end) return false;
  const char* s = p;
  if (*p == '-' || *p == '+') {
    p++;
  }
  bool digits = false;
  while (p < end && *p >= '0' && *p <= '9') {
    p++, digits = true;
  }
  if (p < end && *p == '.') {
    p++;
    while (p < end && *p >= '0' && *p <= '9') {
      p++, digits = true;
    }
  }
  if (!digits) {
    p = s;
    return false;
  }
  if (p < end && (*p == 'e' || *p == 'E')) {
    const char* e = p + 1;
    if (e < end && (*e == '-' || *e == '+')) {
      e++;
    }
    if (e < end && *e >= '0' && *e <= '9') {
      while (e < end && *e >= '0' && *e <= '9') {
        e++;
      }
      p = e;
    }
  }
  char buf[64];
  const size_t n = std::min<size_t>(static_cast<size_t>(p - s), sizeof(buf) - 1);
  std::memcpy(buf, s, n);
  buf[n] = 0;
  out = std::strtof(buf, nullptr);
  return true;
}

inline auto color(const std::string& v, float rgb[3], bool& present) -> void {
  if (v == "none") {
    present = false;
    return;
  }
  present = true;
  auto hex = [](char c) -> int { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; };
  if (v.size() == 4 && v[0] == '#') {
    for (int i = 0; i < 3; i++) {
      rgb[i] = static_cast<float>(hex(v[1 + i]) * 17) / 255.0f;
    }
  } else if (v.size() == 7 && v[0] == '#') {
    for (int i = 0; i < 3; i++) {
      rgb[i] = static_cast<float>(hex(v[1 + 2 * i]) * 16 + hex(v[2 + 2 * i])) / 255.0f;
    }
  } else if (v == "white") {
    rgb[0] = rgb[1] = rgb[2] = 1.0f;
  } else {
    rgb[0] = rgb[1] = rgb[2] = 0.0f;
  }
}

inline void transform(const std::string& v, float m[6]) {
  const char* p = v.data();
  const char* end = p + v.size();
  while (p < end) {
    while (p < end && (*p == ' ' || *p == ',')) {
      p++;
    }
    const char* name = p;
    while (p < end && *p != '(') {
      p++;
    }
    if (p >= end) break;
    const std::string fn(name, p);
    p++;
    float a[6];
    int n = 0;
    while (n < 6 && number(p, end, a[n])) {
      n++;
    }
    while (p < end && *p != ')') {
      p++;
    }
    p++;
    float t[6] = {1, 0, 0, 1, 0, 0};
    if (fn == "matrix" && n == 6) {
      std::memcpy(t, a, sizeof(t));
    } else if (fn == "translate" && n >= 1) {
      t[4] = a[0];
      t[5] = n > 1 ? a[1] : 0.0f;
    } else if (fn == "scale" && n >= 1) {
      t[0] = a[0];
      t[3] = n > 1 ? a[1] : a[0];
    } else if (fn == "rotate" && n >= 1) {
      const float r = a[0] * 3.14159265f / 180.0f;
      t[0] = std::cos(r);
      t[1] = std::sin(r);
      t[2] = -t[1];
      t[3] = t[0];
    }
    mul(m, t, m);
  }
}

inline void pathData(const std::string& d, Shape& out, size_t& segments) {
  const char* p = d.data();
  const char* end = p + d.size();
  float cx = 0, cy = 0, sx = 0, sy = 0, lx = 0, ly = 0; // current, subpath start, last control
  char cmd = 0, prev = 0;
  auto line = [&](float x, float y) {
    out.verbs.push_back(LINE);
    out.pts.insert(out.pts.end(), {x, y});
    cx = x;
    cy = y;
    segments++;
  };
  auto cubic = [&](float x1, float y1, float x2, float y2, float x, float y) {
    out.verbs.push_back(CUBIC);
    out.pts.insert(out.pts.end(), {x1, y1, x2, y2, x, y});
    lx = x2;
    ly = y2;
    cx = x;
    cy = y;
    segments++;
  };
  while (p < end) {
    while (p < end && (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r' || *p == '\t')) {
      p++;
    }
    if (p >= end) break;
    if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) {
      cmd = *p++;
    } else if (cmd == 'M') {
      cmd = 'L'; // implicit lineto after the first pair
    } else if (cmd == 'm') {
      cmd = 'l';
    }
    const bool rel = cmd >= 'a';
    const float ox = rel ? cx : 0.0f, oy = rel ? cy : 0.0f;
    float a[6];
    auto take = [&](int n) {
      for (int i = 0; i < n; i++) {
        if (!number(p, end, a[i])) {
          return false;
        }
      }
      return true;
    };
    switch (cmd | 32) {
      case 'm':
        if (!take(2)) return;
        cx = sx = ox + a[0];
        cy = sy = oy + a[1];
        out.verbs.push_back(MOVE);
        out.pts.insert(out.pts.end(), {cx, cy});
        break;
      case 'l':
        if (!take(2)) return;
        line(ox + a[0], oy + a[1]);
        break;
      case 'h':
        if (!take(1)) return;
        line(ox + a[0], cy);
        break;
      case 'v':
        if (!take(1)) return;
        line(cx, oy + a[0]);
        break;
      case 'c':
        if (!take(6)) return;
        cubic(ox + a[0], oy + a[1], ox + a[2], oy + a[3], ox + a[4], oy + a[5]);
        break;
      case 's': {
        if (!take(4)) return;
        const bool smooth = (prev | 32) == 'c' || (prev | 32) == 's';
        const float x1 = smooth ? 2 * cx - lx : cx, y1 = smooth ? 2 * cy - ly : cy;
        cubic(x1, y1, ox + a[0], oy + a[1], ox + a[2], oy + a[3]);
        break;
      }
      case 'q': {
        if (!take(4)) return;
        // Degree elevation: both renderers get the same cubic.
        const float qx = ox + a[0], qy = oy + a[1], x = ox + a[2], y = oy + a[3];
        cubic(cx + (qx - cx) * 2 / 3, cy + (qy - cy) * 2 / 3, x + (qx - x) * 2 / 3, y + (qy - y) * 2 / 3, x, y);
        break;
      }
      case 'z':
        out.verbs.push_back(CLOSE);
        cx = sx;
        cy = sy;
        cmd = 0; // Numeric data cannot implicitly repeat closepath.
        break;
      default: return; // unsupported command (arcs): stop here
    }
    prev = cmd;
  }
}

} // namespace detail

inline auto load(const std::string& file, Scene& scene) -> bool {
  std::ifstream f(file, std::ios::binary | std::ios::ate);
  if (!f) return false;
  std::string s(static_cast<size_t>(f.tellg()), 0);
  f.seekg(0);
  f.read(s.data(), static_cast<std::streamsize>(s.size()));

  std::vector<detail::State> stack(1);
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  float page_w = 0, page_h = 0;
  size_t pos = 0;
  while ((pos = s.find('<', pos)) != std::string::npos) {
    size_t p = pos + 1;
    if (s.compare(p, 2, "/g") == 0) {
      if (stack.size() > 1) {
        stack.pop_back();
      }
      pos = p;
      continue;
    }
    size_t e = p;
    while (e < s.size() && (std::isalnum(static_cast<unsigned char>(s[e])) || s[e] == ':')) {
      e++;
    }
    const std::string tag = s.substr(p, e - p);
    const size_t close = s.find('>', e);
    if (close == std::string::npos) break;
    pos = close;
    if (tag != "g" && tag != "path" && tag != "svg") continue;
    const bool self_closing = s[close - 1] == '/';

    detail::State st = stack.back();
    st.opacity = 1.0f; // not inherited: folded into the alphas below
    float opacity = 1.0f;
    std::string d;
    float view[4] = {0, 0, 0, 0};
    bool has_view = false;
    size_t a = e;
    while (a < close) {
      while (a < close && (s[a] == ' ' || s[a] == '\n' || s[a] == '\r' || s[a] == '\t' || s[a] == '/')) {
        a++;
      }
      size_t ne = a;
      while (ne < close && s[ne] != '=' && s[ne] != ' ') {
        ne++;
      }
      if (ne >= close || s[ne] != '=') break;
      const std::string name = s.substr(a, ne - a);
      const char quote = s[ne + 1];
      const size_t ve = s.find(quote, ne + 2);
      if (ve == std::string::npos || ve > close) break;
      const std::string value = s.substr(ne + 2, ve - ne - 2);
      a = ve + 1;
      if (name == "d") {
        d = value;
      } else if (name == "fill") {
        detail::color(value, st.fill, st.has_fill);
      } else if (name == "stroke") {
        detail::color(value, st.stroke, st.has_stroke);
      } else if (name == "stroke-width") {
        st.stroke_width = std::strtof(value.c_str(), nullptr);
      } else if (name == "opacity") {
        opacity = std::strtof(value.c_str(), nullptr);
      } else if (name == "fill-opacity") {
        st.fill_opacity = std::strtof(value.c_str(), nullptr);
      } else if (name == "stroke-opacity") {
        st.stroke_opacity = std::strtof(value.c_str(), nullptr);
      } else if (name == "fill-rule") {
        st.even_odd = value == "evenodd";
      } else if (name == "transform") {
        detail::transform(value, st.m);
      } else if (name == "viewBox") {
        const char* vp = value.data();
        has_view = detail::number(vp, vp + value.size(), view[0]) && detail::number(vp, vp + value.size(), view[1]) &&
                   detail::number(vp, vp + value.size(), view[2]) && detail::number(vp, vp + value.size(), view[3]);
      }
    }
    st.fill_opacity *= opacity;
    st.stroke_opacity *= opacity;
    if (tag == "svg" && has_view) {
      scene.width = view[2];
      scene.height = view[3];
    }
    if (tag == "path" && !d.empty() && (st.has_fill || st.has_stroke)) {
      Shape shape;
      detail::pathData(d, shape, scene.segments);
      if (!shape.verbs.empty()) {
        std::memcpy(shape.m, st.m, sizeof(shape.m));
        shape.has_fill = st.has_fill;
        shape.has_stroke = st.has_stroke;
        shape.even_odd = st.even_odd;
        for (int i = 0; i < 3; i++) {
          shape.fill[i] = st.fill[i];
          shape.stroke[i] = st.stroke[i];
        }
        shape.fill[3] = st.fill_opacity;
        shape.stroke[3] = st.stroke_opacity;
        shape.stroke_width = st.stroke_width;
        for (size_t i = 0; i + 1 < shape.pts.size(); i += 2) {
          const float x = st.m[0] * shape.pts[i] + st.m[2] * shape.pts[i + 1] + st.m[4];
          const float y = st.m[1] * shape.pts[i] + st.m[3] * shape.pts[i + 1] + st.m[5];
          x0 = std::min(x0, x);
          y0 = std::min(y0, y);
          x1 = std::max(x1, x);
          y1 = std::max(y1, y);
        }
        // A file without a viewBox (paris-30k) starts with its page rectangle; geometry
        // outside of it is clipped by the target, as in other renderers' versions of the test.
        if (scene.shapes.empty()) {
          page_w = x1;
          page_h = y1;
        }
        scene.shapes.push_back(std::move(shape));
      }
    } else if (tag == "g" && !self_closing) {
      stack.push_back(st);
    }
  }
  if (scene.width <= 0 || scene.height <= 0) {
    scene.width = page_w;
    scene.height = page_h;
  }
  return !scene.shapes.empty();
}

/// Minimal PNG writer (stored deflate blocks), RGBA8.
inline void writePng(const std::string& path, uint32_t w, uint32_t h, const uint8_t* rgba) {
  static uint32_t table[256];
  if (!table[1]) {
    for (uint32_t n = 0; n < 256; n++) {
      uint32_t c = n;
      for (int k = 0; k < 8; k++) {
        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      }
      table[n] = c;
    }
  }
  auto crc = [&](const std::vector<uint8_t>& d) {
    uint32_t c = ~0u;
    for (uint8_t v : d) {
      c = table[(c ^ v) & 0xFF] ^ (c >> 8);
    }
    return ~c;
  };
  std::vector<uint8_t> raw;
  raw.reserve((static_cast<size_t>(w) * 4 + 1) * h);
  for (uint32_t y = 0; y < h; y++) {
    raw.push_back(0);
    raw.insert(raw.end(), rgba + static_cast<size_t>(y) * w * 4, rgba + static_cast<size_t>(y + 1) * w * 4);
  }
  std::vector<uint8_t> z = {0x78, 0x01};
  uint32_t a = 1, b = 0;
  for (uint8_t v : raw) {
    a = (a + v) % 65521;
    b = (b + a) % 65521;
  }
  for (size_t off = 0; off < raw.size(); off += 65535) {
    const size_t n = std::min<size_t>(65535, raw.size() - off);
    z.insert(z.end(), {static_cast<uint8_t>(off + n == raw.size()), static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8),
                       static_cast<uint8_t>(~n), static_cast<uint8_t>(~n >> 8)});
    z.insert(z.end(), raw.begin() + static_cast<ptrdiff_t>(off), raw.begin() + static_cast<ptrdiff_t>(off + n));
  }
  const uint32_t adler = (b << 16) | a;
  for (int i = 3; i >= 0; i--) {
    z.push_back(static_cast<uint8_t>(adler >> (i * 8)));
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
    const uint32_t c = crc(td);
    const uint8_t cb[4] = {uint8_t(c >> 24), uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c)};
    f.write(reinterpret_cast<const char*>(cb), 4);
  };
  chunk("IHDR", {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w), uint8_t(h >> 24), uint8_t(h >> 16),
                 uint8_t(h >> 8), uint8_t(h), 8, 6, 0, 0, 0});
  chunk("IDAT", z);
  chunk("IEND", {});
}

/// Raw RGBA8 dump, so two benchmark programs can compare their images without a PNG reader.
inline void writeRaw(const std::string& path, const std::vector<uint8_t>& rgba) {
  std::ofstream f(path, std::ios::binary);
  f.write(reinterpret_cast<const char*>(rgba.data()), static_cast<std::streamsize>(rgba.size()));
}

inline auto readRaw(const std::string& path) -> std::vector<uint8_t> {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return {};
  std::vector<uint8_t> d(static_cast<size_t>(f.tellg()));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(d.data()), static_cast<std::streamsize>(d.size()));
  return d;
}

} // namespace svgscene
