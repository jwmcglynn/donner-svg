#pragma once
/// @file
/// Bounded OpenType `COLR` (v0, and v1 with solid colors, linear and radial
/// gradients, transforms and clip boxes) + `CPAL` glyph inspection.

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/css/Color.h"
#include "donner/svg/core/Gradient.h"
#include "donner/svg/resources/FontManager.h"

namespace donner::svg {

/// Clip box of a COLR v1 glyph.
struct ColrClipBox {
  Box2d box;                 ///< Box in the design units of its glyph, with y pointing up.
  Transform2d glyphFromBox;  ///< Transform to the design units of the color glyph that is drawn.

  bool operator==(const ColrClipBox&) const = default;
};

/// One vector outline layer resolved from an OpenType `COLR` + `CPAL` color glyph.
struct ColrGlyphLayer {
  /// Glyph ID in the same font whose outline is filled for this layer.
  int glyphIndex = 0;

  /// Layer color from `CPAL` palette 0, or `std::nullopt` when palette index `0xFFFF` selects the
  /// host text's foreground fill color.
  std::optional<css::RGBA> color;

  /// Alpha multiplier from COLR v1 `PaintSolid` (`F2DOT14`) when \ref color is `std::nullopt`.
  double foregroundAlpha = 1.0;

  /// Optional transform mapping layer-glyph design units to base-glyph design units (identity for
  /// COLR v0).
  Transform2d glyphFromLayer;

  /// Gradient that fills the layer instead of \ref color. A stop in the color of the text has
  /// `css::Color::CurrentColor` as its color.
  std::optional<InlineGradient> gradient;

  /// Transform from the coordinates of \ref gradient to the color glyph's design coordinates.
  Transform2d glyphFromGradient;

  /// Clip boxes of the color glyph and of the color glyphs nested in it that contain the layer,
  /// from the outside in. Only what is inside all of them is drawn.
  std::vector<ColrClipBox> clipBoxes;
};

/// Resolve the paint layers for one glyph from a validated font's `COLR` and `CPAL` tables.
///
/// Returns `std::nullopt` when the font has no usable `COLR`/`CPAL` tables, the glyph has no color
/// entry, or the color record exceeds safety bounds or uses an unsupported COLR v1 paint format.
///
/// @param manager Owner of the font.
/// @param font Font to look in.
/// @param glyphIndex Glyph to look for.
/// @param[in,out] paintsRead If not null, the number of paints, color stops and layer records that
/// were read is added to it, also if the result is `std::nullopt`.
[[nodiscard]] std::optional<std::vector<ColrGlyphLayer>> QueryColrGlyphLayers(
    const FontManager& manager, FontHandle font, int glyphIndex, std::size_t* paintsRead = nullptr);

/**
 * Place the outline of a layer in its color glyph and apply the clip boxes.
 *
 * @param outline Upright outline of the layer's glyph, scaled to pixels, with y pointing down.
 * @param layer Layer that the outline belongs to.
 * @param pixelsPerDesignUnit Scale of \p outline.
 * @param admitClip Called before each box that cuts the path, with the work in the unit of \ref
 * FontManager::GlyphOutlineComplexity::work. If it returns false, the result is empty. A null
 * function admits everything.
 * @return The outline in the pixels of the color glyph. It is empty if the clip boxes leave
 * nothing.
 */
[[nodiscard]] Path PlaceColrLayerOutline(const Path& outline, const ColrGlyphLayer& layer,
                                         double pixelsPerDesignUnit,
                                         const std::function<bool(std::size_t)>& admitClip = {});

/// Returns the box that the `head` table of \p font gives for the outlines of all its glyphs, in
/// design units with y pointing up, or `std::nullopt` if there is none or it is empty. The box is
/// for the default values of the font variations. With other values, an outline can go past it.
[[nodiscard]] std::optional<Box2d> QueryFontBounds(const FontManager& manager, FontHandle font);

/**
 * Returns a box around \p layers without a look at their outlines. It can be much larger than what
 * the layers draw.
 *
 * @param layers Layers of one color glyph.
 * @param fontBounds Result of \ref QueryFontBounds. It bounds the outline of each layer without a
 * clip box. The other layers are inside their outermost clip box.
 * @return The box in the design units of the color glyph, with y pointing up, or `std::nullopt` if
 * nothing is known about any layer.
 */
[[nodiscard]] std::optional<Box2d> ColrLayersBounds(std::span<const ColrGlyphLayer> layers,
                                                    const std::optional<Box2d>& fontBounds);

/**
 * Returns a box for a glyph with a color record, without a look at its paints. The box contains the
 * clip box of the glyph and \ref QueryFontBounds.
 *
 * The glyph may still have no color layers, because its paints are refused. Without a clip box, a
 * layer that its paints move can go past the box.
 *
 * @param manager Owner of the font.
 * @param font Font to look in.
 * @param glyphIndex Glyph to look for.
 * @return The box in design units, with y pointing up, or `std::nullopt` if the glyph has no color
 * record or the font gives no box.
 */
[[nodiscard]] std::optional<Box2d> QueryColrGlyphBox(const FontManager& manager, FontHandle font,
                                                     int glyphIndex);

/**
 * Returns whether a glyph has a color record, without a look at its paints. They can still be
 * refused.
 *
 * @param manager Owner of the font.
 * @param font Font to look in.
 * @param glyphIndex Glyph to look for.
 */
[[nodiscard]] bool HasColrGlyphRecord(const FontManager& manager, FontHandle font, int glyphIndex);

/**
 * Give the stops of a layer's gradient their final colors.
 *
 * @param gradient Gradient of a layer.
 * @param foreground Color of the text with its opacity, or `std::nullopt` if it is not one color.
 *   Stops in the color of the text are transparent then.
 * @param opacity Opacity for the stops that have a color of their own.
 * @return The gradient, in which each stop has a color and an opacity of 1.
 */
[[nodiscard]] InlineGradient ResolveColrGradientColors(const InlineGradient& gradient,
                                                       const std::optional<css::RGBA>& foreground,
                                                       double opacity);

}  // namespace donner::svg
