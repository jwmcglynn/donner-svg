#pragma once
/// @file

#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/RelativeLengthMetrics.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/css/Color.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/core/Gradient.h"
#include "donner/svg/renderer/PatternTile.h"
#include "donner/svg/renderer/RendererInterface.h"

namespace donner::svg {

/// Placement of the tiles of one mask layer image, in the masked element's user space.
struct CssMaskTiling {
  Box2d tile;            ///< One tile of the image.
  Vector2d period;       ///< Distance between the origins of neighboring tiles.
  bool repeatX = false;  ///< Whether the tile repeats horizontally.
  bool repeatY = false;  ///< Whether the tile repeats vertically.
};

/**
 * Resolves `mask-size`, `mask-position` and `mask-repeat` of \p layer.
 *
 * @param layer Mask layer with a CSS gradient image.
 * @param originBox Mask positioning area, from `mask-origin`.
 * @param fontMetrics Font metrics for font-relative lengths.
 * @return The tiling, or nullopt when the image has no size, or is too small or large to draw.
 */
std::optional<CssMaskTiling> ResolveCssMaskTiling(const components::ResolvedMaskLayer& layer,
                                                  const Box2d& originBox,
                                                  const FontMetrics& fontMetrics);

/// The mask coverage that one CSS gradient paints, as a gradient that both renderers can draw.
struct CssMaskGradient {
  /// Coverage at one offset along the gradient.
  struct Stop {
    double offset = 0.0;    ///< Offset in the range [0, 1].
    double coverage = 0.0;  ///< Mask coverage in the range [0, 1].
  };

  /// The same coverage everywhere.
  struct Uniform {
    double coverage = 0.0;  ///< Mask coverage in the range [0, 1].
  };

  /// Coverage along a line, in tile space.
  struct Linear {
    Vector2d start;  ///< Position of offset 0.
    Vector2d end;    ///< Position of offset 1.
  };

  /// Coverage along the radius of concentric circles around the origin of gradient space.
  struct Radial {
    double innerRadius = 0.0;    ///< Radius of offset 0.
    double outerRadius = 0.0;    ///< Radius of offset 1.
    Transform2d tileFromCircle;  ///< Maps the circles to the ellipses of the tile.
  };

  /// A gradient that is too large for the renderers.
  struct Undrawable {};

  std::variant<Uniform, Linear, Radial, Undrawable> geometry;     ///< Shape of the gradient.
  std::vector<Stop> stops;                                        ///< Empty when uniform.
  GradientSpreadMethod spreadMethod = GradientSpreadMethod::Pad;  ///< Coverage outside [0, 1].
};

/**
 * Resolves the gradient image of \p layer against a concrete tile.
 *
 * Coverage is linear in premultiplied color for both `alpha` and `luminance`, so interpolating the
 * coverage of the stops equals taking the coverage of the interpolated color.
 *
 * @param layer Mask layer with a CSS gradient image.
 * @param tileSize Size of one tile in user units.
 * @param drawnBox Part of tile space that is drawn.
 * @param deviceFromTile Transform from tile space to device pixels.
 * @param fontMetrics Font metrics for font-relative lengths.
 * @param currentColor Used value of `currentcolor` on the masked element.
 */
CssMaskGradient ResolveCssMaskGradient(const components::ResolvedMaskLayer& layer,
                                       const Vector2d& tileSize, const Box2d& drawnBox,
                                       const Transform2d& deviceFromTile,
                                       const FontMetrics& fontMetrics, css::RGBA currentColor);

/// Upper bound of the gradient stops that drawing \p layer creates, for the frame's work budget.
std::uint64_t CssMaskLayerStopCost(const components::ResolvedMaskLayer& layer);

/// Where \ref DrawCssMaskLayer paints a layer.
struct CssMaskLayerPlacement {
  Box2d originBox;                            ///< Mask positioning area, in user space.
  Box2d paintBox;                             ///< Mask painting area, in user space.
  Transform2d surfaceFromEntity;              ///< Transform given to the renderer.
  Vector2d rasterFromSurfaceScale{1.0, 1.0};  ///< Device pixels per surface unit.
  /// The part of the surface that a full draw shows, or nullopt when a filter can move the paint.
  std::optional<Box2d> visibleSurfaceBounds;
  /// Raster limit for a tile that is too large to rasterize whole.
  int maxWindowRasterSize = kMaxPatternTileRasterDimension;
  FontMetrics fontMetrics;  ///< Font metrics for font-relative lengths.
  css::RGBA currentColor;   ///< Used value of `currentcolor`.
};

/**
 * Draws the coverage of a CSS gradient mask layer into the active render target, as white with the
 * coverage in its alpha channel. A layer whose stops are all transparent covers nothing, even if
 * its tile cannot be drawn.
 *
 * @param renderer Renderer that receives the draws.
 * @param gradientRegistry Holds the gradient until the frame ends. A render snapshot identifies a
 *   paint server by its registry and entity, so one registry must serve the whole frame.
 * @param layer Mask layer with a CSS gradient image.
 * @param placement Where the layer is painted.
 * @return False when the layer may cover something that was not drawn, because the renderer refused
 *   it or because its size or position is out of range.
 */
[[nodiscard]] bool DrawCssMaskLayer(RendererInterface& renderer, Registry& gradientRegistry,
                                    const components::ResolvedMaskLayer& layer,
                                    const CssMaskLayerPlacement& placement);

}  // namespace donner::svg
