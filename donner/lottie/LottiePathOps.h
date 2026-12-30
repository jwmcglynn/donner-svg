#pragma once
/// @file

#include <cstddef>
#include <span>
#include <vector>

#include "donner/base/Path.h"

namespace donner::lottie {

/**
 * Trim a single \ref Path by normalized start/end percentages and degree offset.
 *
 * Implements Lottie Trim Paths (`tm`) using de Casteljau subdivision on line, quadratic, and
 * cubic segments with arc-length parameterization.
 *
 * @param source Input path.
 * @param startPercent Start percentage (0..100, may be swapped with \p endPercent).
 * @param endPercent End percentage (0..100).
 * @param offsetDeg Phase offset in degrees (360 = one full revolution).
 * @param maxOutputPoints Safety ceiling on emitted path points.
 * @return Trimmed path (empty on invalid inputs or budget exhaustion).
 */
[[nodiscard]] Path TrimPath(const Path& source, double startPercent, double endPercent,
                            double offsetDeg, std::size_t maxOutputPoints);

/**
 * Trim a collection of paths either simultaneously (concatenated arc length) or individually.
 *
 * @param paths Input paths.
 * @param startPercent Start percentage.
 * @param endPercent End percentage.
 * @param offsetDeg Phase offset in degrees.
 * @param individually True for Lottie mode 2 (trim each contour independently).
 * @param maxOutputPoints Safety ceiling on emitted path points across all outputs.
 * @return Trimmed path list.
 */
[[nodiscard]] std::vector<Path> TrimPaths(std::span<const Path> paths, double startPercent,
                                          double endPercent, double offsetDeg, bool individually,
                                          std::size_t maxOutputPoints);

}  // namespace donner::lottie
