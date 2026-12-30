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
 * Work and storage limits shared by every bitmap glyph silhouette of one document's render tree.
 *
 * The budget is stored in the registry context. Instantiating the render tree first clears it along
 * with the computed clip paths. The fragments that `feImage` elements later add to the tree do not
 * clear it, so they continue with what is left. A document drawn as an image or through an external
 * `use` has its own registry, and so its own budget. All documents of one frame also share a limit
 * on decoded bytes, components::DocumentResourceFamilyBudget::Limits::clipBitmapDecodeBytes.
 *
 * A glyph that does not fit contributes no geometry to its clip path, so exhausting a limit hides
 * content instead of revealing it. Other glyphs and shapes of the clip path still apply. In a mask,
 * hidden content can reveal what it should hide, so \ref refusals tells such a clip from one that
 * is complete.
 *
 * Clips take from the budget in the order they are prepared. Once a limit is reached, that order
 * decides which glyphs are missing, so a partial update can differ from a full one. Documents take
 * from the shared limit in the order they are drawn. One that was refused is not prepared again for
 * that reason, so it keeps its missing glyphs until something else rebuilds its render tree.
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
  /// Placed glyphs that were left out because of a limit. A glyph that has no ink or cannot be
  /// decoded does not count.
  std::size_t refusals = 0;
  /// Traced silhouettes in bitmap space, so a repeated glyph is decoded once. A strike that has no
  /// ink or could not be decoded has an empty path, and one with too many points has none.
  std::map<StrikeKey, std::optional<Path>> silhouettes;
};

}  // namespace donner::svg
