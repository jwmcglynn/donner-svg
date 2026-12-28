#include "donner/svg/renderer/DashWork.h"

#include <algorithm>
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

}  // namespace donner::svg
