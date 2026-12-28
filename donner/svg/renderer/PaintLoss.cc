#include "donner/svg/renderer/PaintLoss.h"

#include <algorithm>
#include <cmath>

namespace donner::svg {
namespace {

/// \p value scaled so that its larger component is 1, or \p value if it is zero.
Vector2d Normalized(const Vector2d& value) {
  const double largest = std::max(std::abs(value.x), std::abs(value.y));
  return largest == 0.0 ? value : Vector2d(value.x / largest, value.y / largest);
}

bool IsFinite(const Box2d& box) {
  return std::isfinite(box.topLeft.x) && std::isfinite(box.topLeft.y) &&
         std::isfinite(box.bottomRight.x) && std::isfinite(box.bottomRight.y);
}

/// Whether an area of \p size device pixels can change a pixel. A pixel that is covered by less
/// than half of a level keeps its value.
bool HasVisibleArea(const Vector2d& size) {
  constexpr double kSmallestCoverage = 0.5 / 255.0;
  return std::min(size.x, 1.0) * std::min(size.y, 1.0) >= kSmallestCoverage;
}

}  // namespace

bool IsSingular(const Transform2d& transform) {
  constexpr double kTolerance = 1e-14;
  const Vector2d xAxis = Normalized(Vector2d(transform.data[0], transform.data[1]));
  const Vector2d yAxis = Normalized(Vector2d(transform.data[2], transform.data[3]));
  return std::abs(xAxis.x * yAxis.y - xAxis.y * yAxis.x) < kTolerance;
}

bool HasVisibleArea(const Box2d& box, const Transform2d& deviceFromBox) {
  const Box2d deviceBox = deviceFromBox.transformBox(box);
  return !IsFinite(deviceBox) || HasVisibleArea(deviceBox.size());
}

bool IsVisibleOnSurface(const Box2d& box, const Transform2d& deviceFromBox,
                        const Vector2d& surfaceSize) {
  const Box2d deviceBox = deviceFromBox.transformBox(box);
  if (!IsFinite(deviceBox)) {
    return true;
  }
  const Vector2d topLeft(std::max(deviceBox.topLeft.x, 0.0), std::max(deviceBox.topLeft.y, 0.0));
  const Vector2d bottomRight(std::min(deviceBox.bottomRight.x, surfaceSize.x),
                             std::min(deviceBox.bottomRight.y, surfaceSize.y));
  return bottomRight.x > topLeft.x && bottomRight.y > topLeft.y &&
         HasVisibleArea(bottomRight - topLeft);
}

bool PatternTileIsLost(const Box2d& tileRect, const Transform2d& deviceFromPattern) {
  return !(tileRect.width() <= 0.0) && !(tileRect.height() <= 0.0) &&
         !IsSingular(deviceFromPattern);
}

}  // namespace donner::svg
