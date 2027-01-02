#include "donner/engine/core/Math3d.h"

#include <cmath>

#include "donner/engine/core/Transforms.h"

namespace donner::engine {

double Vector3d::dot(const Vector3d& rhs) const {
  return x * rhs.x + y * rhs.y + z * rhs.z;
}

Vector3d Vector3d::cross(const Vector3d& rhs) const {
  return {y * rhs.z - z * rhs.y, z * rhs.x - x * rhs.z, x * rhs.y - y * rhs.x};
}

double Vector3d::length() const {
  return std::sqrt(dot(*this));
}

Vector3d Vector3d::normalized() const {
  const double len = length();
  if (len == 0.0) {
    return Zero();
  }
  return *this * (1.0 / len);
}

Quaterniond Quaterniond::FromAxisAngle(const Vector3d& axis, double angleRadians) {
  const Vector3d unit = axis.normalized();
  if (unit == Vector3d::Zero()) {
    return Identity();
  }
  const double half = angleRadians * 0.5;
  const double s = std::sin(half);
  return {unit.x * s, unit.y * s, unit.z * s, std::cos(half)};
}

Quaterniond Quaterniond::operator*(const Quaterniond& rhs) const {
  return {
      w * rhs.x + x * rhs.w + y * rhs.z - z * rhs.y,
      w * rhs.y - x * rhs.z + y * rhs.w + z * rhs.x,
      w * rhs.z + x * rhs.y - y * rhs.x + z * rhs.w,
      w * rhs.w - x * rhs.x - y * rhs.y - z * rhs.z,
  };
}

Quaterniond Quaterniond::normalized() const {
  const double len = std::sqrt(x * x + y * y + z * z + w * w);
  if (len == 0.0) {
    return Identity();
  }
  const double inv = 1.0 / len;
  return {x * inv, y * inv, z * inv, w * inv};
}

Vector3d Quaterniond::rotate(const Vector3d& v) const {
  const Vector3d u{x, y, z};
  const Vector3d t = u.cross(v) * 2.0;
  return v + t * w + u.cross(t);
}

Matrix4d Matrix4d::Translate(const Vector3d& offset) {
  Matrix4d result;
  result.m[0][3] = offset.x;
  result.m[1][3] = offset.y;
  result.m[2][3] = offset.z;
  return result;
}

Matrix4d Matrix4d::Scale(const Vector3d& factors) {
  Matrix4d result;
  result.m[0][0] = factors.x;
  result.m[1][1] = factors.y;
  result.m[2][2] = factors.z;
  return result;
}

Matrix4d Matrix4d::Rotate(const Quaterniond& rotation) {
  const Quaterniond q = rotation.normalized();
  const double xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
  const double xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
  const double wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
  Matrix4d result;
  result.m[0] = {1 - 2 * (yy + zz), 2 * (xy - wz), 2 * (xz + wy), 0};
  result.m[1] = {2 * (xy + wz), 1 - 2 * (xx + zz), 2 * (yz - wx), 0};
  result.m[2] = {2 * (xz - wy), 2 * (yz + wx), 1 - 2 * (xx + yy), 0};
  return result;
}

Matrix4d Matrix4d::FromTrs(const Vector3d& position, const Quaterniond& rotation,
                           const Vector3d& scale) {
  return Scale(scale) * Rotate(rotation) * Translate(position);
}

Matrix4d Matrix4d::operator*(const Matrix4d& rhs) const {
  // Apply this first, then rhs: the math product rhs * this.
  Matrix4d result;
  for (int row = 0; row < 4; ++row) {
    for (int col = 0; col < 4; ++col) {
      double sum = 0.0;
      for (int k = 0; k < 4; ++k) {
        sum += rhs.m[row][k] * m[k][col];
      }
      result.m[row][col] = sum;
    }
  }
  return result;
}

Vector3d Matrix4d::transformPosition(const Vector3d& p) const {
  return {m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3],
          m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
          m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]};
}

Vector3d Matrix4d::transformVector(const Vector3d& v) const {
  return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
          m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
          m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
}

std::array<float, 16> Matrix4d::toColumnMajorFloats() const {
  std::array<float, 16> result{};
  for (int col = 0; col < 4; ++col) {
    for (int row = 0; row < 4; ++row) {
      result[col * 4 + row] = static_cast<float>(m[row][col]);
    }
  }
  return result;
}

Matrix4d ToMatrix4d(const Transform2d& transform) {
  // Transform2d maps (x, y) to (a x + c y + e, b x + d y + f) with data = {a, b, c, d, e, f}.
  Matrix4d result;
  result.m[0] = {transform.data[0], transform.data[2], 0, transform.data[4]};
  result.m[1] = {transform.data[1], transform.data[3], 0, transform.data[5]};
  return result;
}

}  // namespace donner::engine
