#include "filter_kernels.hpp"

#include <algorithm>
#include <cmath>

namespace regfx::video::detail {

namespace {

constexpr double PI = 3.14159265358979323846;
constexpr double JINC_RADIUS = 1.2196698912665045;   // First zero of jinc
constexpr double SPHINX_RADIUS = 1.4302966531242027; // First zero of sphinx
constexpr double EWA_LANCZOS_RADIUS = 3.2383154841662362;
constexpr double EWA_LANCZOS4_RADIUS = 4.2410628637960699;

auto paramOr(float v, double def) -> double {
  return v != 0.0f ? static_cast<double>(v) : def;
}

auto make(FilterKernel kernel, float p0 = 0.0f, float p1 = 0.0f) -> FilterFunction {
  FilterFunction f;
  f.kernel = kernel;
  f.params[0] = p0;
  f.params[1] = p1;
  return f;
}

auto ortho(FilterFunction kernel, float radius = 0.0f) -> FilterConfig {
  FilterConfig c;
  c.kernel = kernel;
  c.radius = radius;
  return c;
}

auto windowed(FilterFunction kernel, FilterFunction window, float radius, bool polar, float blur = 1.0f) -> FilterConfig {
  FilterConfig c;
  c.kernel = kernel;
  c.window = window;
  c.radius = radius;
  c.polar = polar;
  c.blur = blur;
  return c;
}

auto kernelSupport(const FilterConfig& cfg) -> double {
  return cfg.radius > 0.0f ? static_cast<double>(cfg.radius) : kernelRadius(cfg.kernel);
}

auto evalKernelImpl(const FilterFunction& f, double x, double support) -> double {
  x = std::abs(x);
  switch (f.kernel) {
    case FilterKernel::Box: return 1.0;
    case FilterKernel::Triangle: return std::max(0.0, 1.0 - x / support);
    case FilterKernel::Cosine: return std::cos(x);
    case FilterKernel::Hann: return 0.5 + 0.5 * std::cos(PI * x);
    case FilterKernel::Hamming: return 0.54 + 0.46 * std::cos(PI * x);
    case FilterKernel::Welch: return 1.0 - x * x;
    case FilterKernel::Kaiser: {
      const double beta = paramOr(f.params[0], 6.33);
      const double i = std::sqrt(std::max(0.0, 1.0 - x * x));
      return besselI0(beta * i) / besselI0(beta);
    }
    case FilterKernel::Blackman: {
      const double a = paramOr(f.params[0], 0.16);
      const double a0 = (1.0 - a) / 2.0, a1 = 0.5, a2 = a / 2.0;
      const double pix = PI * x;
      return a0 + a1 * std::cos(pix) + a2 * std::cos(2.0 * pix);
    }
    case FilterKernel::Bohman: {
      const double pix = PI * x;
      return (1.0 - x) * std::cos(pix) + std::sin(pix) / PI;
    }
    case FilterKernel::Gaussian: {
      const double sigma = paramOr(f.params[0], 1.0);
      return std::exp(-2.0 * x * x / sigma);
    }
    case FilterKernel::Quadric:
      return x < 0.5 ? 0.75 - x * x : 0.5 * (x - 1.5) * (x - 1.5);
    case FilterKernel::Sinc: {
      if (x < 1e-8) return 1.0;
      const double pix = PI * x;
      return std::sin(pix) / pix;
    }
    case FilterKernel::Jinc: {
      if (x < 1e-8) return 1.0;
      const double pix = PI * x;
      return 2.0 * besselJ1(pix) / pix;
    }
    case FilterKernel::Sphinx: {
      if (x < 1e-8) return 1.0;
      const double pix = PI * x;
      return 3.0 * (std::sin(pix) - pix * std::cos(pix)) / (pix * pix * pix);
    }
    case FilterKernel::BCSpline: {
      const double b = f.params[0], c = f.params[1];
      if (x < 1.0) {
        return ((12.0 - 9.0 * b - 6.0 * c) * x * x * x + (-18.0 + 12.0 * b + 6.0 * c) * x * x + (6.0 - 2.0 * b)) / 6.0;
      }
      if (x < 2.0) {
        return ((-b - 6.0 * c) * x * x * x + (6.0 * b + 30.0 * c) * x * x + (-12.0 * b - 48.0 * c) * x + (8.0 * b + 24.0 * c)) / 6.0;
      }
      return 0.0;
    }
    case FilterKernel::Spline16: {
      if (x < 1.0) return ((x - 9.0 / 5.0) * x - 1.0 / 5.0) * x + 1.0;
      if (x < 2.0) {
        x -= 1.0;
        return ((-1.0 / 3.0 * x + 4.0 / 5.0) * x - 7.0 / 15.0) * x;
      }
      return 0.0;
    }
    case FilterKernel::Spline36: {
      if (x < 1.0) return ((13.0 / 11.0 * x - 453.0 / 209.0) * x - 3.0 / 209.0) * x + 1.0;
      if (x < 2.0) {
        x -= 1.0;
        return ((-6.0 / 11.0 * x + 270.0 / 209.0) * x - 156.0 / 209.0) * x;
      }
      if (x < 3.0) {
        x -= 2.0;
        return ((1.0 / 11.0 * x - 45.0 / 209.0) * x + 26.0 / 209.0) * x;
      }
      return 0.0;
    }
    case FilterKernel::Spline64: {
      if (x < 1.0) return ((49.0 / 41.0 * x - 6387.0 / 2911.0) * x - 3.0 / 2911.0) * x + 1.0;
      if (x < 2.0) {
        x -= 1.0;
        return ((-24.0 / 41.0 * x + 4032.0 / 2911.0) * x - 2328.0 / 2911.0) * x;
      }
      if (x < 3.0) {
        x -= 2.0;
        return ((6.0 / 41.0 * x - 1008.0 / 2911.0) * x + 582.0 / 2911.0) * x;
      }
      if (x < 4.0) {
        x -= 3.0;
        return ((-1.0 / 41.0 * x + 168.0 / 2911.0) * x - 97.0 / 2911.0) * x;
      }
      return 0.0;
    }
  }
  return 0.0;
}

} // namespace

auto besselJ1(double x) -> double {
  const double ax = std::abs(x);
  if (ax < 8.0) {
    const double y = x * x;
    const double n = x * (72362614232.0 + y * (-7895059235.0 + y * (242396853.1 + y * (-2972611.439 + y * (15704.48260 + y * (-30.16036606))))));
    const double d = 144725228442.0 + y * (2300535178.0 + y * (18583304.74 + y * (99447.43394 + y * (376.9991397 + y * 1.0))));
    return n / d;
  }
  const double z = 8.0 / ax;
  const double y = z * z;
  const double xx = ax - 2.356194491;
  const double p = 1.0 + y * (0.183105e-2 + y * (-0.3516396496e-4 + y * (0.2457520174e-5 + y * (-0.240337019e-6))));
  const double q = 0.04687499995 + y * (-0.2002690873e-3 + y * (0.8449199096e-5 + y * (-0.88228987e-6 + y * 0.105787412e-6)));
  const double ans = std::sqrt(0.636619772 / ax) * (std::cos(xx) * p - z * std::sin(xx) * q);
  return x < 0.0 ? -ans : ans;
}

auto besselI0(double x) -> double {
  double sum = 1.0, term = 1.0;
  const double hx = x * 0.5;
  for (int k = 1; k < 64; k++) {
    term *= (hx / k) * (hx / k);
    sum += term;
    if (term < sum * 1e-16) break;
  }
  return sum;
}

auto kernelRadius(const FilterFunction& f) -> double {
  switch (f.kernel) {
    case FilterKernel::Box:
    case FilterKernel::Triangle:
    case FilterKernel::Hann:
    case FilterKernel::Hamming:
    case FilterKernel::Welch:
    case FilterKernel::Kaiser:
    case FilterKernel::Blackman:
    case FilterKernel::Bohman:
    case FilterKernel::Sinc: return 1.0;
    case FilterKernel::Cosine: return PI / 2.0;
    case FilterKernel::Gaussian:
    case FilterKernel::BCSpline:
    case FilterKernel::Spline16: return 2.0;
    case FilterKernel::Quadric: return 1.5;
    case FilterKernel::Jinc: return JINC_RADIUS;
    case FilterKernel::Sphinx: return SPHINX_RADIUS;
    case FilterKernel::Spline36: return 3.0;
    case FilterKernel::Spline64: return 4.0;
  }
  return 1.0;
}

auto evalKernel(const FilterFunction& f, double x) -> double {
  return evalKernelImpl(f, x, kernelRadius(f));
}

auto filterRadius(const FilterConfig& cfg) -> double {
  return kernelSupport(cfg) * std::max(static_cast<double>(cfg.blur), 1e-3);
}

auto evalFilter(const FilterConfig& cfg, double x) -> double {
  x = std::abs(x);
  const double blur = std::max(static_cast<double>(cfg.blur), 1e-3);
  const double support = kernelSupport(cfg);
  if (x > support * blur) return 0.0;

  double k = x / blur;
  const double taper = std::clamp(static_cast<double>(cfg.taper), 0.0, 0.999);
  if (taper > 0.0) {
    const double t = taper * support;
    k = k <= t ? 0.0 : (k - t) * support / (support - t);
  }

  double w = evalKernelImpl(cfg.kernel, k, support);
  if (cfg.window) {
    const double wr = kernelRadius(*cfg.window);
    w *= evalKernelImpl(*cfg.window, k * wr / support, wr);
  }
  if (w < 0.0) {
    w *= 1.0 - std::clamp(static_cast<double>(cfg.clamp), 0.0, 1.0);
  }
  return w;
}

auto buildOrthoLut(const FilterConfig& cfg, double scale, int rows) -> OrthoLut {
  OrthoLut lut;
  const double radius = filterRadius(cfg);
  double stretch = std::max(1.0, scale);
  int taps = std::max(2, 2 * static_cast<int>(std::ceil(radius * stretch - 1e-6)));
  if (taps > ORTHO_MAX_TAPS) {
    taps = ORTHO_MAX_TAPS;
    stretch = (ORTHO_MAX_TAPS / 2) / radius;
  }
  const int padded = (taps + 3) & ~3;
  lut.taps = taps;
  lut.rows = rows;
  lut.stretch = stretch;
  lut.weights.assign(static_cast<size_t>(rows) * padded, 0.0f);

  std::vector<double> w(taps);
  for (int r = 0; r < rows; r++) {
    const double f = rows > 1 ? static_cast<double>(r) / (rows - 1) : 0.0;
    double sum = 0.0;
    for (int i = 0; i < taps; i++) {
      const double off = static_cast<double>(i - (taps / 2 - 1)) - f;
      w[i] = evalFilter(cfg, off / stretch);
      sum += w[i];
    }
    if (std::abs(sum) < 1e-9) { // Box exactly between taps
      std::fill(w.begin(), w.end(), 0.0);
      w[f < 0.5 ? taps / 2 - 1 : taps / 2] = 1.0;
      sum = 1.0;
    }
    for (int i = 0; i < taps; i++) {
      lut.weights[static_cast<size_t>(r) * padded + i] = static_cast<float>(w[i] / sum);
    }
  }
  return lut;
}

auto buildPolarLut(const FilterConfig& cfg, int size) -> PolarLut {
  PolarLut lut;
  lut.radius = filterRadius(cfg);
  lut.values.resize(size);
  for (int i = 0; i < size; i++) {
    const double x = static_cast<double>(i) / (size - 1) * lut.radius;
    lut.values[i] = static_cast<float>(evalFilter(cfg, x));
  }
  return lut;
}

void polarStretch(const FilterConfig& cfg, double scale_x, double scale_y, double& sx, double& sy) {
  const double radius = filterRadius(cfg);
  sx = std::max(1.0, scale_x);
  sy = std::max(1.0, scale_y);
  const double limit = static_cast<double>(POLAR_MAX_RADIUS_PX) / radius;
  sx = std::min(sx, limit);
  sy = std::min(sy, limit);
}

} // namespace regfx::video::detail

namespace regfx::video {

using detail::EWA_LANCZOS4_RADIUS;
using detail::EWA_LANCZOS_RADIUS;

auto FilterConfig::isNearest() const -> bool {
  return kernel.kernel == FilterKernel::Box && !polar && radius > 0.0f && radius * blur <= 0.5f;
}

namespace filters {

auto nearest() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::Box), 0.5f); }
auto bilinear() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::Triangle)); }
auto bicubic() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::BCSpline, 1.0f, 0.0f)); }
auto hermite() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::BCSpline, 0.0f, 0.0f)); }
auto catmullRom() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::BCSpline, 0.0f, 0.5f)); }
auto mitchell() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::BCSpline, 1.0f / 3.0f, 1.0f / 3.0f)); }
auto robidoux() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::BCSpline, 0.37821575509399867f, 0.31089212245300067f)); }
auto robidouxSharp() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::BCSpline, 0.2620145123990142f, 0.3689927438004929f)); }
auto spline16() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::Spline16)); }
auto spline36() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::Spline36)); }
auto spline64() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::Spline64)); }
auto gaussian() -> FilterConfig { return detail::ortho(detail::make(FilterKernel::Gaussian)); }

auto lanczos(float radius) -> FilterConfig {
  return detail::windowed(detail::make(FilterKernel::Sinc), detail::make(FilterKernel::Sinc), radius, false);
}

auto ewaLanczos() -> FilterConfig {
  return detail::windowed(detail::make(FilterKernel::Jinc), detail::make(FilterKernel::Jinc), static_cast<float>(EWA_LANCZOS_RADIUS), true);
}

auto ewaLanczosSharp() -> FilterConfig {
  return detail::windowed(detail::make(FilterKernel::Jinc), detail::make(FilterKernel::Jinc), static_cast<float>(EWA_LANCZOS_RADIUS), true, 0.98125058372237073562493f);
}

auto ewaLanczos4Sharpest() -> FilterConfig {
  auto c = detail::windowed(detail::make(FilterKernel::Jinc), detail::make(FilterKernel::Jinc), static_cast<float>(EWA_LANCZOS4_RADIUS), true, 0.88451209326050047745788f);
  c.antiring = 0.8f;
  return c;
}

auto ewaRobidoux() -> FilterConfig {
  auto c = robidoux();
  c.polar = true;
  return c;
}

auto ewaRobidouxSharp() -> FilterConfig {
  auto c = robidouxSharp();
  c.polar = true;
  return c;
}

auto ewaHann() -> FilterConfig {
  return detail::windowed(detail::make(FilterKernel::Jinc), detail::make(FilterKernel::Hann), 3.0f, true);
}

auto haasnSoft() -> FilterConfig {
  return detail::windowed(detail::make(FilterKernel::Jinc), detail::make(FilterKernel::Hann), static_cast<float>(EWA_LANCZOS_RADIUS), true, 1.11f);
}

} // namespace filters

} // namespace regfx::video
