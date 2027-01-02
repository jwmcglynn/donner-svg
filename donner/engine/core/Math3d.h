#pragma once
/// @file
/// Small 3D math types: vector, quaternion and 4x4 affine matrix.

#include <array>
#include <ostream>

namespace donner::engine {

/// A 3D vector of doubles.
struct Vector3d {
  double x = 0.0;  //!< X component.
  double y = 0.0;  //!< Y component.
  double z = 0.0;  //!< Z component.

  /// Returns (0, 0, 0).
  static Vector3d Zero() { return {}; }

  /// Returns (1, 1, 1).
  static Vector3d One() { return {1.0, 1.0, 1.0}; }

  /// Component-wise addition.
  Vector3d operator+(const Vector3d& rhs) const { return {x + rhs.x, y + rhs.y, z + rhs.z}; }

  /// Component-wise subtraction.
  Vector3d operator-(const Vector3d& rhs) const { return {x - rhs.x, y - rhs.y, z - rhs.z}; }

  /// Multiplies every component by \p s.
  Vector3d operator*(double s) const { return {x * s, y * s, z * s}; }

  /// Dot product.
  double dot(const Vector3d& rhs) const;

  /// Cross product.
  Vector3d cross(const Vector3d& rhs) const;

  /// Euclidean length.
  double length() const;

  /// Returns this vector scaled to length one, or zero if the length is zero.
  Vector3d normalized() const;

  /// Exact equality.
  bool operator==(const Vector3d&) const = default;

  /// Output as `(x, y, z)`.
  friend std::ostream& operator<<(std::ostream& os, const Vector3d& v) {
    return os << "(" << v.x << ", " << v.y << ", " << v.z << ")";
  }
};

/// A rotation stored as a unit quaternion `w + xi + yj + zk`.
struct Quaterniond {
  double x = 0.0;  //!< Imaginary i part.
  double y = 0.0;  //!< Imaginary j part.
  double z = 0.0;  //!< Imaginary k part.
  double w = 1.0;  //!< Real part.

  /// The identity rotation.
  static Quaterniond Identity() { return {}; }

  /**
   * Rotation around an axis.
   *
   * @param axis Rotation axis; normalized internally. A zero axis gives the identity.
   * @param angleRadians Angle, counter-clockwise when looking down the axis toward the origin.
   */
  static Quaterniond FromAxisAngle(const Vector3d& axis, double angleRadians);

  /// Hamilton product: the rotation `rhs` followed by this rotation.
  Quaterniond operator*(const Quaterniond& rhs) const;

  /// Returns this quaternion scaled to length one, or the identity if its length is zero.
  Quaterniond normalized() const;

  /// Rotates a vector.
  Vector3d rotate(const Vector3d& v) const;

  /// Exact equality.
  bool operator==(const Quaterniond&) const = default;

  /// Output as `(x, y, z, w)`.
  friend std::ostream& operator<<(std::ostream& os, const Quaterniond& q) {
    return os << "(" << q.x << ", " << q.y << ", " << q.z << ", " << q.w << ")";
  }
};

/**
 * A 4x4 matrix for affine 3D transforms, acting on column vectors: `p' = M * p` in math notation.
 *
 * Composition follows Donner's `Transform2d` convention: `a * b` means "apply `a`, then `b`", so
 * `worldFromParent`-style names chain as `parentFromChild * worldFromParent` giving
 * `worldFromChild`.
 */
struct Matrix4d {
  /// Elements as `m[row][column]`.
  std::array<std::array<double, 4>, 4> m{{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};

  /// The identity matrix.
  static Matrix4d Identity() { return {}; }

  /// A translation.
  static Matrix4d Translate(const Vector3d& offset);

  /// A non-uniform scale.
  static Matrix4d Scale(const Vector3d& factors);

  /// A rotation.
  static Matrix4d Rotate(const Quaterniond& rotation);

  /**
   * Scale, then rotate, then translate: the usual local-to-parent transform.
   *
   * @param position Translation.
   * @param rotation Rotation.
   * @param scale Scale factors.
   */
  static Matrix4d FromTrs(const Vector3d& position, const Quaterniond& rotation,
                          const Vector3d& scale);

  /// Applies this matrix, then \p rhs. See the class documentation.
  Matrix4d operator*(const Matrix4d& rhs) const;

  /// Transforms a point (w = 1).
  Vector3d transformPosition(const Vector3d& p) const;

  /// Transforms a direction (w = 0).
  Vector3d transformVector(const Vector3d& v) const;

  /// The translation part.
  Vector3d translation() const { return {m[0][3], m[1][3], m[2][3]}; }

  /// Elements in column-major order, as GPU APIs expect.
  std::array<float, 16> toColumnMajorFloats() const;

  /// Exact equality.
  bool operator==(const Matrix4d&) const = default;
};

}  // namespace donner::engine
