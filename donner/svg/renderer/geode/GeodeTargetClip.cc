#include "donner/svg/renderer/geode/GeodeTargetClip.h"

#include <algorithm>
#include <cmath>

namespace donner::geode {
namespace {

/// A box with larger target coordinates is clipped. Below it, single precision still tells eighths
/// of a pixel apart.
constexpr double kUnclippedReach = 1 << 20;

/// Largest target coordinate of a clipped box. The clipped box keeps its axes, so under a strong
/// skew and stretch its corners can still be far from the target.
constexpr double kClippedReach = 1 << 30;

/// Largest distance in pixels from the target to the edges of a clipped box.
constexpr double kMaximumMargin = 1 << 19;

/// Bound for the relative error of a vertex position that is computed in single precision, of the
/// sum of the magnitudes of its terms.
constexpr double kRelativeVertexError = 1.0 / (1 << 20);

/// Whether the coordinates of \p box are at most \p reach. False if one is not a number.
bool IsWithinReach(const Box2d& box, double reach) {
  return box.topLeft.x >= -reach && box.topLeft.y >= -reach && box.bottomRight.x <= reach &&
         box.bottomRight.y <= reach;
}

/// The common part of two boxes. It has no positive size if there is none.
Box2d Intersection(const Box2d& a, const Box2d& b) {
  return Box2d(Vector2d(std::max(a.topLeft.x, b.topLeft.x), std::max(a.topLeft.y, b.topLeft.y)),
               Vector2d(std::min(a.bottomRight.x, b.bottomRight.x),
                        std::min(a.bottomRight.y, b.bottomRight.y)));
}

/// Whether \p box has an area. False if a coordinate is not a number.
bool HasArea(const Box2d& box) {
  return box.bottomRight.x > box.topLeft.x && box.bottomRight.y > box.topLeft.y;
}

/// Bound in pixels for the error of the target positions of the corners of \p box.
double VertexError(const Box2d& box, const Transform2d& targetFromLocal) {
  const double x = std::max(std::abs(box.topLeft.x), std::abs(box.bottomRight.x));
  const double y = std::max(std::abs(box.topLeft.y), std::abs(box.bottomRight.y));
  const auto& m = targetFromLocal.data;
  return kRelativeVertexError * std::max(std::abs(m[0]) * x + std::abs(m[2]) * y + std::abs(m[4]),
                                         std::abs(m[1]) * x + std::abs(m[3]) * y + std::abs(m[5]));
}

}  // namespace

TargetClip ClipBoxNearTarget(const Box2d& box, const Transform2d& targetFromLocal,
                             const Vector2d& targetSize) {
  const TargetClip unchanged{.outcome = TargetClip::Outcome::Unchanged, .box = box};
  const TargetClip lost{.outcome = TargetClip::Outcome::Lost, .box = box};
  const Box2d target(Vector2d::Zero(), targetSize);
  const Box2d targetBox = targetFromLocal.transformBox(box);
  if (IsWithinReach(targetBox, kUnclippedReach) || !HasArea(Intersection(targetBox, target)) ||
      targetFromLocal.determinant() == 0.0) {
    return unchanged;
  }

  const Transform2d localFromTarget = targetFromLocal.inverse();
  // INVARIANT: The margin is at least the error of the new corners, so they stay outside the
  // target. Two pixels are for the antialiased edge. A larger margin moves the corners, so their
  // error is checked again.
  constexpr int kMaximumAttempts = 4;
  double margin = 2.0 + 2.0 * VertexError(localFromTarget.transformBox(target), targetFromLocal);
  for (int attempt = 0; attempt < kMaximumAttempts && margin <= kMaximumMargin; ++attempt) {
    const Box2d clipped =
        Intersection(box, localFromTarget.transformBox(target.inflatedBy(margin)));
    if (!HasArea(clipped)) {
      return unchanged;
    }
    const double error = VertexError(clipped, targetFromLocal);
    if (error <= margin) {
      return IsWithinReach(targetFromLocal.transformBox(clipped), kClippedReach)
                 ? TargetClip{.outcome = TargetClip::Outcome::Clipped, .box = clipped}
                 : lost;
    }
    margin = 2.0 + 2.0 * error;
  }
  return lost;
}

}  // namespace donner::geode
