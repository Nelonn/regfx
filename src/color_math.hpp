#pragma once

#include <array>
#include <cstdint>

// Colour math shared by the 2D pipeline (regfx::ColorSpace, regfx::Image) and the video module
// (regfx::video, src/video/color_math.hpp). The video module adds the enum-driven layer on top
// of these primitives; the HLSL counterparts live in shaders/color.hlsl.
namespace regfx::detail {

/// Linear light unit of both pipelines: 1.0 == SDR reference white == 203 nits (BT.2408).
constexpr double SDR_WHITE_NITS = 203.0;
/// Peak of the PQ curve (SMPTE ST 2084).
constexpr double PQ_MAX_NITS = 10000.0;

/// Row-major 3x3 matrix of doubles. Colour conversions chain several of these, so they are
/// computed in double precision and only narrowed when handed to the GPU.
struct Mat3 {
  double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

  static auto identity() -> Mat3 { return {}; }
  static auto diag(double a, double b, double c) -> Mat3;

  auto operator*(const Mat3& o) const -> Mat3;
  auto apply(const double v[3], double out[3]) const -> void;
  auto inverse() const -> Mat3;
  auto determinant() const -> double;
};

/// CIE 1931 xy chromaticity.
struct Xy {
  double x = 0.0;
  double y = 0.0;
};

constexpr Xy D50 = {0.3457, 0.3585};
constexpr Xy D65 = {0.3127, 0.3290};

/// xy -> XYZ at unit luminance.
auto xyToXyz(Xy c) -> std::array<double, 3>;

/// Linear RGB -> CIE XYZ for the given primaries, scaled so that RGB (1,1,1) maps to `white`.
/// Returns the identity if a primary has zero luminance (CIE XYZ "primaries").
auto rgbToXyz(Xy red, Xy green, Xy blue, Xy white) -> Mat3;

/// Chromatic adaptation from one white point to another (Bradford cone response).
auto bradford(Xy src_white, Xy dst_white) -> Mat3;

/// Luminance (Y) coefficients of the given primaries.
auto luminanceCoeffs(Xy red, Xy green, Xy blue, Xy white) -> std::array<double, 3>;

// --- Transfer functions ----------------------------------------------------------------------

/// PQ (SMPTE ST 2084): absolute luminance in nits <-> signal in [0, 1].
auto pqEncode(double nits) -> double;
auto pqDecode(double pq) -> double;

/// HLG (ARIB STD-B67) OETF and its inverse, on scene light in [0, 1] (no OOTF).
auto hlgOetf(double scene_light) -> double;
auto hlgInvOetf(double signal) -> double;

/// HLG system gamma for a display peak luminance (BT.2100).
auto hlgSystemGamma(double peak_nits) -> double;

/// Scene light of SDR reference white in HLG: the 75% signal level (BT.2408).
auto hlgReferenceWhite() -> double;

// --- Half floats -----------------------------------------------------------------------------

/// IEEE 754 binary16, round to nearest even, with infinities and NaNs preserved.
auto floatToHalf(float f) -> uint16_t;
auto halfToFloat(uint16_t h) -> float;

} // namespace regfx::detail
