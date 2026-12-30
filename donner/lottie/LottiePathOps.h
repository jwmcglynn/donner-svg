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
 * Trim a collection of paths either simultaneously (each contour by its own length, Lottie `m: 1`)
 * or individually/sequentially (concatenated shared arc length, Lottie `m: 2`).
 *
 * @param paths Input paths.
 * @param startPercent Start percentage.
 * @param endPercent End percentage.
 * @param offsetDeg Phase offset in degrees.
 * @param useSharedLength True for Lottie `m: 2` (shared total length across all contours).
 * @param maxOutputPoints Safety ceiling on emitted path points across all outputs.
 * @return Trimmed path list.
 */
[[nodiscard]] std::vector<Path> TrimPaths(std::span<const Path> paths, double startPercent,
                                          double endPercent, double offsetDeg, bool useSharedLength,
                                          std::size_t maxOutputPoints);

/// Trimmed path paired with the source shape item index it originated from.
struct IndexedTrimmedPath {
  Path path;
  std::size_t itemIndex = 0;
};

/**
 * Trim indexed paths either by each path's own length (Lottie `m: 1`) or by shared concatenated
 * arc length (Lottie `m: 2`), preserving each surviving piece's originating \p itemIndices entry
 * in non-decreasing order.
 *
 * @param paths Input paths.
 * @param itemIndices Source item index for each path (must match `paths.size()`).
 * @param startPercent Start percentage.
 * @param endPercent End percentage.
 * @param offsetDeg Phase offset in degrees.
 * @param useSharedLength True for Lottie `m: 2` (shared total length across all contours).
 * @param maxOutputPoints Safety ceiling on emitted path points across all outputs.
 * @return Trimmed paths paired with their source item indices.
 */
[[nodiscard]] std::vector<IndexedTrimmedPath> TrimIndexedPaths(
    std::span<const Path> paths, std::span<const std::size_t> itemIndices, double startPercent,
    double endPercent, double offsetDeg, bool useSharedLength, std::size_t maxOutputPoints);

}  // namespace donner::lottie
