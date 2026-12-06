#pragma once

// CPU ports of the coverage a pixel of a tiled path gets. Tests compare the tiler against an
// independent reference with them, and GPU output against them. The library itself never
// evaluates coverage on the CPU.
//
//   coverage()        from the tiler's own output (pathr::Mesh: float pieces);
//   coveragePacked()  from what the GPU is given (pathr::packPieces: chains of 16-bit points),
//                     a line by line port of PathCoverage in shaders/path.frag.hlsl.
//
// Keep coveragePacked in sync with the shader.

#include "path_raster.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace regfx::pathr {

/// Coverage of the pixel (px, py), relative to the mesh origin.
inline auto coverage(const Mesh& mesh, int px, int py) -> float {
  auto saturate = [](float v) { return std::clamp(v, 0.0f, 1.0f); };
  for (const Tile& tile : mesh.tiles) {
    const int qw = tile.seg_count ? (tile.w & 0xFF) : tile.w;
    const int qh = tile.seg_count ? (tile.w >> 8) : TILE;
    if (py < tile.y || py >= tile.y + qh || px < tile.x || px >= tile.x + qw) continue;
    // Pixel position inside the tile the quad belongs to.
    const float fx = static_cast<float>(px - (tile.x & ~(TILE - 1)));
    const float fy = static_cast<float>(py - (tile.y & ~(TILE - 1)));
    float area = static_cast<float>(tile.backdrop);
    for (uint32_t i = 0; i < tile.seg_count; i++) {
      const Segment& s = mesh.segments[tile.seg_offset + i];
      const float m0 = s.y0 >= 24.0f ? 1.0f : 0.0f;
      const float m1 = s.y1 >= 24.0f ? 1.0f : 0.0f;
      const float y0 = s.y0 - EDGE_FLAG * m0 - fy;
      const float y1 = s.y1 - EDGE_FLAG * m1 - fy;
      const float edge = m1 * saturate(1.0f - y1) - m0 * saturate(1.0f - y0);
      const float y0c = saturate(y0), y1c = saturate(y1);
      const float xa = s.x0 - fx + (y0c - y0) * s.slope;
      const float xb = s.x0 - fx + (y1c - y0) * s.slope;
      const float lo = std::min(xa, xb), hi = std::max(xa, xb);
      const float span = hi - lo;
      const float l = saturate(lo), r = saturate(hi);
      const float left = std::max(std::min(hi, 0.0f) - lo, 0.0f);
      const float integral = left + (r - l) * (1.0f - 0.5f * (l + r));
      const float a = span > 1e-7f ? integral / span : 1.0f - saturate(0.5f * (lo + hi));
      area += edge + a * (y1c - y0c);
    }
    if (mesh.even_odd) return std::abs(area - 2.0f * std::round(0.5f * area));
    return std::min(std::abs(area), 1.0f);
  }
  return 0.0f;
}

/// A mesh in the form PathStore keeps it: the tiles, and their pieces as packed points (two
/// per texel; a tile's seg_offset / seg_count are in texels).
struct PackedMesh {
  std::vector<uint32_t> points;
  std::vector<Tile> tiles;
  bool even_odd = false;
};

inline auto pack(const Mesh& mesh) -> PackedMesh {
  PackedMesh out;
  out.even_odd = mesh.even_odd;
  out.points.resize(mesh.segments.size() * 2);
  uint32_t texels = 0;
  for (Tile t : mesh.tiles) {
    if (t.seg_count) {
      const uint32_t n = packPieces(mesh.segments.data() + t.seg_offset, t.seg_count, out.points.data() + static_cast<size_t>(texels) * 2);
      t.seg_offset = texels;
      t.seg_count = n;
      texels += n;
    }
    out.tiles.push_back(t);
  }
  out.points.resize(static_cast<size_t>(texels) * 2);
  return out;
}

/// Coverage of the pixel (px, py), relative to the mesh origin.
inline auto coveragePacked(const PackedMesh& mesh, int px, int py) -> float {
  auto saturate = [](float v) { return std::clamp(v, 0.0f, 1.0f); };
  for (const Tile& tile : mesh.tiles) {
    const int qw = tile.seg_count ? (tile.w & 0xFF) : tile.w;
    const int qh = tile.seg_count ? (tile.w >> 8) : TILE;
    if (py < tile.y || py >= tile.y + qh || px < tile.x || px >= tile.x + qw) continue;
    const float fx = static_cast<float>(px - (tile.x & ~(TILE - 1)));
    const float fy = static_cast<float>(py - (tile.y & ~(TILE - 1)));
    float area = static_cast<float>(tile.backdrop);
    float a0x = 0.0f, a0y = 0.0f, e0 = 0.0f, y0c = 0.0f;
    for (uint32_t i = 0; i < tile.seg_count * 2; i++) {
      const uint32_t q = mesh.points[static_cast<size_t>(tile.seg_offset) * 2 + i];
      const uint32_t qx = q & 0xFFFFu, qy = q >> 16;
      const float a1x = static_cast<float>(qx & 0x7FFFu) * (1.0f / 2047.0f) - fx;
      const float a1y = static_cast<float>(qy & 0x7FFFu) * (1.0f / 2047.0f) - fy;
      const float e1 = (qy & 0x8000u) != 0 ? saturate(1.0f - a1y) : 0.0f;
      const float y1c = saturate(a1y);
      if ((qx & 0x8000u) == 0) {
        const float dy = a1y - a0y;
        const float slope = dy != 0.0f ? (a1x - a0x) / dy : 0.0f;
        const float xa = a0x + (y0c - a0y) * slope;
        const float xb = a0x + (y1c - a0y) * slope;
        const float lo = std::min(xa, xb), hi = std::max(xa, xb);
        const float span = hi - lo;
        const float l = saturate(lo), r = saturate(hi);
        const float left = std::max(std::min(hi, 0.0f) - lo, 0.0f);
        const float integral = left + (r - l) * (1.0f - 0.5f * (l + r));
        const float a = span > 1e-7f ? integral / span : 1.0f - saturate(0.5f * (lo + hi));
        area += e1 - e0 + a * (y1c - y0c);
      }
      a0x = a1x;
      a0y = a1y;
      e0 = e1;
      y0c = y1c;
    }
    if (mesh.even_odd) return std::abs(area - 2.0f * std::round(0.5f * area));
    return std::min(std::abs(area), 1.0f);
  }
  return 0.0f;
}

} // namespace regfx::pathr
