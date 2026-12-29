#pragma once
/**
 * @file FontStyle.h
 *
 * Defines \ref donner::svg::FontStyle and \ref donner::svg::FontStyleValue for the `font-style` CSS
 * property.
 */

#include <cstdint>
#include <ostream>

#include "donner/base/FormatNumber.h"
#include "donner/base/Utils.h"

namespace donner::svg {

/**
 * The parsed result of the `font-style` property.
 *
 * @see https://www.w3.org/TR/css-fonts-4/#font-style-prop
 */
enum class FontStyle : uint8_t {
  Normal,   ///< [DEFAULT] Normal (upright) style.
  Italic,   ///< Italic style, uses a specifically designed italic face if available.
  Oblique,  ///< Oblique style, a slanted version of the normal face.
};

/**
 * Ostream output operator for \ref FontStyle enum, outputs the CSS value.
 */
inline std::ostream& operator<<(std::ostream& os, FontStyle value) {
  switch (value) {
    case FontStyle::Normal: return os << "normal";
    case FontStyle::Italic: return os << "italic";
    case FontStyle::Oblique: return os << "oblique";
  }

  UTILS_UNREACHABLE();  // LCOV_EXCL_LINE
}

/**
 * A computed `font-style` value: the keyword and, for `oblique`, its slant angle.
 *
 * `oblique 0deg` is stored as `normal`, which stands for the same slant.
 */
struct FontStyleValue {
  /// Slant of `oblique` without an angle, in degrees.
  static constexpr double kDefaultObliqueAngleDeg = 14.0;

  FontStyle style = FontStyle::Normal;  ///< Keyword.
  /// Slant in degrees from -90 to 90, positive clockwise. Zero unless \ref style is
  /// \ref FontStyle::Oblique.
  double obliqueAngleDeg = 0.0;

  /// Constructs `normal`.
  constexpr FontStyleValue() = default;

  /**
   * Constructs the value of a keyword without an angle.
   *
   * @param style Keyword.
   */
  /* implicit */ constexpr FontStyleValue(FontStyle style)
      : style(style),
        obliqueAngleDeg(style == FontStyle::Oblique ? kDefaultObliqueAngleDeg : 0.0) {}

  /**
   * Returns the value of `oblique <angle>`.
   *
   * @param angleDeg Slant in degrees from -90 to 90, positive clockwise.
   */
  static constexpr FontStyleValue ObliqueAngle(double angleDeg) {
    FontStyleValue result;
    if (angleDeg != 0.0) {
      result.style = FontStyle::Oblique;
      result.obliqueAngleDeg = angleDeg;
    }
    return result;
  }

  /**
   * Returns the style to ask a font family for.
   *
   * Font faces are known as normal, italic or oblique, without an angle, and an oblique face counts
   * as slanted clockwise. A counterclockwise slant therefore prefers the normal face.
   *
   * @see https://www.w3.org/TR/css-fonts-4/#font-style-matching
   */
  constexpr FontStyle faceStyle() const {
    return obliqueAngleDeg < 0.0 ? FontStyle::Normal : style;
  }

  /// Equality comparison.
  bool operator==(const FontStyleValue& other) const = default;
};

/**
 * Ostream output operator for \ref FontStyleValue, outputs the CSS value. The default angle is left
 * out.
 */
inline std::ostream& operator<<(std::ostream& os, const FontStyleValue& value) {
  os << value.style;
  if (value.style == FontStyle::Oblique &&
      value.obliqueAngleDeg != FontStyleValue::kDefaultObliqueAngleDeg) {
    os << " " << donner::detail::FormatNumberForSVG(value.obliqueAngleDeg) << "deg";
  }
  return os;
}

}  // namespace donner::svg
