#include "color_math.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace regfx::detail {

// ---------------------------------------------------------------------------------------------
// Mat3
// ---------------------------------------------------------------------------------------------

auto Mat3::diag(double a, double b, double c) -> Mat3 {
  Mat3 r;
  r.m[0][0] = a;
  r.m[1][1] = b;
  r.m[2][2] = c;
  return r;
}

auto Mat3::operator*(const Mat3& o) const -> Mat3 {
  Mat3 r;
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      r.m[i][j] = m[i][0] * o.m[0][j] + m[i][1] * o.m[1][j] + m[i][2] * o.m[2][j];
    }
  }
  return r;
}

auto Mat3::apply(const double v[3], double out[3]) const -> void {
  double tmp[3];
  for (int i = 0; i < 3; i++) {
    tmp[i] = m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2];
  }
  out[0] = tmp[0];
  out[1] = tmp[1];
  out[2] = tmp[2];
}

auto Mat3::determinant() const -> double {
  return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
         m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
         m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

auto Mat3::inverse() const -> Mat3 {
  const double det = determinant();
  Mat3 r;
  if (std::abs(det) < 1e-300) return r;
  const double inv = 1.0 / det;
  r.m[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) * inv;
  r.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * inv;
  r.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * inv;
  r.m[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) * inv;
  r.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * inv;
  r.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * inv;
  r.m[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) * inv;
  r.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * inv;
  r.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * inv;
  return r;
}

// ---------------------------------------------------------------------------------------------
// Primaries and white points
// ---------------------------------------------------------------------------------------------

auto xyToXyz(Xy c) -> std::array<double, 3> {
  return {c.x / c.y, 1.0, (1.0 - c.x - c.y) / c.y};
}

auto rgbToXyz(Xy red, Xy green, Xy blue, Xy white) -> Mat3 {
  const Xy cs[3] = {red, green, blue};
  Mat3 prim;
  for (int c = 0; c < 3; c++) {
    if (cs[c].y == 0.0) return Mat3::identity(); // CIE XYZ primaries have zero luminance
    prim.m[0][c] = cs[c].x / cs[c].y;
    prim.m[1][c] = 1.0;
    prim.m[2][c] = (1.0 - cs[c].x - cs[c].y) / cs[c].y;
  }
  const std::array<double, 3> w = xyToXyz(white);
  double s[3];
  prim.inverse().apply(w.data(), s);
  Mat3 r = prim;
  for (int i = 0; i < 3; i++) {
    for (int c = 0; c < 3; c++) {
      r.m[i][c] *= s[c];
    }
  }
  return r;
}

auto bradford(Xy src_white, Xy dst_white) -> Mat3 {
  Mat3 mb;
  const double b[3][3] = {
      {0.8951, 0.2664, -0.1614},
      {-0.7502, 1.7135, 0.0367},
      {0.0389, -0.0685, 1.0296},
  };
  std::memcpy(mb.m, b, sizeof(b));
  const std::array<double, 3> ws = xyToXyz(src_white);
  const std::array<double, 3> wd = xyToXyz(dst_white);
  double ls[3], ld[3];
  mb.apply(ws.data(), ls);
  mb.apply(wd.data(), ld);
  return mb.inverse() * Mat3::diag(ld[0] / ls[0], ld[1] / ls[1], ld[2] / ls[2]) * mb;
}

auto luminanceCoeffs(Xy red, Xy green, Xy blue, Xy white) -> std::array<double, 3> {
  const Mat3 m = rgbToXyz(red, green, blue, white);
  return {m.m[1][0], m.m[1][1], m.m[1][2]};
}

// ---------------------------------------------------------------------------------------------
// Transfer functions
// ---------------------------------------------------------------------------------------------

namespace {

constexpr double PQ_M1 = 2610.0 / 16384.0;
constexpr double PQ_M2 = 2523.0 / 4096.0 * 128.0;
constexpr double PQ_C1 = 3424.0 / 4096.0;
constexpr double PQ_C2 = 2413.0 / 4096.0 * 32.0;
constexpr double PQ_C3 = 2392.0 / 4096.0 * 32.0;

constexpr double HLG_A = 0.17883277;
constexpr double HLG_B = 0.28466892;
constexpr double HLG_C = 0.55991073;

} // namespace

auto pqEncode(double nits) -> double {
  const double y = std::clamp(nits / PQ_MAX_NITS, 0.0, 1.0);
  const double ym = std::pow(y, PQ_M1);
  return std::pow((PQ_C1 + PQ_C2 * ym) / (1.0 + PQ_C3 * ym), PQ_M2);
}

auto pqDecode(double pq) -> double {
  const double p = std::pow(std::clamp(pq, 0.0, 1.0), 1.0 / PQ_M2);
  const double num = std::max(p - PQ_C1, 0.0);
  const double den = PQ_C2 - PQ_C3 * p;
  return std::pow(num / den, 1.0 / PQ_M1) * PQ_MAX_NITS;
}

auto hlgInvOetf(double signal) -> double {
  const double e = std::max(signal, 0.0);
  return e <= 0.5 ? e * e / 3.0 : (std::exp((e - HLG_C) / HLG_A) + HLG_B) / 12.0;
}

auto hlgOetf(double scene_light) -> double {
  const double l = std::max(scene_light, 0.0);
  return l <= 1.0 / 12.0 ? std::sqrt(3.0 * l) : HLG_A * std::log(12.0 * l - HLG_B) + HLG_C;
}

auto hlgSystemGamma(double peak_nits) -> double {
  return 1.2 + 0.42 * std::log10(peak_nits / 1000.0);
}

auto hlgReferenceWhite() -> double {
  static const double white = hlgInvOetf(0.75);
  return white;
}

// ---------------------------------------------------------------------------------------------
// Half floats
// ---------------------------------------------------------------------------------------------

auto floatToHalf(float f) -> uint16_t {
  uint32_t x;
  std::memcpy(&x, &f, sizeof(x));
  const uint32_t sign = (x >> 16) & 0x8000u;
  const uint32_t mant = x & 0x007FFFFFu;
  const int32_t exp = static_cast<int32_t>((x >> 23) & 0xFFu);

  if (exp == 0xFF) {
    return static_cast<uint16_t>(sign | 0x7C00u | (mant ? 0x200u : 0u));
  }
  const int32_t e = exp - 127 + 15;
  if (e >= 0x1F) return static_cast<uint16_t>(sign | 0x7C00u);
  if (e <= 0) {
    if (e < -10) return static_cast<uint16_t>(sign);
    const uint32_t m = mant | 0x00800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - e);
    uint32_t h = m >> shift;
    const uint32_t rem = m & ((1u << shift) - 1u);
    const uint32_t half = 1u << (shift - 1u);
    if (rem > half || (rem == half && (h & 1u))) {
      h++;
    }
    return static_cast<uint16_t>(sign | h);
  }
  uint32_t h = (static_cast<uint32_t>(e) << 10) | (mant >> 13);
  const uint32_t rem = mant & 0x1FFFu;
  if (rem > 0x1000u || (rem == 0x1000u && (h & 1u))) {
    h++; // Round to nearest even
  }
  return static_cast<uint16_t>(sign | h);
}

auto halfToFloat(uint16_t h) -> float {
  const uint32_t sign = (h & 0x8000u) << 16;
  uint32_t exp = (h >> 10) & 0x1Fu;
  uint32_t mant = h & 0x3FFu;
  uint32_t x;
  if (exp == 0) {
    if (mant == 0) {
      x = sign;
    } else {
      // Subnormal half: normalize into a float exponent.
      exp = 127 - 15 + 1;
      while ((mant & 0x400u) == 0) {
        mant <<= 1;
        exp--;
      }
      mant &= 0x3FFu;
      x = sign | (exp << 23) | (mant << 13);
    }
  } else if (exp == 0x1F) {
    x = sign | 0x7F800000u | (mant << 13);
  } else {
    x = sign | ((exp + 127 - 15) << 23) | (mant << 13);
  }
  float f;
  std::memcpy(&f, &x, sizeof(f));
  return f;
}

} // namespace regfx::detail
