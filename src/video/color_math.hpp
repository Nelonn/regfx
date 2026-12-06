#pragma once

#include <regfx/video.hpp>

#include "../color_math.hpp"

namespace regfx::video::detail {

// Linear light unit: 1.0 == 203 nits. Shared with the 2D pipeline (src/color_math.hpp).
using regfx::detail::PQ_MAX_NITS;
using regfx::detail::SDR_WHITE_NITS;

using Mat3 = regfx::detail::Mat3;

// out = mat * in + t
struct Affine3 {
  Mat3 mat = {};
  double t[3] = {0, 0, 0};
};

auto rawPrimaries(Primaries p) -> RawPrimaries;
auto isValid(const RawPrimaries& p) -> bool;

auto rgbToXyz(const RawPrimaries& p) -> Mat3;
auto bradford(Chromaticity src_white, Chromaticity dst_white) -> Mat3;
// Linear RGB to linear RGB with Bradford white point adaptation.
auto primariesConversion(const RawPrimaries& src, const RawPrimaries& dst) -> Mat3;
auto gamutContains(const RawPrimaries& outer, const RawPrimaries& inner) -> bool;

auto luminanceCoeffs(const RawPrimaries& p) -> std::array<double, 3>;
auto matrixCoeffs(Matrix m, double& kr, double& kb) -> bool;

auto bt2020ToLms() -> Mat3;
auto lmsToIctcp(bool hlg) -> Mat3;

// Code values to R'G'B'. BT2020_CL and ICtCp only get range normalization,
// the shader does the non-separable part.
auto decodeMatrix(Matrix m, Range r, int bits) -> Affine3;

auto isHdr(Transfer t) -> bool;
auto nominalPeak(Transfer t) -> double;
// Per channel; HLG excludes the OOTF.
auto eotf(Transfer t, double v, double hlg_peak_nits = 1000.0) -> double;
auto oetf(Transfer t, double linear, double hlg_peak_nits = 1000.0) -> double;
using regfx::detail::hlgSystemGamma;
using regfx::detail::pqDecode;
using regfx::detail::pqEncode;

auto sigmoidize(double x, double center, double slope) -> double;
auto unsigmoidize(double x, double center, double slope) -> double;

// Chroma sample offset in plane texels.
void chromaOffset(ChromaLocation loc, uint8_t shift_x, uint8_t shift_y, float& off_x, float& off_y);

using regfx::detail::floatToHalf;

} // namespace regfx::video::detail
