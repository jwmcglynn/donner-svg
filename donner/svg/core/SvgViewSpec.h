#pragma once
/// @file

#include <optional>

#include "donner/base/Box.h"
#include "donner/base/Transform.h"
#include "donner/svg/core/PreserveAspectRatio.h"

namespace donner::svg {

/**
 * Parsed overrides from an `#svgView(...)` SVG fragment identifier.
 *
 * Each present field replaces the corresponding attribute on the outermost `<svg>` element when
 * the fragment is applied. Absent fields leave the root element's own attribute in effect.
 *
 * @see https://www.w3.org/TR/SVG2/linking.html#SVGFragmentIdentifiers
 */
struct SvgViewSpec {
  /// Optional `viewBox(...)` override.
  std::optional<Box2d> viewBox;

  /// Optional `preserveAspectRatio(...)` override.
  std::optional<PreserveAspectRatio> preserveAspectRatio;

  /// Optional `transform(...)` override replacing the root `<svg>`'s `unzoomedCanvasFromRoot`
  /// transform.
  std::optional<Transform2d> unzoomedCanvasFromRoot;

  /// Equality operator.
  bool operator==(const SvgViewSpec& other) const = default;
};

}  // namespace donner::svg
