#include "donner/css/CSS.h"

#include "donner/css/parser/ConditionParser.h"
#include "donner/css/parser/DeclarationListParser.h"
#include "donner/css/parser/SelectorParser.h"
#include "donner/css/parser/StylesheetParser.h"
#include "donner/css/parser/ValueParser.h"

namespace donner::css {

Stylesheet CSS::ParseStylesheet(std::string_view str, ParseWarningSink& warningSink) {
  return parser::StylesheetParser::Parse(str, warningSink);
}

std::vector<Declaration> CSS::ParseStyleAttribute(std::string_view str) {
  return parser::DeclarationListParser::ParseOnlyDeclarations(str);
}

std::optional<Selector> CSS::ParseSelector(std::string_view str) {
  if (auto maybeSelector = parser::SelectorParser::Parse(str); maybeSelector.hasResult()) {
    return std::move(maybeSelector.result());
  } else {
    return std::nullopt;
  }
}

std::optional<std::vector<ComponentValue>> CSS::ParseValue(std::string_view str) {
  return parser::ValueParser::ParseWithinLimits(str);
}

std::optional<bool> CSS::EvaluateSupportsCondition(
    std::string_view condition, bool (*supportsDeclaration)(const Declaration& declaration)) {
  return parser::EvaluateSupportsCondition(condition, supportsDeclaration);
}

}  // namespace donner::css
