#include "donner/svg/parser/ViewBoxParser.h"

#include <array>
#include <cstddef>
#include <limits>

#include "donner/base/StringUtils.h"
#include "donner/svg/parser/CssAttributeText.h"
#include "donner/svg/parser/CssNumberParser.h"

namespace donner::svg::parser {

namespace {

/// Implementation class for \ref ViewBoxParser.
class ViewBoxParserImpl : public CssNumberListParserBase {
public:
  /// Construct with the attribute value, and its text without comments.
  ViewBoxParserImpl(std::string_view value, std::string_view text)
      : CssNumberListParserBase(value, text) {}

  /// Parse the viewBox string.
  ParseResult<std::array<double, 4>> parse() {
    skipWhitespace();
    std::array<double, 4> numbers{};
    for (std::size_t i = 0; i < numbers.size(); ++i) {
      if (i != 0) {
        skipCommaWhitespace();
      }
      // SPEC: SVG 2, section 8.6 (The viewBox attribute): a negative width or height is an error.
      // CSS Values 4, section 10.12 (Range Checking): a math function is clamped to 0.
      auto number = readCssNumber(/*minClamp=*/i < 2 ? std::numeric_limits<double>::lowest() : 0.0);
      if (number.hasError()) {
        return std::move(number.error());
      }
      numbers[i] = number.result();
    }

    if (numbers[2] < 0.0 || numbers[3] < 0.0) {
      ParseDiagnostic err;
      err.reason = "Width and height should be positive";
      return err;
    }

    if (!StringUtils::TrimCssWhitespace(remaining_).empty()) {
      ParseDiagnostic err;
      err.reason = "Expected end of string";
      err.range = currentRange(0, 1);
      return err;
    }

    return numbers;
  }
};

}  // namespace

ParseResult<std::array<double, 4>> ViewBoxParser::ParseNumbers(std::string_view str) {
  const CssAttributeText css(str);
  ViewBoxParserImpl parser(str, css.text());
  return parser.parse();
}

ParseResult<Box2d> ViewBoxParser::Parse(std::string_view str) {
  return ParseNumbers(str).map<Box2d>([](const std::array<double, 4>& numbers) {
    const Vector2d topLeft(numbers[0], numbers[1]);
    return Box2d(topLeft, topLeft + Vector2d(numbers[2], numbers[3]));
  });
}

}  // namespace donner::svg::parser
