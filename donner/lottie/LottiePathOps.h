#pragma once
/// @file

#include <cstddef>
#include <span>
#include <vector>

#include "donner/base/Path.h"
#include "donner/base/Transform.h"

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

/// Compute the total flattened arc length of \p path.
[[nodiscard]] double MeasurePathLength(const Path& path);

/**
 * Trim indexed paths against a caller-supplied global arc-length window
 * `[partOffset, partOffset + sum(lengths)]` inside `[0, totalLength]` for Lottie `m: 2`
 * shared-length trims. Contours completely covered by the active range are returned unmodified
 * so their closing commands stay intact.
 *
 * @param paths Input paths.
 * @param itemIndices Source item index for each path (must match `paths.size()`).
 * @param startPercent Start percentage.
 * @param endPercent End percentage.
 * @param offsetDeg Phase offset in degrees.
 * @param partOffset Arc-length offset of `paths[0]` inside `[0, totalLength]`.
 * @param totalLength Total shared arc length across the full trim scope.
 * @param maxOutputPoints Safety ceiling on emitted path points across all outputs.
 * @param measureFromLocal Affine transform mapping local \p paths into the arc-length space.
 * @return Trimmed paths paired with their source item indices.
 */
[[nodiscard]] std::vector<IndexedTrimmedPath> TrimIndexedPathsInWindow(
    std::span<const Path> paths, std::span<const std::size_t> itemIndices, double startPercent,
    double endPercent, double offsetDeg, double partOffset, double totalLength,
    std::size_t maxOutputPoints, const Transform2d& measureFromLocal = Transform2d());

}  // namespace donner::lottie
