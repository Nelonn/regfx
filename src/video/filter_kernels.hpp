#pragma once

#include <regfx/video.hpp>
#include <vector>

namespace regfx::video::detail {

constexpr int ORTHO_LUT_ROWS = 64;
constexpr int ORTHO_MAX_TAPS = 64; // Must match video_scale_ortho.frag.hlsl
constexpr int POLAR_LUT_SIZE = 256;
constexpr int POLAR_MAX_RADIUS_PX = 12; // Must match video_scale_polar.frag.hlsl

auto kernelRadius(const FilterFunction& f) -> double;
auto evalKernel(const FilterFunction& f, double x) -> double;

// Support radius in source pixels at stretch 1.
auto filterRadius(const FilterConfig& cfg) -> double;
auto evalFilter(const FilterConfig& cfg, double x) -> double;

struct OrthoLut {
  int taps = 0;
  int rows = 0;
  double stretch = 1.0;
  std::vector<float> weights; // rows x taps rounded up to 4, rows sum to 1
};

// `scale` is source pixels per destination pixel.
auto buildOrthoLut(const FilterConfig& cfg, double scale, int rows = ORTHO_LUT_ROWS) -> OrthoLut;

struct PolarLut {
  double radius = 0.0;
  std::vector<float> values; // values[i] = filter(i / (size - 1) * radius)
};

auto buildPolarLut(const FilterConfig& cfg, int size = POLAR_LUT_SIZE) -> PolarLut;

void polarStretch(const FilterConfig& cfg, double scale_x, double scale_y, double& sx, double& sy);

auto besselJ1(double x) -> double;
auto besselI0(double x) -> double;

} // namespace regfx::video::detail
