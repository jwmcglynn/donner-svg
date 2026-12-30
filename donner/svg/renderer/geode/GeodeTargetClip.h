#pragma once
/// @file
/// Keeps the vertices of a draw near its target, where a rasterizer places them exactly.

#include "donner/base/Box.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"

namespace donner::geode {

/// Result of \ref ClipBoxNearTarget.
struct TargetClip {
  enum class Outcome {
    Unchanged,  ///< All of the box is near the target, or none of it is in the target.
    Clipped,    ///< \ref box contains the part of the original box that is in the target.
    Lost,       ///< No box with single-precision corners contains that part.
  };

  Outcome outcome = Outcome::Unchanged;
  Box2d box;  ///< The box to draw. It is the original box unless \ref outcome is `Clipped`.
};

/**
 * Clips a huge box to the area around the target, so that a draw can use its corners as vertices.
 *
 * A rasterizer clips triangles to the viewport in single precision. With vertices far outside, the
 * error of a clipped edge is larger than the target, and the triangle leaves out pixels that it
 * covers. An edge of \p box that is near the target does not move.
 *
 * @param box Box in local space.
 * @param targetFromLocal Transform from the space of \p box to target pixels.
 * @param targetSize Size of the target in pixels.
 */
TargetClip ClipBoxNearTarget(const Box2d& box, const Transform2d& targetFromLocal,
                             const Vector2d& targetSize);

}  // namespace donner::geode
