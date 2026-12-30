#pragma once
/// @file

#include <optional>

#include "donner/svg/components/text/ComputedTextComponent.h"

namespace donner::svg {

/**
 * Drops the per-character positioning that auto-wrapped text ignores.
 *
 * In text with a wrapping area, the `x` and `y` of the first rendered character define the initial
 * current text position. Every other `x` and `y`, and all `dx`, `dy` and `rotate` values, are
 * ignored, so a document can carry line positions for renderers that do not wrap. Spans on a path
 * are laid out as one line of preformatted text and keep their positioning.
 *
 * @param text Computed text whose root has a positive `inline-size`.
 * @return A copy without the ignored values and without the chunk starts they caused, or
 *   `std::nullopt` when \p text has nothing to ignore. The spans keep their order and count.
 * @see https://www.w3.org/TR/SVG2/text.html#TSpanNotes
 */
std::optional<components::ComputedTextComponent> WithoutIgnoredPositions(
    const components::ComputedTextComponent& text);

}  // namespace donner::svg
