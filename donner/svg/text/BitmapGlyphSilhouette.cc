#include "donner/svg/text/BitmapGlyphSilhouette.h"

#include <cstdint>
#include <span>
#include <vector>

#include "donner/base/Vector2.h"

namespace donner::svg {

namespace {

/// Directions in clockwise order as displayed, where y grows downward.
enum class Heading : std::uint8_t { East, South, West, North };

Heading TurnRight(Heading heading) {
  return static_cast<Heading>((static_cast<std::uint8_t>(heading) + 1u) % 4u);
}

Heading TurnLeft(Heading heading) {
  return static_cast<Heading>((static_cast<std::uint8_t>(heading) + 3u) % 4u);
}

Vector2i UnitStep(Heading heading) {
  switch (heading) {
    case Heading::East: return {1, 0};
    case Heading::South: return {0, 1};
    case Heading::West: return {-1, 0};
    case Heading::North: return {0, -1};
  }
  return {0, 0};
}

/// The texel touching \p corner that lies ahead of \p heading, on its right.
Vector2i TexelAheadRight(const Vector2i& corner, Heading heading) {
  switch (heading) {
    case Heading::East: return corner;
    case Heading::South: return {corner.x - 1, corner.y};
    case Heading::West: return {corner.x - 1, corner.y - 1};
    case Heading::North: return {corner.x, corner.y - 1};
  }
  return corner;
}

/// Follows the boundaries of the inked texels, keeping ink on the right.
class SilhouetteTracer {
public:
  SilhouetteTracer(std::span<const std::uint8_t> rgba, int width, int height,
                   std::size_t maximumPoints)
      : rgba_(rgba),
        width_(width),
        height_(height),
        visitedTopEdges_(static_cast<std::size_t>(width) * static_cast<std::size_t>(height)),
        builder_(maximumPoints) {}

  std::optional<Path> trace() {
    // INVARIANT: Every boundary, around ink or around a hole, has an eastward edge, which is the
    // top edge of an inked texel. Scanning top edges therefore finds every boundary.
    for (int y = 0; y < height_; ++y) {
      for (int x = 0; x < width_; ++x) {
        if (startsUntracedBoundary({x, y})) {
          traceBoundary({x, y});
        }
        if (builder_.exceededMaximumPoints()) {
          return std::nullopt;
        }
      }
    }
    return builder_.build();
  }

private:
  std::size_t texelIndex(const Vector2i& texel) const {
    return static_cast<std::size_t>(texel.y) * static_cast<std::size_t>(width_) +
           static_cast<std::size_t>(texel.x);
  }

  bool isInked(const Vector2i& texel) const {
    return texel.x >= 0 && texel.y >= 0 && texel.x < width_ && texel.y < height_ &&
           rgba_[texelIndex(texel) * 4u + 3u] != 0;
  }

  bool startsUntracedBoundary(const Vector2i& texel) const {
    return isInked(texel) && !isInked({texel.x, texel.y - 1}) &&
           !visitedTopEdges_[texelIndex(texel)];
  }

  /// The direction that keeps ink on the right after reaching \p corner. Where two inked texels
  /// touch only at the corner, the boundary turns away from the far one, so the two stay separate.
  Heading nextHeading(const Vector2i& corner, Heading heading) const {
    if (!isInked(TexelAheadRight(corner, heading))) {
      return TurnRight(heading);
    }
    // The texel ahead on the left of one direction is the one ahead on the right of its left turn.
    return isInked(TexelAheadRight(corner, TurnLeft(heading))) ? TurnLeft(heading) : heading;
  }

  /// Traces the boundary that leaves \p start eastward. The scan order makes \p start a corner.
  void traceBoundary(const Vector2i& start) {
    Vector2i corner = start;
    Heading heading = Heading::East;
    builder_.moveTo(Vector2d(start));
    while (!builder_.exceededMaximumPoints()) {
      if (heading == Heading::East) {
        visitedTopEdges_[texelIndex(corner)] = true;
      }
      corner = corner + UnitStep(heading);
      const Heading next = nextHeading(corner, heading);
      if (corner == start && next == Heading::East) {
        break;
      }
      if (next != heading) {
        builder_.lineTo(Vector2d(corner));
        heading = next;
      }
    }
    builder_.closePath();
  }

  std::span<const std::uint8_t> rgba_;
  int width_;
  int height_;
  std::vector<bool> visitedTopEdges_;
  PathBuilder builder_;
};

}  // namespace

std::optional<Path> TraceBitmapGlyphSilhouette(const TextBackend::BitmapGlyph& bitmap,
                                               std::size_t maximumPoints) {
  if (bitmap.width <= 0 || bitmap.height <= 0 ||
      bitmap.rgbaPixels.size() != std::uint64_t{4} * static_cast<std::uint64_t>(bitmap.width) *
                                      static_cast<std::uint64_t>(bitmap.height)) {
    return std::nullopt;
  }
  return SilhouetteTracer(bitmap.rgbaPixels, bitmap.width, bitmap.height, maximumPoints).trace();
}

}  // namespace donner::svg
