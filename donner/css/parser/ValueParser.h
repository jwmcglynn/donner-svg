#pragma once
/// @file

#include <optional>
#include <string_view>
#include <vector>

#include "donner/css/ComponentValue.h"

namespace donner::css::parser {

/**
 * Parse a CSS value, per https://www.w3.org/TR/css-syntax-3/#parse-list-of-component-values. This
 * is used when parsing CSS-like attributes within XML/HTML, such as SVG presentation attributes.
 */
class ValueParser {
public:
  /**
   * Parse a CSS value, per https://www.w3.org/TR/css-syntax-3/#parse-list-of-component-values. This
   * is used when parsing CSS-like attributes within XML/HTML, such as SVG presentation attributes.
   *
   * For example, in SVG the following provide the same style:
   * ```xml
   * <circle r="10" style="fill:red" />
   * ```
   *
   * and:
   * ```xml
   * <circle r="10" fill="red" />
   * ```
   *
   * This function would parse the string "red" and return a list of component values representing
   * the value.
   *
   * @param str Input value string.
   * @return Parsed value as a list of component values.
   */
  static std::vector<ComponentValue> Parse(std::string_view str);

  /**
   * Like \ref Parse, but with the limits for nesting and length that one rule of a style sheet has.
   *
   * @param str Input value string.
   * @return Parsed value, or std::nullopt if it is over a limit. \ref Parse returns only a part of
   *   the value then.
   */
  static std::optional<std::vector<ComponentValue>> ParseWithinLimits(std::string_view str);

  /**
   * Parse a single `<resolution>` dimension in `x`, `dppx`, `dpi` or `dpcm`, per
   * https://www.w3.org/TR/css-values-4/#resolution. Math functions are not supported.
   *
   * @param component Component value to parse.
   * @return Finite resolution in dots per `px` unit (`dppx`), or `std::nullopt` if \p component is
   *   not a resolution. Negative values are out of range for a `<resolution>`, but are returned so
   *   that the caller can decide what they mean.
   */
  static std::optional<double> ParseResolution(const ComponentValue& component);
};

}  // namespace donner::css::parser
