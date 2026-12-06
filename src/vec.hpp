#pragma once

#include <regfx/core.hpp>
#include <cmath>

namespace regfx {

using vec2 = Point;

template<class T>
struct tvec3 { // NOLINT(*-identifier-naming)
  union {
    T x, r, s;
  };
  union {
    T y, g, t;
  };
  union {
    T z, b, p;
  };

  constexpr tvec3()
      : x(0.0f), y(0.0f), z(0.0f) {}
  constexpr tvec3(T xyz)
      : x(xyz), y(xyz), z(xyz) {}
  constexpr tvec3(T x, T y, T z)
      : x(x), y(y), z(z) {}

  constexpr auto operator+(const tvec3& other) const -> tvec3 {
    return {x + other.x, y + other.y, z + other.z};
  }

  constexpr auto operator-(const tvec3& other) const -> tvec3 {
    return {x - other.x, y - other.y, z - other.z};
  }

  constexpr auto operator*(const tvec3& other) const -> tvec3 {
    return {x * other.x, y * other.y, z * other.z};
  }

  constexpr auto operator*(T scalar) const -> tvec3 {
    return {x * scalar, y * scalar, z * scalar};
  }

  constexpr auto operator/(T scalar) const -> tvec3 {
    return {x / scalar, y / scalar, z / scalar};
  }

  constexpr auto operator+=(const tvec3& other) -> tvec3& {
    x += other.x;
    y += other.y;
    z += other.z;
    return *this;
  }

  constexpr auto operator-=(const tvec3& other) -> tvec3& {
    x -= other.x;
    y -= other.y;
    z -= other.z;
    return *this;
  }

  constexpr auto operator*=(const tvec3& other) -> tvec3& {
    x *= other.x;
    y *= other.y;
    z *= other.z;
    return *this;
  }

  constexpr auto operator*=(T scalar) -> tvec3& {
    x *= scalar;
    y *= scalar;
    z *= scalar;
    return *this;
  }

  constexpr auto operator/=(T scalar) -> tvec3& {
    x /= scalar;
    y /= scalar;
    z /= scalar;
    return *this;
  }

  constexpr auto operator==(const tvec3& other) const -> bool {
    return x == other.x && y == other.y && z == other.z;
  }

  constexpr auto operator!=(const tvec3& other) const -> bool {
    return !(*this == other);
  }

  constexpr auto operator-() const -> tvec3 {
    return {-x, -y, -z};
  }

  constexpr auto operator[](size_t index) const -> T {
    switch (index) {
      case 0: return x;
      case 1: return y;
      case 2: return z;
      default: return x;
    }
  }

  constexpr auto operator[](size_t index) -> T& {
    switch (index) {
      case 0: return x;
      case 1: return y;
      case 2: return z;
      default: return x;
    }
  }
};

template<class T>
struct tvec4 { // NOLINT(*-identifier-naming)
  union { T x, r, s; };
  union { T y, g, t; };
  union { T z, b, p; };
  union { T w, a, q; };

  constexpr tvec4()
      : x(0.0f), y(0.0f), z(0.0f), w(0.0f) {}
  constexpr tvec4(T xyzw)
      : x(xyzw), y(xyzw), z(xyzw), w(xyzw) {}
  constexpr tvec4(T x, T y, T z, T w)
      : x(x), y(y), z(z), w(w) {}

  constexpr auto operator+(const tvec4& other) const -> tvec4 {
    return {x + other.x, y + other.y, z + other.z, w + other.w};
  }

  constexpr auto operator-(const tvec4& other) const -> tvec4 {
    return {x - other.x, y - other.y, z - other.z, w - other.w};
  }

  constexpr auto operator*(const tvec4& other) const -> tvec4 {
    return {x * other.x, y * other.y, z * other.z, w * other.w};
  }

  constexpr auto operator*(T scalar) const -> tvec4 {
    return {x * scalar, y * scalar, z * scalar, w * scalar};
  }

  constexpr auto operator/(T scalar) const -> tvec4 {
    return {x / scalar, y / scalar, z / scalar, w / scalar};
  }

  constexpr auto operator+=(const tvec4& other) -> tvec4& {
    x += other.x;
    y += other.y;
    z += other.z;
    w += other.w;
    return *this;
  }

  constexpr auto operator-=(const tvec4& other) -> tvec4& {
    x -= other.x;
    y -= other.y;
    z -= other.z;
    w -= other.w;
    return *this;
  }

  constexpr auto operator*=(const tvec4& other) -> tvec4& {
    x *= other.x;
    y *= other.y;
    z *= other.z;
    w *= other.w;
    return *this;
  }

  constexpr auto operator*=(T scalar) -> tvec4& {
    x *= scalar;
    y *= scalar;
    z *= scalar;
    w *= scalar;
    return *this;
  }

  constexpr auto operator/=(T scalar) -> tvec4& {
    x /= scalar;
    y /= scalar;
    z /= scalar;
    w /= scalar;
    return *this;
  }

  constexpr auto operator==(const tvec4& other) const -> bool {
    return x == other.x && y == other.y && z == other.z && w == other.w;
  }

  constexpr auto operator!=(const tvec4& other) const -> bool {
    return !(*this == other);
  }

  constexpr auto operator-() const -> tvec4 {
    return {-x, -y, -z, -w};
  }

  constexpr auto operator[](size_t index) const -> T {
    switch (index) {
      case 0: return x;
      case 1: return y;
      case 2: return z;
      case 3: return w;
      default: return x;
    }
  }

  constexpr auto operator[](size_t index) -> T& {
    switch (index) {
      case 0: return x;
      case 1: return y;
      case 2: return z;
      case 3: return w;
      default: return x;
    }
  }
};

using vec3 = tvec3<float>;

using vec4 = tvec4<float>;

inline auto length(vec2 vec) -> float {
  constexpr float EPSILON = 1e-6f;
  float sum = vec.x * vec.x + vec.y * vec.y;
  if (sum < EPSILON) {
    return 0.0f;
  }
  return std::sqrt(sum);
}

} // namespace regfx
