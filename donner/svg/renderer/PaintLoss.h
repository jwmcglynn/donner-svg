#pragma once
/// @file
/// Tells a paint that a renderer cannot evaluate from one that has nothing to paint. Only the first
/// is a refusal for the masks.

#include <cstddef>
#include <cstdint>

#include "donner/base/Box.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/css/Color.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/renderer/RendererInterface.h"

namespace donner::svg {

/**
 * Whether something that is painted with \p paint can leave a mark. It cannot if the paint is
 * absent or transparent, and then a mask loses nothing when a renderer cannot draw it. Black leaves
 * a mark, although a luminance mask gets no coverage from it, because it can hide what is below.
 * A pattern leaves a mark if \p opacity permits it, because its content is not looked at.
 *
 * @param paint Fill or stroke.
 * @param currentColor Value of `currentColor`.
 * @param opacity All opacities that apply to the paint, multiplied.
 */
bool CanLeaveMark(const components::ResolvedPaintServer& paint, const css::RGBA& currentColor,
                  double opacity);

/// \copydoc CanLeaveMark
bool CanLeaveMark(const components::PaintResolvedReference& paint, const css::RGBA& currentColor,
                  double opacity);

/// Whether the fill that a shape gets from \p paint can leave a mark.
bool FillCanLeaveMark(const PaintParams& paint);

/// Whether the stroke that a shape gets from \p paint can leave a mark.
/// @param strokeWidth Width of the stroke.
bool StrokeCanLeaveMark(const PaintParams& paint, double strokeWidth);

/// Whether a shape that is drawn with \p paint can leave a mark with its fill or its stroke.
/// @param strokeWidth Width of the stroke.
bool ShapeCanLeaveMark(const PaintParams& paint, double strokeWidth);

/// Whether the fill of the glyphs of run \p runIndex of \p text can leave a mark. A run without a
/// span that has its own fill uses \p paint, the paint of the text element.
bool TextRunFillCanLeaveMark(const PaintParams& paint,
                             const components::ComputedTextComponent& text, std::size_t runIndex);

/// Whether the stroke of the glyphs of run \p runIndex of \p text can leave a mark. A run without a
/// span uses \p paint, the paint of the text element.
bool TextRunStrokeCanLeaveMark(const PaintParams& paint,
                               const components::ComputedTextComponent& text, std::size_t runIndex);

/// Records \p text as lost content of \p renderer if a limit refused its layout and it could have
/// left a mark. The paint does not matter: the fonts are not known without a layout, and a color
/// glyph needs no fill.
/// @param renderer Renderer that draws the text.
/// @param layoutRefused Whether a limit refused the layout of the text.
/// @param text Text that is drawn.
/// @param spanEffectOwner Only spans with this `effectOwner` are drawn.
void RecordRefusedText(RendererInterface& renderer, bool layoutRefused,
                       const components::ComputedTextComponent& text, entt::entity spanEffectOwner);

/// Whether one of the \p runCount runs of \p text is filled with the paint of the text element,
/// because it has no span with a fill of its own.
bool TextElementFillIsUsed(const components::ComputedTextComponent& text, std::size_t runCount);

/// Whether one of the \p runCount runs of \p text is stroked with the paint of the text element,
/// because it has no span.
bool TextElementStrokeIsUsed(const components::ComputedTextComponent& text, std::size_t runCount);

/**
 * Covers a piece of drawing work. If the work cannot leave a mark, the refusals in it do not count
 * for the open masks. The work itself is the same in both cases, and a limit that it closes stays
 * closed.
 *
 * INVARIANT: Nothing that is drawn before the scope may record a refusal in it.
 */
class PaintLossScope {
public:
  /// Begins the work.
  /// @param budget Budget that counts the refusals.
  /// @param canLeaveMark Whether the work can leave a mark, see \ref CanLeaveMark.
  PaintLossScope(RendererCssMaskWorkBudget& budget, bool canLeaveMark)
      : PaintLossScope(budget, canLeaveMark, budget.refusals) {}

  /// Continues work that began when the count of refusals was \p refusalsBefore.
  PaintLossScope(RendererCssMaskWorkBudget& budget, bool canLeaveMark, std::uint64_t refusalsBefore)
      : budget_(budget), canLeaveMark_(canLeaveMark), refusalsBefore_(refusalsBefore) {}

  /// Ends the work, if \ref end did not.
  ~PaintLossScope() { end(); }

  /// Not copyable or movable, because the end of a copy would end the work.
  PaintLossScope(const PaintLossScope&) = delete;
  PaintLossScope& operator=(const PaintLossScope&) = delete;
  PaintLossScope(PaintLossScope&&) = delete;
  PaintLossScope& operator=(PaintLossScope&&) = delete;

  /// Ends the work.
  void end();

private:
  RendererCssMaskWorkBudget& budget_;
  bool canLeaveMark_;
  std::uint64_t refusalsBefore_;
};

/**
 * Whether \p transform maps the plane to a line or a point, whatever its scale. SVG paints nothing
 * with such a transform. A transform that is not finite, or whose determinant is out of range, is
 * not singular.
 */
bool IsSingular(const Transform2d& transform);

/**
 * Whether the edges of \p surfaceBox, the box of a shape in surface pixels, tell where the shape
 * is. They do not if one of them is not finite. The corners of a rotated shape can be infinite in
 * both directions, and the box is then not reliable on any side.
 */
bool HasKnownPlace(const Box2d& surfaceBox);

/**
 * Whether a shape in \p box can cover a part of a surface of \p surfaceSize pixels. A shape without
 * a known place can, see \ref HasKnownPlace.
 */
bool CanReachSurface(const Box2d& box, const Transform2d& deviceFromBox,
                     const Vector2d& surfaceSize);

/**
 * Whether the part of \p box on a surface of \p surfaceSize pixels covers enough area to change a
 * pixel with 8 bits per channel. A box that is not finite has no known place, so it counts as
 * visible.
 */
bool IsVisibleOnSurface(const Box2d& box, const Transform2d& deviceFromBox,
                        const Vector2d& surfaceSize);

/**
 * Box that holds everything that can be drawn under \p clip, in surface pixels. It has no size if
 * the clip leaves nothing, and no limits if the place of the clip is not known. It is a box, so it
 * can be larger than the clip, but never smaller.
 *
 * @param clip Clip rectangle and clip paths. Its mask is not looked at.
 * @param surfaceFromLocal Transform from the space of the clipped element to the surface.
 */
Box2d ClipBounds(const ResolvedClip& clip, const Transform2d& surfaceFromLocal);

/// The \ref ClipBounds of a clip that leaves everything.
Box2d UnclippedBounds();

/**
 * Whether a pattern tile that cannot be rasterized is lost, rather than empty or behind a singular
 * transform. Its size does not matter, because the tile repeats.
 *
 * @param tileRect Tile in pattern units.
 * @param deviceFromPattern Transform from pattern units to device pixels.
 */
bool PatternTileIsLost(const Box2d& tileRect, const Transform2d& deviceFromPattern);

}  // namespace donner::svg
