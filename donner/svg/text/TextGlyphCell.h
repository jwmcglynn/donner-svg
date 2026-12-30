#pragma once
/// @file
/// Character cells of placed glyphs, for `getBBox()`, `objectBoundingBox` paint and hit testing.

#include <algorithm>
#include <optional>

#include "donner/base/Box.h"
#include "donner/base/MathUtils.h"
#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/svg/text/TextPathWarp.h"
#include "donner/svg/text/TextTypes.h"

namespace donner::svg {

/// Whether \p glyph stands upright in vertical text, so that its cell is centered on the pen.
inline bool IsUprightInVerticalText(const TextRun& run, const TextGlyph& glyph) {
  return isVertical(run.writingMode) && !glyph.sideways;
}

/**
 * Returns the character cell of \p glyph in glyph space, before its rotation and placement. Across
 * the line, every cell is as large as the ascent and descent of the font together.
 *
 * @param run Run that contains \p glyph.
 * @param glyph Glyph to measure.
 * @param emTop Ascent of the font above the baseline, in pixels.
 * @param emBottom Descent of the font below the baseline, in pixels.
 */
inline Box2d GlyphCell(const TextRun& run, const TextGlyph& glyph, double emTop, double emBottom) {
  double advance = isVertical(run.writingMode) && !run.onPath ? glyph.yAdvance : glyph.xAdvance;
  if (run.writingMode == WritingMode::SidewaysLr && !run.onPath) {
    // INVARIANT: The advance is negative because the line goes up, but the glyph's own axis goes up
    // too. Without the change of sign the cell would cover the preceding character.
    advance = -advance;
  }
  if (IsUprightInVerticalText(run, glyph)) {
    // INVARIANT: An upright glyph's origin is offset from the pen. The cell is centered on the pen,
    // so without removing the offset the cell would miss half of the glyph.
    const Vector2d pen(-glyph.verticalCrossOffset,
                       -glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset));
    const double halfWidth = (emTop + emBottom) * 0.5;
    return Box2d(pen - Vector2d(halfWidth, 0.0), pen + Vector2d(halfWidth, advance));
  }
  return Box2d(Vector2d(std::min(0.0, advance), -emTop * glyph.stretchScaleY),
               Vector2d(std::max(0.0, advance), emBottom * glyph.stretchScaleY));
}

/// Returns the transform that places a glyph that is not on a stretched path.
inline Transform2d TextRootFromGlyph(const TextGlyph& glyph) {
  return Transform2d::Rotate(glyph.rotateDegrees * MathConstants<double>::kPi / 180.0) *
         Transform2d::Translate(glyph.xPosition, glyph.yPosition);
}

/// Returns the character cell of \p glyph warped along its stretched path. It is empty if the glyph
/// is not on the path or has no area.
inline Path PlaceStretchedTextPathCell(const TextRun& run, const TextGlyph& glyph, double emTop,
                                       double emBottom) {
  const Box2d cell = GlyphCell(run, glyph, emTop, emBottom);
  return cell.isEmpty()
             ? Path()
             : PlaceStretchedTextPathOutline(PathBuilder().addRect(cell).build(), run, glyph);
}

/**
 * Returns the bounds of the character cell of \p glyph in the space of the text element, or nothing
 * if the cell has no area. In horizontal text, a cell keeps its unturned shape when `rotate` or a
 * path turns its glyph.
 *
 * @param run Run that contains \p glyph.
 * @param glyph Glyph to measure.
 * @param emTop Ascent of the font above the baseline, in pixels.
 * @param emBottom Descent of the font below the baseline, in pixels.
 */
inline std::optional<Box2d> PlacedGlyphCellBounds(const TextRun& run, const TextGlyph& glyph,
                                                  double emTop, double emBottom) {
  if (run.stretchedTextPath && glyph.textPathOrigin) {
    const Path cell = PlaceStretchedTextPathCell(run, glyph, emTop, emBottom);
    return cell.empty() ? std::nullopt : std::optional(cell.bounds());
  }
  const Box2d cell = GlyphCell(run, glyph, emTop, emBottom);
  if (cell.isEmpty()) {
    return std::nullopt;
  }
  // INVARIANT: Sideways glyphs are turned to stand along the line. Their cells must turn with them,
  // or they would lie across the line.
  const Transform2d textRootFromGlyph =
      isVertical(run.writingMode) ? TextRootFromGlyph(glyph)
                                  : Transform2d::Translate(glyph.xPosition, glyph.yPosition);
  return textRootFromGlyph.transformBox(cell);
}

}  // namespace donner::svg
