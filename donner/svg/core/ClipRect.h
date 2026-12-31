#pragma once
/// @file

#include <optional>
#include <ostream>

#include "donner/base/Length.h"

namespace donner::svg {

/**
 * Parsed value for the CSS `clip` property (`auto | rect(<top>, <right>, <bottom>, <left>)`).
 *
 * Each side is `std::nullopt` for `auto`, or a finite `<length>` (percentages are rejected per
 * CSS Masking 1 section 8 / CSS 2.1 section 11.1.2).
 */
struct ClipRect {
  bool isAuto = true;             //!< True when the property is `auto`.
  std::optional<Lengthd> top;     //!< Top offset, or `std::nullopt` for `auto`.
  std::optional<Lengthd> right;   //!< Right offset, or `std::nullopt` for `auto`.
  std::optional<Lengthd> bottom;  //!< Bottom offset, or `std::nullopt` for `auto`.
  std::optional<Lengthd> left;    //!< Left offset, or `std::nullopt` for `auto`.

  /// Equality comparison.
  bool operator==(const ClipRect& other) const = default;
};

/// Writes the CSS representation of \p rect.
inline std::ostream& operator<<(std::ostream& os, const ClipRect& rect) {
  if (rect.isAuto) {
    return os << "auto";
  }
  const auto writeSide = [&](const std::optional<Lengthd>& side) {
    if (side) {
      os << *side;
    } else {
      os << "auto";
    }
  };
  os << "rect(";
  writeSide(rect.top);
  os << ", ";
  writeSide(rect.right);
  os << ", ";
  writeSide(rect.bottom);
  os << ", ";
  writeSide(rect.left);
  return os << ')';
}

}  // namespace donner::svg
