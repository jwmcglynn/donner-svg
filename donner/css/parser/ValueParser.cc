#include "donner/css/parser/ValueParser.h"

#include <algorithm>
#include <limits>

#include "donner/css/parser/details/ComponentValueParser.h"
#include "donner/css/parser/details/Tokenizer.h"

namespace donner::css::parser {

std::vector<ComponentValue> ValueParser::Parse(std::string_view str) {
  details::Tokenizer tokenizer(str);
  return details::parseListOfComponentValues(tokenizer,
                                             details::WhitespaceHandling::TrimLeadingAndTrailing);
}

std::optional<double> ValueParser::ParseResolution(const ComponentValue& component) {
  const auto* dimension = component.tryGetToken<Token::Dimension>();
  if (!dimension) {
    return std::nullopt;
  }
  const RcString& unit = dimension->suffixString;
  if (unit.equalsLowercase("dppx") || unit.equalsLowercase("x")) {
    return dimension->value;
  } else if (unit.equalsLowercase("dpi")) {
    return dimension->value / 96.0;
  } else if (unit.equalsLowercase("dpcm")) {
    // INVARIANT: The result is finite. The product overflows for values near the largest double.
    return std::clamp(dimension->value * 2.54 / 96.0, std::numeric_limits<double>::lowest(),
                      std::numeric_limits<double>::max());
  }
  return std::nullopt;
}

}  // namespace donner::css::parser
