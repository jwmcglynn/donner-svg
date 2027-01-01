#pragma once
/// @file

#include <cmath>
#include <cstddef>
#include <optional>
#include <span>

#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"
#include "donner/svg/core/Stroke.h"

namespace donner::svg {

/// Dash work units the strokes of one frame may take; see \ref DashWorkCounter.
inline constexpr std::size_t kMaximumDashWorkUnits = 1000000;

/**
 * Estimates the work of dashing one stroke from the points of its path, before any dash is made.
 *
 * A unit is one dash with the gap after it. Each contour that has a length takes as many units as
 * its dashes and gaps need to cover it, and those of one more pattern. A curve is as long as its
 * control polygon, which is never shorter than the curve.
 *
 * Every renderer passes its own path type through this class, so a stroke takes the same work in
 * all of them, with one exception: a `pathLength` on a path with curves. The CPU renderer scales
 * the dashes by the measured length of the path before it counts them. \ref EstimateDashWorkUnits
 * scales them by the length of the control polygons, which is longer, so it counts fewer dashes.
 */
class DashWorkCounter {
public:
  /**
   * Creates a counter for one stroke.
   *
   * @param dashes Lengths of the dashes and gaps in turn, in the units of the path. An odd number
   *   of lengths is repeated once, as SVG specifies.
   */
  template <typename Length>
  explicit DashWorkCounter(std::span<const Length> dashes)
      : dashPairs_(dashes.size() % 2 == 0 ? dashes.size() / 2 : dashes.size()) {
    for (const Length dash : dashes) {
      failed_ = failed_ || !(dash >= Length(0));
      patternLength_ += dash;
    }
    patternLength_ *= dashes.size() % 2 == 0 ? 1.0 : 2.0;
    failed_ = failed_ || !(patternLength_ > 0.0) || !std::isfinite(patternLength_);
  }

  /// Starts a contour at \p point.
  void moveTo(const Vector2d& point);
  /// Adds a line to \p point.
  void lineTo(const Vector2d& point);
  /// Adds a line back to the start of the contour, and ends the contour.
  void closePath();
  /// Ends the contour. \ref moveTo and \ref closePath do this too, so only the end of the path
  /// needs a call.
  void endContour();

  /// Length of the contours that have ended.
  [[nodiscard]] double totalLength() const { return totalLength_; }

  /**
   * Work units of the contours that have ended.
   *
   * @return The units, or \ref kMaximumDashWorkUnits + 1 for every number above the maximum.
   *   Returns nullopt if the dashes are not a pattern or a length is not finite.
   */
  [[nodiscard]] std::optional<std::size_t> workUnits() const {
    return failed_ ? std::nullopt : std::optional(workUnits_);
  }

private:
  std::size_t dashPairs_;
  double patternLength_ = 0.0;
  Vector2d contourStart_;
  Vector2d current_;
  double contourLength_ = 0.0;
  double totalLength_ = 0.0;
  std::size_t workUnits_ = 0;
  bool failed_ = false;
};

/**
 * Dash work of stroking \p path with \p style through \ref Path::strokeToFill.
 *
 * With a `pathLength`, the dashes are scaled by the length of the control polygons.
 *
 * @return The result of \ref DashWorkCounter::workUnits, or zero for a stroke that is not dashed.
 */
[[nodiscard]] std::optional<std::size_t> EstimateDashWorkUnits(const Path& path,
                                                               const StrokeStyle& style);

/// Length of the pattern that \p dashes repeat along a path. An odd number of lengths is repeated
/// once, as SVG specifies.
/// @param dashes Lengths of the dashes and gaps in turn.
[[nodiscard]] double DashPatternLength(std::span<const double> dashes);

/// The longest dash pattern, in device pixels, that \ref ReplaceFineDashes replaces. On a straight
/// part of a line that does not cross itself, the coverage of a pixel then differs from the mean
/// coverage of the dashes by at most 1/32. At corners and crossings it can differ more.
inline constexpr double kLongestFineDashPattern = 0.125;

/// How a stroke draws its corners.
struct StrokeCorners {
  /// Join of two segments.
  StrokeLinejoin join = StrokeLinejoin::Miter;
  /// Maximum miter ratio before a miter join becomes a bevel join.
  double miterLimit = 4.0;
};

/// The dashes to draw a stroke with, see \ref ReplaceFineDashes.
struct DrawnDashes {
  /// Lengths of the dashes and gaps in turn. Empty for a stroke without dashes.
  std::span<const double> lengths;
  /// What to multiply the opacity of the stroke with.
  double coverage = 1.0;
  /// Corners of the stroke. In place of fine dashes, a solid stroke has the corners that the caps
  /// of the dashes give it.
  StrokeCorners corners;
};

/**
 * Replaces dashes that are too fine to see one by one with the share of the stroke that they cover.
 *
 * A stroke with such dashes looks like a solid stroke with a lower opacity. To draw each dash takes
 * much work, and a renderer can refuse the stroke because of a limit on dashes or on curves.
 *
 * This does not hold for a path that is shorter than \ref DashPatternLength. It can lie in a gap,
 * and then nothing of it is drawn. The result does not say so, because it does not know the path.
 *
 * @param dashes Lengths of the dashes and gaps in turn, in the units of the stroke. An odd number
 *   of lengths is repeated once, as SVG specifies.
 * @param width Width of the stroke.
 * @param cap Cap of each dash, which covers a part of the gaps and reaches over the corners.
 * @param corners Corners of the stroke, which a dash has if it lies on a corner.
 * @param deviceFromStroke Transform from the units of the stroke to device pixels.
 * @return No lengths, the coverage and the corners of the solid stroke if the pattern is at most
 *   \ref kLongestFineDashPattern long. Otherwise \p dashes and \p corners with the coverage 1.
 */
[[nodiscard]] DrawnDashes ReplaceFineDashes(std::span<const double> dashes UTILS_LIFETIME_BOUND,
                                            double width, StrokeLinecap cap,
                                            const StrokeCorners& corners,
                                            const Transform2d& deviceFromStroke);

}  // namespace donner::svg
