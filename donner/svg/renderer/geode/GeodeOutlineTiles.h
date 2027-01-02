#pragma once
/// @file
/// Divides a stroke outline with too many pieces for one encode into tiles of the target.

#include <cstddef>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/svg/renderer/geode/GeodePathEncoder.h"

namespace donner::geode {

/// A part of an outline and the pixels to draw it in.
struct OutlineTile {
  Box2d pixels;         ///< Whole pixels of the target. Two tiles of an outline share none.
  Path outline;         ///< The subpaths of the outline that can cover \ref pixels.
  EncodedPath encoded;  ///< Encode of \ref outline.
};

/// Result of \ref DivideOutline.
struct OutlineTiles {
  /// Most points of the parts that are encoded and rejected before the outline is given up.
  static constexpr std::size_t kMaximumRejectedPoints = 1u << 20;
  /// Most encoded items of all tiles of one outline, half of what a frame may draw.
  static constexpr std::size_t kMaximumItems = 2u << 20;
  /// Longest side, in pixels, of a tile that is not divided any more. A part with too many curves
  /// in one band at this size has more than a thousand edges in each pixel of the band.
  static constexpr double kSmallestTile = 16.0;

  /// The tiles to draw. Empty if \ref complete is false or the outline is out of view.
  std::vector<OutlineTile> tiles;
  std::size_t encodes = 0;         ///< Parts that were encoded, rejected ones included.
  std::size_t rejectedPoints = 0;  ///< Points of the parts that were rejected.
  bool complete = true;            ///< Whether the tiles hold all of the outline that is in view.
};

/**
 * Divides an outline that \ref GeodePathEncoder rejects as a whole into tiles that it accepts.
 *
 * Each tile holds every subpath that can cover its pixels. If each is drawn with its pixels as the
 * clip, each pixel is painted once and has the same coverage as with the whole outline. An area
 * whose part is rejected is halved across its longer side.
 *
 * @param outline Closed subpaths to fill with \ref FillRule::NonZero. All points must be finite.
 * @param deviceFromOutline Transform from the space of \p outline to pixels of the target.
 * @param targetSize Size of the target in pixels. Nothing is encoded for the area around it.
 * @param tolerance Tolerance to encode with; see \ref GeodePathEncoder::encode.
 * @param limits Limits for each encode.
 * @return The tiles. Not complete if a tile of the smallest size is still rejected, or if the work
 *   passes a limit of \ref OutlineTiles.
 */
[[nodiscard]] OutlineTiles DivideOutline(const Path& outline, const Transform2d& deviceFromOutline,
                                         const Vector2d& targetSize, double tolerance,
                                         const GeodePathEncoder::Limits& limits);

}  // namespace donner::geode
