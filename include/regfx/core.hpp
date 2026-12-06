#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>

#if defined(REGFX_DYNAMIC_IMPORT)
#if defined(_WIN32) || defined(__CYGWIN__)
#if defined(REGFX_DYNAMIC)
#define REGFX_API __declspec(dllexport)
#else
#define REGFX_API __declspec(dllimport)
#endif
#else
#define REGFX_API __attribute__((visibility("default")))
#endif
#else
#define REGFX_API
#endif

namespace regfx {

class ContextPrivate;
class Context;

constexpr float RG_PI = 3.14159265358979323846f;
constexpr float RG_TWO_PI = 6.28318530717958647693f;
constexpr float RG_HALF_PI = 1.57079632679489661923f;

REGFX_API auto regfx_tan(float x) -> float;
REGFX_API auto regfx_cos(float x) -> float;
REGFX_API auto regfx_sin(float x) -> float;

struct REGFX_API Color {
  float r = 0.0;
  float g = 0.0;
  float b = 0.0;
  float a = 1.0;

  constexpr auto alpha(float new_a) const -> Color {
    return {r, g, b, new_a};
  }
};

constexpr auto operator==(const Color& lhs, const Color& rhs) -> bool {
  return lhs.r == rhs.r && lhs.g == rhs.g && lhs.b == rhs.b && lhs.a == rhs.a;
}

constexpr auto ColorF(float r, float g, float b, float a = 1.0) -> Color {
  return Color {r, g, b, a};
}

constexpr Color RG_TRANSPARENT = ColorF(0.f, 0.f, 0.f, 0.f);
constexpr Color RG_BLACK = ColorF(0.f, 0.f, 0.f);
constexpr Color RG_RED = ColorF(1.f, 0.f, 0.f);
constexpr Color RG_GREEN = ColorF(0.f, 1.f, 0.f);
constexpr Color RG_BLUE = ColorF(0.f, 0.f, 1.f);
constexpr Color RG_WHITE = ColorF(1.f, 1.f, 1.f);

constexpr auto Color8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) -> Color {
  return Color {
      r / 255.0f,
      g / 255.0f,
      b / 255.0f,
      a / 255.0f,
  };
}

constexpr auto Color8(uint32_t rgba) -> Color {
  return Color8((rgba >> 24) & 0xFF, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF, (rgba >> 0) & 0xFF);
}

constexpr auto Color16(uint16_t r, uint16_t g, uint16_t b, uint16_t a = UINT16_MAX) -> Color {
  return Color {
      r / 65535.0f,
      g / 65535.0f,
      b / 65535.0f,
      a / 65535.0f,
  };
}

constexpr auto Color16(uint64_t rgba) -> Color {
  return Color16((rgba >> 48) & 0xFFFF, (rgba >> 32) & 0xFFFF, (rgba >> 16) & 0xFFFF, (rgba >> 0) & 0xFFFF);
}

template<size_t N>
consteval auto ColorHex(const char (&s)[N]) -> Color {
  constexpr auto HEX_TO_BYTE = [](char c) -> uint8_t {
    if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
    return 0; // Invalid hex digit
  };

  auto read_byte = [&](size_t i) -> uint8_t {
    return static_cast<uint8_t>((HEX_TO_BYTE(s[i]) << 4) | HEX_TO_BYTE(s[i + 1]));
  };

  size_t offset = (s[0] == '#') ? 1 : 0;
  size_t len = N - 1 - offset;

  assert((len == 6 || len == 8) && "Invalid hex string length");

  uint8_t r = read_byte(offset + 0);
  uint8_t g = read_byte(offset + 2);
  uint8_t b = read_byte(offset + 4);
  uint8_t a = (len == 8) ? read_byte(offset + 6) : 255;

  return Color8(r, g, b, a);
}

static_assert(ColorHex("#224488FF") == Color8(0x224488FF));

struct REGFX_API Rounding {
  float tl = 0;
  float tr = 0;
  float bl = 0;
  float br = 0;

  constexpr Rounding() = default;

  constexpr Rounding(float all)
      : tl(all), tr(all), bl(all), br(all) {}

  constexpr Rounding(float tl, float tr, float bl, float br)
      : tl(tl), tr(tr), bl(bl), br(br) {}
};

struct REGFX_API Size {
  uint32_t width = 0;
  uint32_t height = 0;
};

struct REGFX_API Point {
  float x = 0;
  float y = 0;

  constexpr Point() = default;

  constexpr Point(float xy)
      : x(xy), y(xy) {}

  constexpr Point(float x, float y)
      : x(x), y(y) {}

  auto operator+=(const Point& other) -> Point& {
    x += other.x;
    y += other.y;
    return *this;
  }

  auto operator-=(const Point& other) -> Point& {
    x -= other.x;
    y -= other.y;
    return *this;
  }

  constexpr auto operator-() const -> Point {
    return {-x, -y};
  }

  constexpr auto operator+(const Point& other) const -> Point {
    return {x + other.x, y + other.y};
  }

  constexpr auto operator-(const Point& other) const -> Point {
    return {x - other.x, y - other.y};
  }

  constexpr auto operator*(const Point& other) const -> Point {
    return {x * other.x, y * other.y};
  }

  constexpr auto operator*(float scalar) const -> Point {
    return {x * scalar, y * scalar};
  }

  constexpr auto operator/(float scalar) const -> Point {
    return {x / scalar, y / scalar};
  }
};

/**
 * 2D Affine Transformation Matrix (3x2) without perspective:
 * [ a  c  tx ]
 * [ b  d  ty ]
 * [ 0  0  1  ]
 */
struct REGFX_API Matrix2D {
  float a = 1;
  float b = 0;
  float c = 0;
  float d = 1;
  float tx = 0;
  float ty = 0;

  constexpr Matrix2D()
      : a(1), b(0), c(0), d(1), tx(0), ty(0) {}

  constexpr Matrix2D(float _a, float _b, float _c, float _d, float _tx, float _ty)
      : a(_a), b(_b), c(_c), d(_d), tx(_tx), ty(_ty) {}

  Matrix2D(const Point& translate, const Point& scale, const Point& skew) {
    const float kx = regfx_tan(skew.x);
    const float ky = regfx_tan(skew.y);
    a = scale.x;
    b = ky * scale.x;
    c = kx * scale.y;
    d = scale.y;
    tx = translate.x;
    ty = translate.y;
  }

  void setIdentity() {
    a = 1;
    b = 0;
    c = 0;
    d = 1;
    tx = 0;
    ty = 0;
  }

  void translate(float dx, float dy) {
    tx += dx * a + dy * c;
    ty += dx * b + dy * d;
  }

  void scale(float sx, float sy) {
    a *= sx;
    b *= sx;
    c *= sy;
    d *= sy;
  }

  void skew(float skewX, float skewY) {
    float tan_x = regfx_tan(skewX);
    float tan_y = regfx_tan(skewY);
    float na = a + c * tan_y;
    float nb = b + d * tan_y;
    float nc = a * tan_x + c;
    float nd = b * tan_x + d;
    a = na;
    b = nb;
    c = nc;
    d = nd;
  }

  void rotate(float angle) {
    float cosv = regfx_cos(angle);
    float sinv = regfx_sin(angle);
    float na = a * cosv + c * sinv;
    float nb = b * cosv + d * sinv;
    float nc = -a * sinv + c * cosv;
    float nd = -b * sinv + d * cosv;
    a = na;
    b = nb;
    c = nc;
    d = nd;
  }

  auto invert() -> bool {
    float det = a * d - b * c;
    if (det == 0.0f) return false;

    float inv_det = 1.0f / det;
    float na = d * inv_det;
    float nb = -b * inv_det;
    float nc = -c * inv_det;
    float nd = a * inv_det;
    float ntx = (c * ty - d * tx) * inv_det;
    float nty = (b * tx - a * ty) * inv_det;

    a = na;
    b = nb;
    c = nc;
    d = nd;
    tx = ntx;
    ty = nty;
    return true;
  }

  constexpr auto mapPoint(const Point& point) const -> Point {
    if (a == 1.0f && b == 0.0f && c == 0.0f && d == 1.0f) {
      return Point {
        point.x + tx,
        point.y + ty
      };
    }

    return Point {
        a * point.x + c * point.y + tx,
        b * point.x + d * point.y + ty,
    };
  }

  constexpr auto mapVector(const Point& vec) const -> Point {
    if (a == 1.0f && b == 0.0f && c == 0.0f && d == 1.0f) {
      return vec;
    }

    return Point {
        a * vec.x + c * vec.y,
        b * vec.x + d * vec.y,
    };
  }

  constexpr auto operator*(const Matrix2D& other) const -> Matrix2D {
    Matrix2D result;
    result.a = a * other.a + c * other.b;
    result.b = b * other.a + d * other.b;
    result.c = a * other.c + c * other.d;
    result.d = b * other.c + d * other.d;
    result.tx = a * other.tx + c * other.ty + tx;
    result.ty = b * other.tx + d * other.ty + ty;
    return result;
  }
};

enum class Cap : uint8_t {
  Butt, // Default
  Round,
  Square,
};

enum class Join : uint8_t {
  Miter, // Default
  Round,
  Bevel,
};

enum class PaintStyle : uint8_t {
  Fill,
  Stroke,
};

enum class BlendMode : uint8_t {
  Clear,
  Src,
  Dst,
  SrcOver,
  DstOver,
  SrcIn,
  DstIn,
  SrcOut,
  DstOut,
  SrcATop,
  DstATop,
  Xor,
  Plus,
  Modulate,

  // Advanced modes: not expressible with fixed-function blending. The canvas renders them
  // with a destination read (isolated source + copy of the destination region), which is exact
  // for partial coverage and works on every backend.
  Screen,
  Overlay,
  Darken,
  Lighten,
  ColorDodge,
  ColorBurn,
  HardLight,
  SoftLight,
  Difference,
  Exclusion,
  Multiply,

  // Non-separable modes (W3C Compositing and Blending Level 1).
  Hue,
  Saturation,
  Color,
  Luminosity,
};

/// Porter-Duff modes whose fixed-function form also changes pixels outside the shape (they
/// need the shape coverage separately from the source alpha).
constexpr auto isCoverageUnsafeBlendMode(BlendMode mode) -> bool {
  switch (mode) {
    case BlendMode::Clear:
    case BlendMode::Src:
    case BlendMode::SrcIn:
    case BlendMode::DstIn:
    case BlendMode::SrcOut:
    case BlendMode::DstATop:
    case BlendMode::Modulate: return true;
    default: return false;
  }
}

/// Last mode that maps to fixed-function blending; everything after it reads the destination.
constexpr auto isAdvancedBlendMode(BlendMode mode) -> bool {
  return static_cast<uint8_t>(mode) > static_cast<uint8_t>(BlendMode::Modulate);
}

class REGFX_API Allocator {
public:
  virtual ~Allocator() = default;

  virtual auto allocate(size_t size, size_t alignment = 1) -> void* = 0;

  virtual auto reallocate(void* original, size_t size, size_t alignment = 1) -> void* = 0;

  virtual void free(void* mem) = 0;
};

class REGFX_API SystemAllocator : public Allocator {
public:
  SystemAllocator() = default;
  ~SystemAllocator() override = default;

  auto allocate(size_t size, size_t alignment) -> void* override;

  auto reallocate(void* original, size_t size, size_t alignment) -> void* override;

  void free(void* mem) override;
};

class REGFX_API Resource : public std::enable_shared_from_this<Resource> {
protected:
  Resource() = default;
  virtual ~Resource() = default;

public:
  Resource(const Resource&) = delete;
  Resource(Resource&&) = delete;
  auto operator=(const Resource&) = delete;
  auto operator=(Resource&&) = delete;
};

template<class T>
using Arc = std::shared_ptr<T>;

class Texture;
class Sampler;

struct REGFX_API UV {
  Point min = {0, 0};
  Point max = {1, 1};
};

class REGFX_API Picture : public Resource {
public:
  Arc<Texture> texture;
  UV uv;

  Picture() = default;

  Picture(const Arc<Texture>& texture_in, UV uv_in = {})
      : texture(texture_in), uv(uv_in) {}

  ~Picture() override = default;
};

enum class Direction : uint8_t {
  Horizontal = 0,
  Vertical = 1,
};

} // namespace regfx
