#include "color_math.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace regfx::video::detail {

namespace {

constexpr Chromaticity D65 = {0.3127f, 0.3290f};
constexpr Chromaticity D50 = {0.3457f, 0.3585f};
constexpr Chromaticity ILL_C = {0.3100f, 0.3160f};
constexpr Chromaticity DCI = {0.3140f, 0.3510f};
constexpr Chromaticity ILL_E = {1.0f / 3.0f, 1.0f / 3.0f};
constexpr Chromaticity ACES = {0.32168f, 0.33767f};

constexpr auto prim(float rx, float ry, float gx, float gy, float bx, float by, Chromaticity w) -> RawPrimaries {
  return {{rx, ry}, {gx, gy}, {bx, by}, w};
}

auto xy(Chromaticity c) -> regfx::detail::Xy {
  return {c.x, c.y};
}

} // namespace

auto rawPrimaries(Primaries p) -> RawPrimaries {
  switch (p) {
    case Primaries::BT601_525: return prim(0.630f, 0.340f, 0.310f, 0.595f, 0.155f, 0.070f, D65);
    case Primaries::BT601_625: return prim(0.640f, 0.330f, 0.290f, 0.600f, 0.150f, 0.060f, D65);
    case Primaries::Unknown:
    case Primaries::BT709: return prim(0.640f, 0.330f, 0.300f, 0.600f, 0.150f, 0.060f, D65);
    case Primaries::BT470M: return prim(0.670f, 0.330f, 0.210f, 0.710f, 0.140f, 0.080f, ILL_C);
    case Primaries::EBU3213: return prim(0.630f, 0.340f, 0.295f, 0.605f, 0.155f, 0.077f, D65);
    case Primaries::BT2020: return prim(0.708f, 0.292f, 0.170f, 0.797f, 0.131f, 0.046f, D65);
    case Primaries::Apple: return prim(0.625f, 0.340f, 0.280f, 0.595f, 0.115f, 0.070f, D65);
    case Primaries::Adobe: return prim(0.640f, 0.330f, 0.210f, 0.710f, 0.150f, 0.060f, D65);
    case Primaries::ProPhoto: return prim(0.7347f, 0.2653f, 0.1596f, 0.8404f, 0.0366f, 0.0001f, D50);
    case Primaries::CIE1931: return prim(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, ILL_E);
    case Primaries::DCI_P3: return prim(0.680f, 0.320f, 0.265f, 0.690f, 0.150f, 0.060f, DCI);
    case Primaries::DisplayP3: return prim(0.680f, 0.320f, 0.265f, 0.690f, 0.150f, 0.060f, D65);
    case Primaries::VGamut: return prim(0.730f, 0.280f, 0.165f, 0.840f, 0.100f, -0.030f, D65);
    case Primaries::SGamut: return prim(0.730f, 0.280f, 0.140f, 0.855f, 0.100f, -0.050f, D65);
    case Primaries::Film_C: return prim(0.681f, 0.319f, 0.243f, 0.692f, 0.145f, 0.049f, ILL_C);
    case Primaries::ACES_AP0: return prim(0.7347f, 0.2653f, 0.0f, 1.0f, 0.0001f, -0.0770f, ACES);
    case Primaries::ACES_AP1: return prim(0.713f, 0.293f, 0.165f, 0.830f, 0.128f, 0.044f, ACES);
  }
  return prim(0.640f, 0.330f, 0.300f, 0.600f, 0.150f, 0.060f, D65);
}

auto isValid(const RawPrimaries& p) -> bool {
  return p.white.y > 0.0f && (p.red.x != p.green.x || p.red.y != p.green.y) &&
         (p.green.x != p.blue.x || p.green.y != p.blue.y);
}

auto rgbToXyz(const RawPrimaries& p) -> Mat3 {
  return regfx::detail::rgbToXyz(xy(p.red), xy(p.green), xy(p.blue), xy(p.white));
}

auto bradford(Chromaticity src_white, Chromaticity dst_white) -> Mat3 {
  return regfx::detail::bradford(xy(src_white), xy(dst_white));
}

auto primariesConversion(const RawPrimaries& src, const RawPrimaries& dst) -> Mat3 {
  Mat3 m = rgbToXyz(src);
  if (src.white.x != dst.white.x || src.white.y != dst.white.y) {
    m = bradford(src.white, dst.white) * m;
  }
  return rgbToXyz(dst).inverse() * m;
}

auto gamutContains(const RawPrimaries& outer, const RawPrimaries& inner) -> bool {
  Mat3 m = primariesConversion(inner, outer);
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      if (m.m[i][j] < -1e-4) return false;
    }
  }
  return true;
}

auto luminanceCoeffs(const RawPrimaries& p) -> std::array<double, 3> {
  return regfx::detail::luminanceCoeffs(xy(p.red), xy(p.green), xy(p.blue), xy(p.white));
}

auto matrixCoeffs(Matrix m, double& kr, double& kb) -> bool {
  switch (m) {
    case Matrix::BT601:
      kr = 0.299;
      kb = 0.114;
      return true;
    case Matrix::BT709:
      kr = 0.2126;
      kb = 0.0722;
      return true;
    case Matrix::SMPTE240M:
      kr = 0.212;
      kb = 0.087;
      return true;
    case Matrix::BT2020_NCL:
    case Matrix::BT2020_CL:
      kr = 0.2627;
      kb = 0.0593;
      return true;
    default: return false;
  }
}

auto bt2020ToLms() -> Mat3 {
  Mat3 r;
  const double v[3][3] = {
      {1688.0 / 4096.0, 2146.0 / 4096.0, 262.0 / 4096.0},
      {683.0 / 4096.0, 2951.0 / 4096.0, 462.0 / 4096.0},
      {99.0 / 4096.0, 309.0 / 4096.0, 3688.0 / 4096.0},
  };
  std::memcpy(r.m, v, sizeof(v));
  return r;
}

auto lmsToIctcp(bool hlg) -> Mat3 {
  Mat3 r;
  if (hlg) {
    const double v[3][3] = {
        {0.5, 0.5, 0.0},
        {3625.0 / 4096.0, -7465.0 / 4096.0, 3840.0 / 4096.0},
        {9500.0 / 4096.0, -9212.0 / 4096.0, -288.0 / 4096.0},
    };
    std::memcpy(r.m, v, sizeof(v));
  } else {
    const double v[3][3] = {
        {0.5, 0.5, 0.0},
        {6610.0 / 4096.0, -13613.0 / 4096.0, 7003.0 / 4096.0},
        {17933.0 / 4096.0, -17390.0 / 4096.0, -543.0 / 4096.0},
    };
    std::memcpy(r.m, v, sizeof(v));
  }
  return r;
}

auto decodeMatrix(Matrix m, Range r, int bits) -> Affine3 {
  bits = std::clamp(bits, 8, 16);
  const double s = std::ldexp(1.0, bits - 8);
  const double maxv = std::ldexp(1.0, bits) - 1.0;

  // Luma to [0, 1], chroma to [-0.5, 0.5]
  double ay, by, ac, bc;
  if (r == Range::Full) {
    ay = 1.0 / maxv;
    by = 0.0;
    ac = 1.0 / maxv;
    bc = -std::ldexp(1.0, bits - 1) / maxv;
  } else {
    ay = 1.0 / (219.0 * s);
    by = -16.0 * s / (219.0 * s);
    ac = 1.0 / (224.0 * s);
    bc = -128.0 * s / (224.0 * s);
  }

  Affine3 out;
  if (m == Matrix::RGB) {
    out.mat = Mat3::diag(ay, ay, ay);
    out.t[0] = out.t[1] = out.t[2] = by;
    return out;
  }

  Mat3 norm = Mat3::diag(ay, ac, ac);
  const double off[3] = {by, bc, bc};

  Mat3 conv;
  double kr = 0, kb = 0;
  if (m == Matrix::YCgCo) {
    const double v[3][3] = {{1, -1, 1}, {1, 1, 0}, {1, -1, -1}};
    std::memcpy(conv.m, v, sizeof(v));
  } else if (m == Matrix::BT2020_CL || m == Matrix::ICtCp) {
    conv = Mat3::identity();
  } else {
    if (!matrixCoeffs(m, kr, kb)) {
      matrixCoeffs(Matrix::BT709, kr, kb);
    }
    const double kg = 1.0 - kr - kb;
    const double v[3][3] = {
        {1.0, 0.0, 2.0 * (1.0 - kr)},
        {1.0, -2.0 * kb * (1.0 - kb) / kg, -2.0 * kr * (1.0 - kr) / kg},
        {1.0, 2.0 * (1.0 - kb), 0.0},
    };
    std::memcpy(conv.m, v, sizeof(v));
  }

  out.mat = conv * norm;
  conv.apply(off, out.t);
  return out;
}

namespace {

constexpr double VLOG_B = 0.00873;
constexpr double VLOG_C = 0.241514;
constexpr double VLOG_D = 0.598206;

constexpr double SLOG_A = 0.432699;
constexpr double SLOG_B = 0.037584;
constexpr double SLOG_C = 0.616596 + 0.03;

auto gammaOf(Transfer t) -> double {
  switch (t) {
    case Transfer::Gamma18: return 1.8;
    case Transfer::Gamma20: return 2.0;
    case Transfer::Gamma22: return 2.2;
    case Transfer::Gamma24: return 2.4;
    case Transfer::Gamma26: return 2.6;
    case Transfer::Gamma28: return 2.8;
    case Transfer::Unknown:
    case Transfer::BT1886: return 2.4;
    default: return 1.0;
  }
}

} // namespace

auto isHdr(Transfer t) -> bool {
  return nominalPeak(t) > 1.0 + 1e-6;
}

auto nominalPeak(Transfer t) -> double {
  switch (t) {
    case Transfer::PQ: return PQ_MAX_NITS / SDR_WHITE_NITS;
    case Transfer::HLG: return 1000.0 / SDR_WHITE_NITS;
    case Transfer::VLog: return 46.0855;
    case Transfer::SLog1: return 6.52;
    case Transfer::SLog2: return 9.212;
    case Transfer::ST428: return 52.37 / 48.0;
    default: return 1.0;
  }
}

auto eotf(Transfer t, double v, double hlg_peak_nits) -> double {
  switch (t) {
    case Transfer::Linear: return v;
    case Transfer::SRGB:
      return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    case Transfer::ProPhoto:
      return v < 16.0 / 512.0 ? v / 16.0 : std::pow(v, 1.8);
    case Transfer::ST428:
      return std::pow(std::max(v, 0.0), 2.6) * 52.37 / 48.0;
    case Transfer::PQ:
      return pqDecode(v) / SDR_WHITE_NITS;
    case Transfer::HLG: {
      return regfx::detail::hlgInvOetf(v) * hlg_peak_nits / SDR_WHITE_NITS;
    }
    case Transfer::VLog:
      return v < 0.181 ? (v - 0.125) / 5.6 : std::pow(10.0, (v - VLOG_D) / VLOG_C) - VLOG_B;
    case Transfer::SLog1:
      return std::pow(10.0, (v - SLOG_C) / SLOG_A) - SLOG_B;
    case Transfer::SLog2:
      return (std::pow(10.0, (v - SLOG_C) / SLOG_A) - SLOG_B) * 219.0 / 155.0;
    default:
      return std::pow(std::max(v, 0.0), gammaOf(t));
  }
}

auto oetf(Transfer t, double l, double hlg_peak_nits) -> double {
  switch (t) {
    case Transfer::Linear: return l;
    case Transfer::SRGB:
      return l <= 0.0031308 ? l * 12.92 : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055;
    case Transfer::ProPhoto:
      return l < 1.0 / 512.0 ? l * 16.0 : std::pow(l, 1.0 / 1.8);
    case Transfer::ST428:
      return std::pow(std::max(l, 0.0) * 48.0 / 52.37, 1.0 / 2.6);
    case Transfer::PQ:
      return pqEncode(l * SDR_WHITE_NITS);
    case Transfer::HLG: {
      return regfx::detail::hlgOetf(l * SDR_WHITE_NITS / hlg_peak_nits);
    }
    case Transfer::VLog:
      return l < 0.01 ? 5.6 * l + 0.125 : VLOG_C * std::log10(l + VLOG_B) + VLOG_D;
    case Transfer::SLog1:
      return SLOG_A * std::log10(l + SLOG_B) + SLOG_C;
    case Transfer::SLog2:
      return SLOG_A * std::log10(l * 155.0 / 219.0 + SLOG_B) + SLOG_C;
    default:
      return std::pow(std::max(l, 0.0), 1.0 / gammaOf(t));
  }
}

auto sigmoidize(double x, double center, double slope) -> double {
  const double offset = 1.0 / (1.0 + std::exp(slope * center));
  const double scale = 1.0 / (1.0 + std::exp(slope * (center - 1.0))) - offset;
  const double v = std::clamp(x, 0.0, 1.0) * scale + offset;
  return center - std::log(1.0 / v - 1.0) / slope;
}

auto unsigmoidize(double x, double center, double slope) -> double {
  const double offset = 1.0 / (1.0 + std::exp(slope * center));
  const double scale = 1.0 / (1.0 + std::exp(slope * (center - 1.0))) - offset;
  return (1.0 / (1.0 + std::exp(slope * (center - x))) - offset) / scale;
}

void chromaOffset(ChromaLocation loc, uint8_t shift_x, uint8_t shift_y, float& off_x, float& off_y) {
  if (loc == ChromaLocation::Unknown) {
    loc = ChromaLocation::Left;
  }
  auto base = [](uint8_t shift) -> float {
    const float f = static_cast<float>(1u << shift);
    return (f - 1.0f) / (2.0f * f);
  };
  off_x = 0.0f;
  off_y = 0.0f;
  switch (loc) {
    case ChromaLocation::Left: off_x = base(shift_x); break;
    case ChromaLocation::TopLeft:
      off_x = base(shift_x);
      off_y = base(shift_y);
      break;
    case ChromaLocation::BottomLeft:
      off_x = base(shift_x);
      off_y = -base(shift_y);
      break;
    case ChromaLocation::Top: off_y = base(shift_y); break;
    case ChromaLocation::Bottom: off_y = -base(shift_y); break;
    default: break;
  }
}

} // namespace regfx::video::detail
