#pragma once
/// @file

#include <cstdint>
#include <ostream>

#include "donner/svg/core/Direction.h"
#include "donner/svg/core/WritingMode.h"

namespace donner::svg {

/// CSS `text-orientation` values used in vertical writing modes.
enum class TextOrientation : uint8_t {
  Mixed,
  Upright,
  Sideways,
};

/// Whether a box with \p orientation sets every character upright in \p mode. The property has no
/// effect in horizontal and `sideways-*` modes.
inline bool SetsCharactersUpright(WritingMode mode, TextOrientation orientation) {
  return isVertical(mode) && !isSidewaysWritingMode(mode) &&
         orientation == TextOrientation::Upright;
}

/**
 * The used value of `direction`. A box that sets its characters upright is left to right, whatever
 * its computed `direction`.
 *
 * @param direction Computed `direction`.
 * @param mode Writing mode of the text.
 * @param orientation Computed `text-orientation` of the same box.
 * @see https://www.w3.org/TR/css-writing-modes-4/#valdef-text-orientation-upright
 */
inline Direction UsedDirection(Direction direction, WritingMode mode, TextOrientation orientation) {
  return SetsCharactersUpright(mode, orientation) ? Direction::Ltr : direction;
}

/// Writes the CSS keyword for p value.
inline std::ostream& operator<<(std::ostream& os, TextOrientation value) {
  switch (value) {
    case TextOrientation::Mixed: return os << "mixed";
    case TextOrientation::Upright: return os << "upright";
    case TextOrientation::Sideways: return os << "sideways";
  }
  return os;
}

}  // namespace donner::svg
