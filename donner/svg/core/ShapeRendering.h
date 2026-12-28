#pragma once
/// @file

#include <cstdint>
#include <ostream>

namespace donner::svg {

/**
 * Values of the inherited SVG `shape-rendering` property.
 *
 * `crispEdges` and `optimizeSpeed` turn off antialiasing of the shape: a pixel is painted when its
 * center is inside. The hint covers the fill and stroke of the shape it is on. Text ignores it, and
 * so do clips, whose edges keep their coverage on a crisp shape.
 *
 * @see https://www.w3.org/TR/SVG2/painting.html#ShapeRenderingProperty
 */
enum class ShapeRendering : std::uint8_t {
  /// Balance speed, crisp edges and geometric precision, favoring precision. Antialiased.
  Auto,
  /// Prefer speed over geometric precision. Not antialiased.
  OptimizeSpeed,
  /// Prefer contrast at edges over speed and geometric precision. Not antialiased.
  CrispEdges,
  /// Prefer geometric precision over speed and crisp edges. Antialiased.
  GeometricPrecision,
  /// Initial value.
  Default = Auto,
};

/// Returns whether shapes with \p value are antialiased.
/// @param value Hint of the shape.
constexpr bool ShapeRenderingUsesAntialias(ShapeRendering value) {
  return value == ShapeRendering::Auto || value == ShapeRendering::GeometricPrecision;
}

/// Prints a shape rendering hint.
/// @param os Output stream.
/// @param value Value to print.
/// @return The output stream.
inline std::ostream& operator<<(std::ostream& os, ShapeRendering value) {
  switch (value) {
    case ShapeRendering::Auto: return os << "auto";
    case ShapeRendering::OptimizeSpeed: return os << "optimizeSpeed";
    case ShapeRendering::CrispEdges: return os << "crispEdges";
    case ShapeRendering::GeometricPrecision: return os << "geometricPrecision";
  }
  return os << "ShapeRendering(" << static_cast<int>(value) << ")";
}

}  // namespace donner::svg
