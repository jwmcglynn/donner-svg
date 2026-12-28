#pragma once
/// @file
/// Mapping between document space and the pixel grid of a reference image.

#include <optional>
#include <ostream>

#include "donner/base/Box.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"

namespace donner::editor::mcp {

/// Largest coordinate magnitude or extent accepted for a document rectangle.
inline constexpr double kMaxDocumentRectMagnitude = 1e9;

/// Largest number of raster pixels per document unit, on either axis. The smallest is its inverse.
inline constexpr double kMaxRasterScale = 1e6;

/// Rectangle of whole pixels in a raster.
struct PixelRect {
  Vector2i origin = Vector2i::Zero();  ///< Top-left pixel.
  Vector2i size = Vector2i::Zero();    ///< Width and height in pixels.

  /// Equality operator.
  bool operator==(const PixelRect&) const = default;

  /// Ostream output operator.
  friend std::ostream& operator<<(std::ostream& os, const PixelRect& rect) {
    return os << rect.origin << " size " << rect.size;
  }
};

/// Returns true if \p rect is finite, has a positive width and height, and stays within
/// \ref kMaxDocumentRectMagnitude.
[[nodiscard]] bool IsUsableDocumentRect(const Box2d& rect);

/// Returns true if \p transform is finite and invertible, and only scales and translates.
[[nodiscard]] bool IsScaleAndTranslation(const Transform2d& transform);

/**
 * Returns the transform that maps \p documentRect onto a raster of \p rasterSize, with an
 * independent scale on each axis.
 *
 * @param documentRect Document-space rectangle that the whole raster covers.
 * @param rasterSize Raster size in pixels.
 * @return The transform, or \c std::nullopt if the rectangle, the raster size or the resulting
 *   scale is out of range.
 */
[[nodiscard]] std::optional<Transform2d> RasterFromDocumentRect(const Box2d& documentRect,
                                                                const Vector2i& rasterSize);

/**
 * Returns the pixels that \p documentRegion touches, clipped to the raster.
 *
 * @param documentRegion Document-space region.
 * @param rasterFromDocument Transform for which \ref IsScaleAndTranslation is true.
 * @param rasterSize Raster size in pixels.
 * @return The pixels, or \c std::nullopt if the region touches none.
 */
[[nodiscard]] std::optional<PixelRect> PixelsCoveringRegion(const Box2d& documentRegion,
                                                            const Transform2d& rasterFromDocument,
                                                            const Vector2i& rasterSize);

/// Returns the document-space bounds of \p pixels.
///
/// @param pixels Pixels in the raster.
/// @param rasterFromDocument Invertible transform from document space to the raster.
[[nodiscard]] Box2d DocumentBoundsOfPixels(const PixelRect& pixels,
                                           const Transform2d& rasterFromDocument);

}  // namespace donner::editor::mcp
