// CPU math of regfx::video: color matrices, transfer functions, chroma siting, filter
// kernels and lookup tables.

#include <cmath>
#include <cstdio>
#include <initializer_list>

#include "video/color_math.hpp"
#include "video/filter_kernels.hpp"

#include "support/check.hpp"

using namespace regfx::video;
using namespace regfx::video::detail;

static void applyAffine(const Affine3& a, double y, double cb, double cr, double out[3]) {
  const double in[3] = {y, cb, cr};
  a.mat.apply(in, out);
  for (int i = 0; i < 3; i++) {
    out[i] += a.t[i];
  }
}

static void testMatrices() {
  const Mat3 m = rgbToXyz(rawPrimaries(Primaries::BT709));
  // IEC 61966-2-1
  CHECK_NEAR(m.m[0][0], 0.4124, 1e-3);
  CHECK_NEAR(m.m[0][1], 0.3576, 1e-3);
  CHECK_NEAR(m.m[0][2], 0.1805, 1e-3);
  CHECK_NEAR(m.m[1][0], 0.2126, 1e-3);
  CHECK_NEAR(m.m[1][1], 0.7152, 1e-3);
  CHECK_NEAR(m.m[1][2], 0.0722, 1e-3);

  const Mat3 prod = m * m.inverse();
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      CHECK_NEAR(prod.m[i][j], i == j ? 1.0 : 0.0, 1e-9);
    }
  }

  const auto lum = luminanceCoeffs(rawPrimaries(Primaries::BT2020));
  CHECK_NEAR(lum[0], 0.2627, 1e-3);
  CHECK_NEAR(lum[1], 0.6780, 1e-3);
  CHECK_NEAR(lum[2], 0.0593, 1e-3);

  // ITU-R BT.2087
  const Mat3 c = primariesConversion(rawPrimaries(Primaries::BT709), rawPrimaries(Primaries::BT2020));
  CHECK_NEAR(c.m[0][0], 0.6274, 1e-3);
  CHECK_NEAR(c.m[0][1], 0.3293, 1e-3);
  CHECK_NEAR(c.m[0][2], 0.0433, 1e-3);
  CHECK_NEAR(c.m[1][0], 0.0691, 1e-3);
  CHECK_NEAR(c.m[1][1], 0.9195, 1e-3);
  CHECK_NEAR(c.m[2][2], 0.8956, 1e-3);

  for (Primaries p : {Primaries::DCI_P3, Primaries::ProPhoto, Primaries::BT470M, Primaries::ACES_AP0, Primaries::CIE1931}) {
    const Mat3 conv = primariesConversion(rawPrimaries(p), rawPrimaries(Primaries::BT709));
    const double one[3] = {1, 1, 1};
    double out[3];
    conv.apply(one, out);
    for (double v : out) {
      CHECK_NEAR(v, 1.0, 2e-3);
    }
  }

  const Mat3 same = bradford({0.3127f, 0.3290f}, {0.3127f, 0.3290f});
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      CHECK_NEAR(same.m[i][j], i == j ? 1.0 : 0.0, 1e-9);
    }
  }

  CHECK(gamutContains(rawPrimaries(Primaries::BT2020), rawPrimaries(Primaries::BT709)));
  CHECK(gamutContains(rawPrimaries(Primaries::DisplayP3), rawPrimaries(Primaries::BT709)));
  CHECK(!gamutContains(rawPrimaries(Primaries::BT709), rawPrimaries(Primaries::BT2020)));
  CHECK(gamutContains(rawPrimaries(Primaries::BT709), rawPrimaries(Primaries::BT709)));
}

static void testDecodeMatrix() {
  double out[3];
  const Affine3 lim8 = decodeMatrix(Matrix::BT709, Range::Limited, 8);
  applyAffine(lim8, 235, 128, 128, out);
  for (double v : out) {
    CHECK_NEAR(v, 1.0, 1e-9);
  }
  applyAffine(lim8, 16, 128, 128, out);
  for (double v : out) {
    CHECK_NEAR(v, 0.0, 1e-9);
  }

  // Pure red, BT.709 limited range
  const double kr = 0.2126, kb = 0.0722;
  const double y = 16 + 219 * kr;
  const double cb = 128 + 224 * (-kr / (2 * (1 - kb)));
  const double cr = 128 + 224 * 0.5;
  applyAffine(lim8, y, cb, cr, out);
  CHECK_NEAR(out[0], 1.0, 1e-9);
  CHECK_NEAR(out[1], 0.0, 1e-9);
  CHECK_NEAR(out[2], 0.0, 1e-9);

  const Affine3 lim10 = decodeMatrix(Matrix::BT2020_NCL, Range::Limited, 10);
  applyAffine(lim10, 940, 512, 512, out);
  for (double v : out) {
    CHECK_NEAR(v, 1.0, 1e-9);
  }
  applyAffine(lim10, 64, 512, 512, out);
  for (double v : out) {
    CHECK_NEAR(v, 0.0, 1e-9);
  }

  const Affine3 full = decodeMatrix(Matrix::BT601, Range::Full, 8);
  applyAffine(full, 255, 128, 128, out);
  for (double v : out) {
    CHECK_NEAR(v, 1.0, 1e-9);
  }

  const Affine3 rgb = decodeMatrix(Matrix::RGB, Range::Full, 8);
  applyAffine(rgb, 255, 0, 51, out);
  CHECK_NEAR(out[0], 1.0, 1e-9);
  CHECK_NEAR(out[1], 0.0, 1e-9);
  CHECK_NEAR(out[2], 0.2, 1e-9);

  const Affine3 ycgco = decodeMatrix(Matrix::YCgCo, Range::Full, 16);
  const double maxv = 65535.0, half = 32768.0;
  const double R = 0.8, G = 0.4, B = 0.2;
  applyAffine(ycgco, (R / 4 + G / 2 + B / 4) * maxv, (-R / 4 + G / 2 - B / 4) * maxv + half, ((R - B) / 2) * maxv + half, out);
  CHECK_NEAR(out[0], R, 1e-6);
  CHECK_NEAR(out[1], G, 1e-6);
  CHECK_NEAR(out[2], B, 1e-6);

  const Mat3 itp = lmsToIctcp(false);
  const double w[3] = {0.5, 0.5, 0.5};
  double r[3];
  itp.apply(w, r);
  CHECK_NEAR(r[0], 0.5, 1e-9);
  CHECK_NEAR(r[1], 0.0, 1e-3);
  CHECK_NEAR(r[2], 0.0, 1e-3);
  // Inverse hard-coded in video_output.frag.hlsl
  const Mat3 inv = itp.inverse();
  CHECK_NEAR(inv.m[0][1], 0.00860904, 1e-6);
  CHECK_NEAR(inv.m[0][2], 0.11102963, 1e-6);
  CHECK_NEAR(inv.m[2][1], 0.56003134, 1e-6);
  CHECK_NEAR(inv.m[2][2], -0.32062717, 1e-6);
}

static void testTransfers() {
  CHECK_NEAR(pqEncode(10000.0), 1.0, 1e-9);
  CHECK_NEAR(pqEncode(0.0), 0.0, 1e-6);
  CHECK_NEAR(pqEncode(100.0), 0.5081, 1e-3);
  CHECK_NEAR(pqEncode(1000.0), 0.7518, 1e-3);
  for (double nits : {0.01, 0.1, 1.0, 50.0, 203.0, 600.0, 4000.0}) {
    CHECK_NEAR(pqDecode(pqEncode(nits)) / nits, 1.0, 1e-6);
  }

  CHECK_NEAR(hlgSystemGamma(1000.0), 1.2, 1e-9);
  CHECK_NEAR(oetf(Transfer::HLG, 1000.0 / SDR_WHITE_NITS, 1000.0), 1.0, 1e-6);
  CHECK_NEAR(oetf(Transfer::SRGB, 1.0), 1.0, 1e-6);
  CHECK_NEAR(eotf(Transfer::SRGB, 0.5), 0.214041, 1e-5);
  CHECK_NEAR(eotf(Transfer::PQ, pqEncode(203.0)), 1.0, 1e-6);

  const Transfer all[] = {Transfer::BT1886, Transfer::SRGB, Transfer::Linear, Transfer::Gamma18, Transfer::Gamma20,
                          Transfer::Gamma22, Transfer::Gamma24, Transfer::Gamma26, Transfer::Gamma28, Transfer::ProPhoto,
                          Transfer::ST428, Transfer::PQ, Transfer::HLG, Transfer::VLog, Transfer::SLog1, Transfer::SLog2};
  for (Transfer t : all) {
    for (double v = 0.05; v <= 1.0; v += 0.05) {
      const double l = eotf(t, v);
      CHECK_NEAR(oetf(t, l), v, 1e-5);
    }
    CHECK_NEAR(eotf(t, oetf(t, nominalPeak(t))), nominalPeak(t), 1e-3 * nominalPeak(t));
  }
  CHECK(isHdr(Transfer::PQ));
  CHECK(isHdr(Transfer::HLG));
  CHECK(!isHdr(Transfer::SRGB));
  CHECK(!isHdr(Transfer::BT1886));

  for (double x = 0.0; x <= 1.0; x += 0.1) {
    CHECK_NEAR(unsigmoidize(sigmoidize(x, 0.75, 6.5), 0.75, 6.5), x, 1e-9);
  }
  CHECK_NEAR(sigmoidize(0.0, 0.75, 6.5), 0.0, 1e-9);
  CHECK_NEAR(sigmoidize(1.0, 0.75, 6.5), 1.0, 1e-9);
}

static void testHalf() {
  CHECK(floatToHalf(1.0f) == 0x3C00);
  CHECK(floatToHalf(0.5f) == 0x3800);
  CHECK(floatToHalf(-2.0f) == 0xC000);
  CHECK(floatToHalf(65504.0f) == 0x7BFF);
  CHECK(floatToHalf(1e6f) == 0x7C00);
  CHECK(floatToHalf(0.0f) == 0x0000);
  CHECK(floatToHalf(1e-10f) == 0x0000);
  CHECK(floatToHalf(5.9604645e-8f) == 0x0001); // smallest subnormal
  CHECK(floatToHalf(0.333333343f) == 0x3555);
}

static void testChroma() {
  float x, y;
  chromaOffset(ChromaLocation::Left, 1, 1, x, y);
  CHECK_NEAR(x, 0.25, 1e-9);
  CHECK_NEAR(y, 0.0, 1e-9);
  chromaOffset(ChromaLocation::TopLeft, 1, 1, x, y);
  CHECK_NEAR(x, 0.25, 1e-9);
  CHECK_NEAR(y, 0.25, 1e-9);
  chromaOffset(ChromaLocation::Center, 1, 1, x, y);
  CHECK_NEAR(x, 0.0, 1e-9);
  chromaOffset(ChromaLocation::Unknown, 2, 0, x, y); // 4:1:1 left
  CHECK_NEAR(x, 0.375, 1e-9);
  CHECK_NEAR(y, 0.0, 1e-9);
}

static void testKernels() {
  CHECK_NEAR(besselJ1(1.0), 0.4400505857, 1e-7);
  CHECK_NEAR(besselJ1(10.0), 0.0434727462, 1e-7);
  CHECK_NEAR(besselI0(1.0), 1.2660658778, 1e-9);

  FilterFunction jinc;
  jinc.kernel = FilterKernel::Jinc;
  CHECK_NEAR(evalKernel(jinc, 0.0), 1.0, 1e-12);
  CHECK_NEAR(evalKernel(jinc, kernelRadius(jinc)), 0.0, 1e-6);

  const FilterConfig mitchell = filters::mitchell();
  CHECK_NEAR(evalFilter(mitchell, 0.0), 8.0 / 9.0, 1e-7); // params stored as float
  CHECK_NEAR(evalFilter(mitchell, 2.0), 0.0, 1e-9);

  const FilterConfig catrom = filters::catmullRom();
  CHECK_NEAR(evalFilter(catrom, 0.0), 1.0, 1e-9);
  CHECK_NEAR(evalFilter(catrom, 1.0), 0.0, 1e-9);

  const FilterConfig lanczos = filters::lanczos(3.0f);
  CHECK_NEAR(filterRadius(lanczos), 3.0, 1e-9);
  CHECK_NEAR(evalFilter(lanczos, 1.0), 0.0, 1e-9);
  CHECK(evalFilter(lanczos, 1.5) < 0.0);

  for (FilterKernel k : {FilterKernel::Spline16, FilterKernel::Spline36, FilterKernel::Spline64}) {
    FilterFunction f;
    f.kernel = k;
    CHECK_NEAR(evalKernel(f, 0.0), 1.0, 1e-9);
    CHECK_NEAR(evalKernel(f, 1.0), 0.0, 1e-9);
  }

  CHECK(filters::nearest().isNearest());
  CHECK(!filters::bilinear().isNearest());

  FilterConfig clamped = filters::lanczos(3.0f);
  clamped.clamp = 1.0f;
  CHECK_NEAR(evalFilter(clamped, 1.5), 0.0, 1e-12);
}

static void testLuts() {
  for (FilterConfig cfg : {filters::catmullRom(), filters::lanczos(3.0f), filters::spline36(), filters::bilinear()}) {
    const OrthoLut lut = buildOrthoLut(cfg, 0.5);
    const int padded = (lut.taps + 3) & ~3;
    CHECK(lut.taps % 2 == 0);
    for (int r = 0; r < lut.rows; r++) {
      double sum = 0.0;
      for (int i = 0; i < lut.taps; i++) {
        sum += lut.weights[r * padded + i];
      }
      CHECK_NEAR(sum, 1.0, 1e-5);
    }
    for (int i = 0; i < lut.taps; i++) {
      CHECK_NEAR(lut.weights[i], i == lut.taps / 2 - 1 ? 1.0 : 0.0, 1e-6);
    }
    const int last = lut.rows - 1;
    for (int r = 0; r < lut.rows; r++) {
      for (int i = 0; i < lut.taps; i++) {
        CHECK_NEAR(lut.weights[r * padded + i], lut.weights[(last - r) * padded + (lut.taps - 1 - i)], 1e-6);
      }
    }
    for (int i = 0; i < lut.taps; i++) {
      CHECK_NEAR(lut.weights[last * padded + i], i == lut.taps / 2 ? 1.0 : 0.0, 1e-6);
    }
  }

  const OrthoLut down = buildOrthoLut(filters::lanczos(3.0f), 2.0);
  CHECK(down.taps == 12);
  CHECK_NEAR(down.stretch, 2.0, 1e-12);

  const OrthoLut huge = buildOrthoLut(filters::lanczos(3.0f), 100.0);
  CHECK(huge.taps == ORTHO_MAX_TAPS);

  const OrthoLut nearest = buildOrthoLut(filters::nearest(), 1.0);
  CHECK(nearest.taps == 2);
  CHECK_NEAR(nearest.weights[0], 1.0, 1e-9);
  CHECK_NEAR(nearest.weights[(nearest.rows - 1) * 4 + 1], 1.0, 1e-9);

  const PolarLut polar = buildPolarLut(filters::ewaLanczosSharp());
  CHECK_NEAR(polar.values.front(), 1.0, 1e-9);
  CHECK_NEAR(polar.values.back(), 0.0, 1e-4);
  CHECK_NEAR(polar.radius, 3.2383154841662362 * 0.98125058372237073562493, 1e-6);

  double sx, sy;
  polarStretch(filters::ewaLanczos(), 100.0, 0.5, sx, sy);
  CHECK(std::ceil(filterRadius(filters::ewaLanczos()) * sx) <= POLAR_MAX_RADIUS_PX);
  CHECK_NEAR(sy, 1.0, 1e-12);
}

int main() {
  testMatrices();
  testDecodeMatrix();
  testTransfers();
  testHalf();
  testChroma();
  testKernels();
  testLuts();
  return regfx_test::finish();
}
