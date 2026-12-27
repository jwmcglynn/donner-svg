#pragma once
/// @file
/// Vector silhouettes of bitmap glyphs, which a clip path needs in place of a glyph outline.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <tuple>

#include "donner/base/Path.h"
#include "donner/svg/text/TextBackend.h"

namespace donner::svg {

/**
 * Traces the texels of \p bitmap that are not fully transparent.
 *
 * The path follows texel edges in bitmap space, where the texel in column x and row y covers the
 * unit square at (x, y). It has one closed subpath per boundary, with a vertex only where the
 * boundary turns. Subpaths around ink run clockwise as displayed and subpaths around holes run
 * counterclockwise, so both fill rules select the same region.
 *
 * @param bitmap Decoded glyph with tightly packed RGBA pixels.
 * @param maximumPoints Maximum number of points of the result.
 * @return The silhouette, which is empty for a fully transparent bitmap, or std::nullopt if the
 *   pixel buffer does not match the bitmap's size or the silhouette needs more points.
 */
std::optional<Path> TraceBitmapGlyphSilhouette(const TextBackend::BitmapGlyph& bitmap,
                                               std::size_t maximumPoints);

/**
 * Work and storage limits shared by every bitmap glyph silhouette of one render preparation.
 *
 * A glyph that does not fit contributes no geometry to its clip path, so exhausting a limit hides
 * content instead of revealing it. Other glyphs and shapes of the clip path still apply.
 */
struct BitmapSilhouetteBudget {
  /// Maximum points of one silhouette, about ten times what the most detailed 136 by 128 emoji
  /// strikes need.
  static constexpr std::size_t kMaximumPointsPerGlyph = std::size_t{1} << 14;

  /// Identifies a strike by font entity, glyph index and the bits of the requested scale.
  using StrikeKey = std::tuple<std::uint32_t, int, std::uint32_t>;

  /// Bytes that may still be decoded, counting the decoder's own copy of the pixels.
  std::size_t decodedBytesLeft = std::size_t{64} * 1024 * 1024;
  /// Strikes that may still be decoded.
  std::size_t decodesLeft = 4096;
  /// Points that may still be added to clip paths, over all copies of all silhouettes.
  std::size_t pointsLeft = std::size_t{1} << 18;
  /// Traced silhouettes in bitmap space, so a repeated glyph is decoded once. A strike that could
  /// not be decoded or traced has an empty path.
  std::map<StrikeKey, Path> silhouettes;
};

}  // namespace donner::svg
