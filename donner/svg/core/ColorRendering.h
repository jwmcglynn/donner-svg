#pragma once
/// @file

#include <cstdint>
#include <ostream>

namespace donner::svg {

/**
 * Values of the inherited SVG 1.1 `color-rendering` property, which SVG 2 no longer defines.
 *
 * `auto` and `optimizeQuality` request accurate color conversion and `optimizeSpeed` a fast one.
 * The renderers have one conversion, the accurate one, and use it for every value.
 *
 * @see https://www.w3.org/TR/SVG11/painting.html#ColorRenderingProperty
 */
enum class ColorRendering : std::uint8_t {
  /// Let the renderer choose; it converts accurately.
  Auto,
  /// Prefer speed over accuracy.
  OptimizeSpeed,
  /// Prefer accuracy over speed.
  OptimizeQuality,
  /// Initial value.
  Default = Auto,
};

/// Prints a color rendering hint.
/// @param os Output stream.
/// @param value Value to print.
/// @return The output stream.
inline std::ostream& operator<<(std::ostream& os, ColorRendering value) {
  switch (value) {
    case ColorRendering::Auto: return os << "auto";
    case ColorRendering::OptimizeSpeed: return os << "optimizeSpeed";
    case ColorRendering::OptimizeQuality: return os << "optimizeQuality";
  }
  return os << "ColorRendering(" << static_cast<int>(value) << ")";
}

}  // namespace donner::svg
