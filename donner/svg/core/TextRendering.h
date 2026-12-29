#pragma once
/// @file

#include <cstdint>
#include <ostream>

namespace donner::svg {

/**
 * Values of the inherited SVG `text-rendering` property.
 *
 * No value changes how text is drawn. The renderers always shape text in full and draw it from
 * antialiased, unhinted outlines, which is what `geometricPrecision` asks for and the other values
 * allow.
 *
 * @see https://www.w3.org/TR/SVG2/painting.html#TextRenderingProperty
 */
enum class TextRendering : std::uint8_t {
  /// Balance speed, legibility and geometric precision, favoring legibility.
  Auto,
  /// Prefer speed over legibility and geometric precision.
  OptimizeSpeed,
  /// Prefer legibility over speed and geometric precision.
  OptimizeLegibility,
  /// Prefer geometric precision over legibility and speed.
  GeometricPrecision,
  /// Initial value.
  Default = Auto,
};

/// Prints a text rendering hint.
/// @param os Output stream.
/// @param value Value to print.
/// @return The output stream.
inline std::ostream& operator<<(std::ostream& os, TextRendering value) {
  switch (value) {
    case TextRendering::Auto: return os << "auto";
    case TextRendering::OptimizeSpeed: return os << "optimizeSpeed";
    case TextRendering::OptimizeLegibility: return os << "optimizeLegibility";
    case TextRendering::GeometricPrecision: return os << "geometricPrecision";
  }
  return os << "TextRendering(" << static_cast<int>(value) << ")";
}

}  // namespace donner::svg
