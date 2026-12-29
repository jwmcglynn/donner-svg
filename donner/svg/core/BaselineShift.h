#pragma once
/**
 * @file BaselineShift.h
 *
 * Defines \ref donner::svg::BaselineShift and \ref donner::svg::BaselineShiftKeyword for the CSS
 * `baseline-shift` property.
 */

#include <cstdint>
#include <ostream>
#include <utility>

#include "donner/base/Length.h"
#include "donner/base/Utils.h"

namespace donner::svg {

/// Keyword classification for the CSS `baseline-shift` property.
enum class BaselineShiftKeyword : uint8_t {
  Length,  ///< Explicit length, percentage, or `baseline` (zero shift).
  Sub,     ///< Subscript offset (`sub`).
  Super,   ///< Superscript offset (`super`).
  Top,     ///< Line-relative shift aligning line-over edge with line box (`top`).
  Center,  ///< Line-relative shift centering within the line box (`center`).
  Bottom,  ///< Line-relative shift aligning line-under edge with line box (`bottom`).
};

/// Print a \ref BaselineShiftKeyword for diagnostics.
inline std::ostream& operator<<(std::ostream& os, BaselineShiftKeyword keyword) {
  switch (keyword) {
    case BaselineShiftKeyword::Length: return os << "length";
    case BaselineShiftKeyword::Sub: return os << "sub";
    case BaselineShiftKeyword::Super: return os << "super";
    case BaselineShiftKeyword::Top: return os << "top";
    case BaselineShiftKeyword::Center: return os << "center";
    case BaselineShiftKeyword::Bottom: return os << "bottom";
  }
  UTILS_UNREACHABLE();  // LCOV_EXCL_LINE
}

/**
 * Parsed value of the CSS `baseline-shift` property.
 *
 * For \ref BaselineShiftKeyword::Length, \ref length holds the explicit shift (percentages are
 * stored in em units). For \ref BaselineShiftKeyword::Sub and \ref BaselineShiftKeyword::Super,
 * \ref length holds the em fallback used when font OS/2 metrics are unavailable. For line-relative
 * keywords (\ref BaselineShiftKeyword::Top, \ref BaselineShiftKeyword::Center,
 * \ref BaselineShiftKeyword::Bottom), the shift is resolved against the enclosing line box.
 */
struct BaselineShift {
  BaselineShiftKeyword keyword = BaselineShiftKeyword::Length;
  Lengthd length = Lengthd(0, Lengthd::Unit::None);

  BaselineShift() = default;
  BaselineShift(BaselineShiftKeyword keywordValue, Lengthd lengthValue)
      : keyword(keywordValue), length(std::move(lengthValue)) {}
  explicit BaselineShift(Lengthd lengthValue)
      : keyword(BaselineShiftKeyword::Length), length(std::move(lengthValue)) {}

  /// Construct a `baseline-shift: sub` value with the standard em fallback.
  static BaselineShift Sub() {
    return BaselineShift(BaselineShiftKeyword::Sub, Lengthd(-0.33, Lengthd::Unit::Em));
  }

  /// Construct a `baseline-shift: super` value with the standard em fallback.
  static BaselineShift Super() {
    return BaselineShift(BaselineShiftKeyword::Super, Lengthd(0.4, Lengthd::Unit::Em));
  }

  /// Construct a `baseline-shift: top` value.
  static BaselineShift Top() {
    return BaselineShift(BaselineShiftKeyword::Top, Lengthd(0, Lengthd::Unit::None));
  }

  /// Construct a `baseline-shift: center` value.
  static BaselineShift Center() {
    return BaselineShift(BaselineShiftKeyword::Center, Lengthd(0, Lengthd::Unit::None));
  }

  /// Construct a `baseline-shift: bottom` value.
  static BaselineShift Bottom() {
    return BaselineShift(BaselineShiftKeyword::Bottom, Lengthd(0, Lengthd::Unit::None));
  }

  bool operator==(const BaselineShift&) const = default;
};

/// Print a \ref BaselineShift value in CSS syntax.
inline std::ostream& operator<<(std::ostream& os, const BaselineShift& shift) {
  switch (shift.keyword) {
    case BaselineShiftKeyword::Length: return os << shift.length;
    case BaselineShiftKeyword::Sub: return os << "sub";
    case BaselineShiftKeyword::Super: return os << "super";
    case BaselineShiftKeyword::Top: return os << "top";
    case BaselineShiftKeyword::Center: return os << "center";
    case BaselineShiftKeyword::Bottom: return os << "bottom";
  }
  UTILS_UNREACHABLE();  // LCOV_EXCL_LINE
}

}  // namespace donner::svg
