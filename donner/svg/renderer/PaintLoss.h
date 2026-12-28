#pragma once
/// @file
/// Tells a paint that a renderer cannot evaluate from one that has nothing to paint. Only the first
/// is a refusal for the masks.

#include "donner/base/Box.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"

namespace donner::svg {

/**
 * Whether \p transform maps the plane to a line or a point, whatever its scale. SVG paints nothing
 * with such a transform. A transform that is not finite, or whose determinant is out of range, is
 * not singular.
 */
bool IsSingular(const Transform2d& transform);

/**
 * Whether \p box, seen through \p deviceFromBox, covers enough area to change a pixel with 8 bits
 * per channel. A box that is not finite does.
 */
bool HasVisibleArea(const Box2d& box, const Transform2d& deviceFromBox);

/**
 * Whether the part of \p box on a surface of \p surfaceSize pixels can be seen. A box that is not
 * finite has no known place, so it counts as visible.
 */
bool IsVisibleOnSurface(const Box2d& box, const Transform2d& deviceFromBox,
                        const Vector2d& surfaceSize);

/**
 * Whether a pattern tile that has no raster size (\ref ComputePatternTileRasterMetrics) is lost,
 * rather than empty or behind a singular transform.
 *
 * @param tileRect Tile in pattern units.
 * @param deviceFromPattern Transform from pattern units to device pixels.
 */
bool PatternTileIsLost(const Box2d& tileRect, const Transform2d& deviceFromPattern);

}  // namespace donner::svg
