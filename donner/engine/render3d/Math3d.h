#pragma once
/// @file
/// Small single-precision vector and matrix types used by \ref donner::engine::render3d.

#include <array>
#include <cmath>
#include <ostream>

namespace donner::engine::render3d {

/// Two-component float vector, used for texture coordinates.
struct Vector2f {
  float x = 0.0f;  //!< X component.
  float y = 0.0f;  //!< Y component.

  /// Equality. @param other Vector to compare.
  bool operator==(const Vector2f& other) const = default;
};

/// Three-component float vector for positions, directions and colors.
struct Vector3f {
  float x = 0.0f;  //!< X component.
  float y = 0.0f;  //!< Y component.
  float z = 0.0f;  //!< Z component.

  /// Equality. @param other Vector to compare.
  bool operator==(const Vector3f& other) const = default;

  /// Sum. @param o Other vector.
  constexpr Vector3f operator+(const Vector3f& o) const { return {x + o.x, y + o.y, z + o.z}; }
  /// Difference. @param o Other vector.
  constexpr Vector3f operator-(const Vector3f& o) const { return {x - o.x, y - o.y, z - o.z}; }
  /// Component-wise product. @param o Other vector.
  constexpr Vector3f operator*(const Vector3f& o) const { return {x * o.x, y * o.y, z * o.z}; }
  /// Scale. @param s Scale factor.
  constexpr Vector3f operator*(float s) const { return {x * s, y * s, z * s}; }
  /// Negation.
  constexpr Vector3f operator-() const { return {-x, -y, -z}; }
  /// In-place sum. @param o Other vector.
  constexpr Vector3f& operator+=(const Vector3f& o) {
    x += o.x;
    y += o.y;
    z += o.z;
    return *this;
  }

  /// Dot product. @param o Other vector.
  constexpr float dot(const Vector3f& o) const { return x * o.x + y * o.y + z * o.z; }
  /// Cross product. @param o Other vector.
  constexpr Vector3f cross(const Vector3f& o) const {
    return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
  }
  /// Euclidean length.
  float length() const { return std::sqrt(dot(*this)); }
  /// Unit vector in the same direction, or zero for a zero vector.
  Vector3f normalized() const {
    const float len = length();
    return len > 0.0f ? *this * (1.0f / len) : Vector3f{};
  }
  /// True if all components are finite.
  bool isFinite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }

  /// Ostream output. @param os Stream. @param v Vector.
  friend std::ostream& operator<<(std::ostream& os, const Vector3f& v) {
    return os << "(" << v.x << ", " << v.y << ", " << v.z << ")";
  }
};

/// Linear interpolation between two vectors. @param a Start. @param b End. @param t Fraction.
constexpr Vector3f Lerp(const Vector3f& a, const Vector3f& b, float t) {
  return a + (b - a) * t;
}

/// Four-component float vector, used for homogeneous coordinates and RGBA colors.
struct Vector4f {
  float x = 0.0f;  //!< X component.
  float y = 0.0f;  //!< Y component.
  float z = 0.0f;  //!< Z component.
  float w = 0.0f;  //!< W component.

  /// Equality. @param other Vector to compare.
  bool operator==(const Vector4f& other) const = default;

  /// The first three components.
  constexpr Vector3f xyz() const { return {x, y, z}; }
};

/**
 * Column-major 4x4 matrix. Points are column vectors: `m * p` applies \c m to \c p, and
 * `a * b` applies \c b first, then \c a. Names follow destFromSource, e.g. `worldFromModel`.
 */
struct Matrix4f {
  /// Elements in column-major order: element (row r, column c) is `m[c * 4 + r]`.
  std::array<float, 16> m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

  /// Element at row \p r and column \p c. @param r Row. @param c Column.
  constexpr float at(int r, int c) const { return m[c * 4 + r]; }
  /// Mutable element at row \p r and column \p c. @param r Row. @param c Column.
  constexpr float& at(int r, int c) { return m[c * 4 + r]; }

  /// Identity matrix.
  static constexpr Matrix4f Identity() { return Matrix4f{}; }

  /// Translation by \p t. @param t Offset.
  static constexpr Matrix4f Translate(const Vector3f& t) {
    Matrix4f r;
    r.at(0, 3) = t.x;
    r.at(1, 3) = t.y;
    r.at(2, 3) = t.z;
    return r;
  }

  /// Non-uniform scale by \p s. @param s Scale per axis.
  static constexpr Matrix4f Scale(const Vector3f& s) {
    Matrix4f r;
    r.at(0, 0) = s.x;
    r.at(1, 1) = s.y;
    r.at(2, 2) = s.z;
    return r;
  }

  /// Rotation about the X axis. @param radians Angle, counterclockwise looking down the axis.
  static Matrix4f RotateX(float radians) {
    Matrix4f r;
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    r.at(1, 1) = c;
    r.at(1, 2) = -s;
    r.at(2, 1) = s;
    r.at(2, 2) = c;
    return r;
  }

  /// Rotation about the Y axis. @param radians Angle, counterclockwise looking down the axis.
  static Matrix4f RotateY(float radians) {
    Matrix4f r;
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    r.at(0, 0) = c;
    r.at(0, 2) = s;
    r.at(2, 0) = -s;
    r.at(2, 2) = c;
    return r;
  }

  /// Rotation about the Z axis. @param radians Angle, counterclockwise looking down the axis.
  static Matrix4f RotateZ(float radians) {
    Matrix4f r;
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    r.at(0, 0) = c;
    r.at(0, 1) = -s;
    r.at(1, 0) = s;
    r.at(1, 1) = c;
    return r;
  }

  /**
   * Right-handed view matrix looking from \p eye towards \p target; the camera looks down its
   * negative Z axis.
   *
   * @param eye Camera position.
   * @param target Point the camera looks at.
   * @param up Approximate up direction.
   */
  static Matrix4f LookAt(const Vector3f& eye, const Vector3f& target, const Vector3f& up) {
    const Vector3f f = (target - eye).normalized();
    Vector3f s = f.cross(up).normalized();
    if (s == Vector3f{}) {
      s = f.cross(Vector3f{0, 0, 1}).normalized();
    }
    const Vector3f u = s.cross(f);
    Matrix4f r;
    r.at(0, 0) = s.x;
    r.at(0, 1) = s.y;
    r.at(0, 2) = s.z;
    r.at(1, 0) = u.x;
    r.at(1, 1) = u.y;
    r.at(1, 2) = u.z;
    r.at(2, 0) = -f.x;
    r.at(2, 1) = -f.y;
    r.at(2, 2) = -f.z;
    r.at(0, 3) = -s.dot(eye);
    r.at(1, 3) = -u.dot(eye);
    r.at(2, 3) = f.dot(eye);
    return r;
  }

  /**
   * Perspective projection mapping view depth [near, far] to NDC z [0, 1].
   *
   * @param fovYRadians Vertical field of view.
   * @param aspect Width divided by height.
   * @param nearZ Near plane distance, greater than zero.
   * @param farZ Far plane distance, greater than \p nearZ.
   */
  static Matrix4f Perspective(float fovYRadians, float aspect, float nearZ, float farZ) {
    const float f = 1.0f / std::tan(fovYRadians * 0.5f);
    Matrix4f r;
    r.m = {};
    r.at(0, 0) = f / aspect;
    r.at(1, 1) = f;
    r.at(2, 2) = farZ / (nearZ - farZ);
    r.at(2, 3) = (farZ * nearZ) / (nearZ - farZ);
    r.at(3, 2) = -1.0f;
    return r;
  }

  /**
   * Orthographic projection of the view box to NDC z [0, 1].
   *
   * @param left Left edge. @param right Right edge.
   * @param bottom Bottom edge. @param top Top edge.
   * @param nearZ Near plane distance. @param farZ Far plane distance.
   */
  static constexpr Matrix4f Orthographic(float left, float right, float bottom, float top,
                                         float nearZ, float farZ) {
    Matrix4f r;
    r.at(0, 0) = 2.0f / (right - left);
    r.at(1, 1) = 2.0f / (top - bottom);
    r.at(2, 2) = -1.0f / (farZ - nearZ);
    r.at(0, 3) = -(right + left) / (right - left);
    r.at(1, 3) = -(top + bottom) / (top - bottom);
    r.at(2, 3) = -nearZ / (farZ - nearZ);
    return r;
  }

  /// Matrix product: applies \p o first, then this. @param o Right-hand matrix.
  constexpr Matrix4f operator*(const Matrix4f& o) const {
    Matrix4f r;
    for (int c = 0; c < 4; ++c) {
      for (int row = 0; row < 4; ++row) {
        float sum = 0.0f;
        for (int k = 0; k < 4; ++k) {
          sum += at(row, k) * o.at(k, c);
        }
        r.at(row, c) = sum;
      }
    }
    return r;
  }

  /// Transforms a homogeneous vector. @param v Vector.
  constexpr Vector4f operator*(const Vector4f& v) const {
    return {at(0, 0) * v.x + at(0, 1) * v.y + at(0, 2) * v.z + at(0, 3) * v.w,
            at(1, 0) * v.x + at(1, 1) * v.y + at(1, 2) * v.z + at(1, 3) * v.w,
            at(2, 0) * v.x + at(2, 1) * v.y + at(2, 2) * v.z + at(2, 3) * v.w,
            at(3, 0) * v.x + at(3, 1) * v.y + at(3, 2) * v.z + at(3, 3) * v.w};
  }

  /// Transforms a point (w = 1) without a perspective divide. @param p Point.
  constexpr Vector3f transformPoint(const Vector3f& p) const {
    return (*this * Vector4f{p.x, p.y, p.z, 1.0f}).xyz();
  }

  /// Transforms a direction (w = 0). @param d Direction.
  constexpr Vector3f transformDirection(const Vector3f& d) const {
    return (*this * Vector4f{d.x, d.y, d.z, 0.0f}).xyz();
  }

  /// Transposed matrix.
  constexpr Matrix4f transposed() const {
    Matrix4f r;
    for (int row = 0; row < 4; ++row) {
      for (int c = 0; c < 4; ++c) {
        r.at(row, c) = at(c, row);
      }
    }
    return r;
  }

  /// Inverse matrix, or the identity when the matrix is singular.
  Matrix4f inverse() const;

  /// True if every element is finite.
  bool isFinite() const {
    for (float v : m) {
      if (!std::isfinite(v)) {
        return false;
      }
    }
    return true;
  }
};

inline Matrix4f Matrix4f::inverse() const {
  // Cofactor expansion in double precision, so world reconstruction from depth stays stable.
  std::array<double, 16> a;
  for (int i = 0; i < 16; ++i) {
    a[i] = m[i];
  }
  std::array<double, 16> inv;
  inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] +
           a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
  inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] -
           a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
  inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] +
           a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
  inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] -
            a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
  inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] -
           a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
  inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] +
           a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
  inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] -
           a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
  inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] +
            a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
  inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] +
           a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
  inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] -
           a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
  inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] +
            a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
  inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] -
            a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
  inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] -
           a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
  inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] +
           a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
  inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] -
            a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
  inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] +
            a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
  const double det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
  if (det == 0.0 || !std::isfinite(det)) {
    return Identity();
  }
  Matrix4f r;
  for (int i = 0; i < 16; ++i) {
    r.m[i] = static_cast<float>(inv[i] / det);
  }
  return r;
}

}  // namespace donner::engine::render3d
