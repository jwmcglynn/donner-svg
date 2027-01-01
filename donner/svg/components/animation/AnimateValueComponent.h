#pragma once
/// @file

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/svg/components/animation/AnimationInterpolation.h"

namespace donner::svg::components {

/// Whether an empty string is a value of \p attribute, rather than the absence of a value.
inline bool AcceptsEmptyAnimationValue(std::string_view attribute) {
  return attribute == "href" || attribute == "xlink:href" || attribute == "result" ||
         attribute == "d" || attribute == "gradientTransform" || attribute == "patternTransform";
}

/**
 * Component storing `<animate>`-specific value data.
 *
 * Values can be specified via `from`/`to`/`by` pairs or a `values` list.
 * The `values` list takes precedence when present.
 */
struct AnimateValueComponent : AnimationInterpolation {
  /// The `attributeName` identifying which attribute to animate. It is `xlink:href` for `href` in
  /// the XLink namespace, whatever its prefix.
  std::string attributeName;

  /// Optional `href` pointing to the target element. If absent, targets the parent element.
  std::optional<std::string> href;

  /// The `from` value (start of interpolation).
  std::optional<std::string> from;

  /// The `to` value (end of interpolation).
  std::optional<std::string> to;

  /// The `by` value (offset from start).
  std::optional<std::string> by;

  /// The `values` list (semicolon-separated keyframes). Takes precedence over from/to/by. An item
  /// that is empty in the attribute stays in the list, except the last one.
  std::vector<std::string> values;
};

}  // namespace donner::svg::components
