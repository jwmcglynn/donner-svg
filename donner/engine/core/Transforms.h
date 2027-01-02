#pragma once
/// @file
/// Local transform components for 2D and 3D entities.

#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/engine/core/Math3d.h"

namespace donner::engine {

/// Position, rotation and scale of a 2D entity relative to its parent.
struct Transform2D {
  Vector2d position = Vector2d::Zero();  //!< Translation.
  double rotationRadians = 0.0;          //!< Rotation, clockwise on screen (SVG y-down).
  Vector2d scale = Vector2d(1.0, 1.0);   //!< Scale factors.

  /// Scale, then rotate, then translate, as a `parentFromLocal` transform.
  Transform2d parentFromLocal() const {
    return Transform2d::Scale(scale) * Transform2d::Rotate(rotationRadians) *
           Transform2d::Translate(position);
  }

  /// Exact equality.
  bool operator==(const Transform2D&) const = default;
};

/// Position, rotation and scale of a 3D entity relative to its parent.
struct Transform3D {
  Vector3d position;                               //!< Translation.
  Quaterniond rotation = Quaterniond::Identity();  //!< Rotation.
  Vector3d scale = Vector3d::One();                //!< Scale factors.

  /// Scale, then rotate, then translate, as a `parentFromLocal` matrix.
  Matrix4d parentFromLocal() const { return Matrix4d::FromTrs(position, rotation, scale); }

  /// Exact equality.
  bool operator==(const Transform3D&) const = default;
};

/// Computed by \ref World::updateTransforms for entities whose chain to the root is all 2D.
struct WorldTransform2D {
  Transform2d worldFromLocal;  //!< Maps local coordinates to world coordinates.
};

/// Computed by \ref World::updateTransforms for every entity with a 2D or 3D transform. A 2D
/// transform acts in the XY plane.
struct WorldTransform3D {
  Matrix4d worldFromLocal;  //!< Maps local coordinates to world coordinates.
};

/// Embeds a 2D transform in the XY plane of a 4x4 matrix.
Matrix4d ToMatrix4d(const Transform2d& transform);

}  // namespace donner::engine
