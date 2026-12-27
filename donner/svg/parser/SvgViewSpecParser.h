#pragma once
/// @file

#include <string_view>

#include "donner/base/ParseResult.h"
#include "donner/svg/core/SvgViewSpec.h"

namespace donner::svg::parser {

/**
 * Parse an SVG `svgView(...)` fragment identifier (without the leading `#`).
 *
 * Supported parameters:
 * - `viewBox(...)` parsed with \ref ViewBoxParser.
 * - `preserveAspectRatio(...)` parsed with \ref PreserveAspectRatioParser.
 * - `transform(...)` parsed with \ref TransformParser (must be non-empty).
 *
 * Duplicate, empty, or unsupported parameters (including removed/deferred parameters such as
 * `viewTarget` and `zoomAndPan`) are rejected so invalid specifications fail as a whole.
 *
 * @see https://www.w3.org/TR/SVG2/linking.html#SVGFragmentIdentifiers
 */
class SvgViewSpecParser {
public:
  /**
   * Parse an `svgView(...)` fragment string without its leading `#`.
   *
   * @param str Fragment string, e.g. `svgView(viewBox(0,0,100,100);preserveAspectRatio(none))`.
   * @return Parsed \ref SvgViewSpec, or a \ref ParseDiagnostic error.
   */
  static ParseResult<SvgViewSpec> Parse(std::string_view str);
};

}  // namespace donner::svg::parser
