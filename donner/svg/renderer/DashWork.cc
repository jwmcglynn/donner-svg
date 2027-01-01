#include "donner/svg/renderer/DashWork.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace donner::svg {

void DashWorkCounter::moveTo(const Vector2d& point) {
  endContour();
  contourStart_ = point;
  current_ = point;
}

void DashWorkCounter::lineTo(const Vector2d& point) {
  contourLength_ += std::hypot(point.x - current_.x, point.y - current_.y);
  current_ = point;
}

void DashWorkCounter::closePath() {
  lineTo(contourStart_);
  endContour();
}

void DashWorkCounter::endContour() {
  if (contourLength_ == 0.0) {
    return;
  }
  const std::size_t remaining = kMaximumDashWorkUnits - std::min(workUnits_, kMaximumDashWorkUnits);
  const double units =
      std::ceil(contourLength_ * static_cast<double>(dashPairs_) / patternLength_) +
      static_cast<double>(dashPairs_);
  totalLength_ += contourLength_;
  contourLength_ = 0.0;
  if (!std::isfinite(units)) {
    failed_ = true;
  } else if (units > static_cast<double>(remaining)) {
    workUnits_ = kMaximumDashWorkUnits + 1;
  } else {
    workUnits_ += static_cast<std::size_t>(units);
  }
}

namespace {

/// The counter for \p dashes after every contour of \p path.
DashWorkCounter CountPath(const Path& path, std::span<const double> dashes) {
  DashWorkCounter counter(dashes);
  path.forEach([&](Path::Verb verb, std::span<const Vector2d> points) {
    if (verb == Path::Verb::MoveTo) {
      counter.moveTo(points[0]);
    } else if (verb == Path::Verb::ClosePath) {
      counter.closePath();
    } else {
      for (const Vector2d& point : points) {
        counter.lineTo(point);
      }
    }
  });
  counter.endContour();
  return counter;
}

/// How often \p dashes are in one pattern. An odd number of lengths is repeated once.
std::size_t DashPatternRepeats(std::span<const double> dashes) {
  return dashes.size() % 2 == 0 ? 1 : 2;
}

/// The longest device length of a vector with the length 1: the larger singular value of the linear
/// part, from half the sum and half the difference of the two.
double LongestUnitVector(const Transform2d& deviceFromStroke) {
  const auto& [a, b, c, d, e, f] = deviceFromStroke.data;
  return 0.5 * (std::hypot(a + d, b - c) + std::hypot(a - d, b + c));
}

/// Mean length of \p gap that the caps of the dashes around it leave uncovered, over the width of
/// the stroke. At the distance y from the center line, two round caps cover
/// 2 * sqrt(radius^2 - y^2), which is less than the gap where y is more than `touchY`.
double UncoveredGap(double gap, double width, StrokeLinecap cap) {
  if (cap == StrokeLinecap::Butt || !(width > 0.0)) {
    return gap;
  }
  if (cap == StrokeLinecap::Square) {
    return std::max(0.0, gap - width);
  }
  const double radius = 0.5 * width;
  const double touchSine = std::min(1.0, gap / width);
  const double touchY = radius * std::sqrt(1.0 - touchSine * touchSine);
  const double coveredBeyondTouch = radius * std::asin(touchSine) - touchY * touchSine;
  return std::max(0.0, gap * (1.0 - touchY / radius) - coveredBeyondTouch);
}

/// Corners of a solid stroke in place of fine dashes, each of which starts or ends next to a corner
/// or lies on it.
///
/// Round caps next to a corner make it round. A miter tip is there only if a dash lies on the
/// corner, so it stays if that is more likely than not. Square caps next to a right angle, whose
/// miter ratio is the square root of 2, fill it up to the miter tip, whatever the join is.
/// @param dashShare Share of the dashes in the pattern, without their caps.
StrokeCorners CornersOfFineDashes(const StrokeCorners& corners, StrokeLinecap cap,
                                  double dashShare) {
  constexpr double kMiterLimitOfARightAngle = 1.42;
  const bool isMiter = corners.join == StrokeLinejoin::Miter;
  if (cap == StrokeLinecap::Round && !(isMiter && dashShare > 0.5)) {
    return {StrokeLinejoin::Round, corners.miterLimit};
  }
  if (cap == StrokeLinecap::Square) {
    return {StrokeLinejoin::Miter, isMiter ? std::max(corners.miterLimit, kMiterLimitOfARightAngle)
                                           : kMiterLimitOfARightAngle};
  }
  return corners;
}

}  // namespace

std::optional<std::size_t> EstimateDashWorkUnits(const Path& path, const StrokeStyle& style) {
  if (!style.isDashed()) {
    return 0;
  }
  const DashWorkCounter counter = CountPath(path, style.dashArray);
  if (!(style.pathLength > 0.0) || counter.totalLength() == 0.0) {
    return counter.workUnits();
  }
  std::vector<double> scaledDashes = style.dashArray;
  for (double& dash : scaledDashes) {
    dash *= counter.totalLength() / style.pathLength;
  }
  return CountPath(path, scaledDashes).workUnits();
}

double DashPatternLength(std::span<const double> dashes) {
  return static_cast<double>(DashPatternRepeats(dashes)) *
         std::accumulate(dashes.begin(), dashes.end(), 0.0);
}

DrawnDashes ReplaceFineDashes(std::span<const double> dashes, double width, StrokeLinecap cap,
                              const StrokeCorners& corners, const Transform2d& deviceFromStroke) {
  const DrawnDashes unchanged{.lengths = dashes, .corners = corners};
  if (!StrokeStyle::DescribesDashes(dashes)) {
    return unchanged;
  }
  const double pattern = DashPatternLength(dashes);
  if (!(pattern * LongestUnitVector(deviceFromStroke) <= kLongestFineDashPattern)) {
    return unchanged;
  }
  double gaps = 0.0;
  double uncovered = 0.0;
  for (std::size_t i = 1; i < dashes.size() * DashPatternRepeats(dashes); i += 2) {
    const double gap = dashes[i % dashes.size()];
    gaps += gap;
    uncovered += UncoveredGap(gap, width, cap);
  }
  return {.coverage = std::clamp(1.0 - uncovered / pattern, 0.0, 1.0),
          .corners = CornersOfFineDashes(corners, cap, 1.0 - gaps / pattern)};
}

}  // namespace donner::svg
