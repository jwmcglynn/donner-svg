#include "donner/svg/properties/PropertySerialization.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/CompileTimeMap.h"
#include "donner/base/StringUtils.h"
#include "donner/css/Color.h"
#include "donner/css/Serialize.h"
#include "donner/css/parser/ColorParser.h"
#include "donner/css/parser/CssMathParser.h"
#include "donner/css/parser/ValueParser.h"
#include "donner/svg/core/Display.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::svg {

namespace {

/// How the parts of a value get their canonical text. Every rule writes URLs with quotes. Every
/// rule except \c Url writes keywords and units in lowercase. A length that `calc()` gives without
/// relative units becomes its result.
enum class TextRule {
  Url,             ///< Nothing but a URL changes.
  Keyword,         ///< Nothing else changes.
  Length,          ///< Zero gets the unit `px`.
  Size,            ///< Every number gets the unit `px`.
  LengthOrNumber,  ///< Numbers stay.
  Opacity,         ///< A percentage becomes a number.
  Color,           ///< Functions and hex colors become `rgb()` or `rgba()`.
  Dashes,          ///< Commas separate the values.
  Clip,            ///< Commas separate the sides of `rect()`, and zero gets the unit `px`.
  PaintOrder,      ///< Keywords that follow from the others are left out.
  Display,         ///< The shortest keywords for the same value.
};

std::uint64_t& ComponentReads() {
  thread_local std::uint64_t reads = 0;
  return reads;
}

std::optional<TextRule> RuleOf(std::string_view name) {
  static constexpr auto kRules =
      makeCompileTimeMap(std::to_array<std::pair<std::string_view, TextRule>>({
          {"background-color", TextRule::Color},
          {"clip", TextRule::Clip},
          {"color", TextRule::Color},
          {"cx", TextRule::Length},
          {"cy", TextRule::Length},
          {"display", TextRule::Display},
          {"fill", TextRule::Color},
          {"fill-opacity", TextRule::Opacity},
          {"flood-color", TextRule::Color},
          {"flood-opacity", TextRule::Opacity},
          {"height", TextRule::Size},
          {"inline-size", TextRule::Length},
          {"lighting-color", TextRule::Color},
          {"opacity", TextRule::Opacity},
          {"paint-order", TextRule::PaintOrder},
          {"path-length", TextRule::Length},
          {"r", TextRule::Length},
          {"rx", TextRule::Length},
          {"ry", TextRule::Length},
          {"stop-color", TextRule::Color},
          {"stop-opacity", TextRule::Opacity},
          {"stroke", TextRule::Color},
          {"stroke-dasharray", TextRule::Dashes},
          {"stroke-dashoffset", TextRule::LengthOrNumber},
          {"stroke-opacity", TextRule::Opacity},
          {"stroke-width", TextRule::LengthOrNumber},
          {"text-decoration-color", TextRule::Color},
          {"text-emphasis-color", TextRule::Color},
          {"text-underline-offset", TextRule::Length},
          {"width", TextRule::Size},
          {"x", TextRule::Length},
          {"y", TextRule::Length},
      }));
  if (const TextRule* rule = kRules.find(name)) {
    return *rule;
  }
  if (!PropertyRegistry::keywordValues(name).empty()) {
    return TextRule::Keyword;
  }
  return PropertyRegistry::isSupportedPropertyName(name) ? std::optional(TextRule::Url)
                                                         : std::nullopt;
}

css::ComponentValue ComponentFrom(std::string_view text) {
  return css::parser::ValueParser::Parse(text).front();
}

/// The shortest decimal number that gives the 8-bit channel \p alpha.
double AlphaNumber(std::uint8_t alpha) {
  // SPEC: CSS Color 4, section 16.1.1 (Serializing legacy alpha values): two decimals if they give
  // the same 8-bit value, otherwise three.
  const double twoDecimals = std::round(alpha / 2.55) / 100.0;
  return css::RoundToChannel(twoDecimals * 255.0) == alpha ? twoDecimals
                                                           : std::round(alpha / 0.255) / 1000.0;
}

/// Whether \p value is a color that has a text with `rgb()` or `rgba()`.
bool IsSrgbColor(const css::ComponentValue& value) {
  if (!value.is<css::Function>()) {
    return value.isToken<css::Token::Hash>();
  }
  const auto& function = value.get<css::Function>();
  constexpr std::string_view kNames[] = {"rgb", "rgba", "hsl", "hsla", "hwb"};
  // SPEC: CSS Color 4, section 16.2: a missing component, `none`, must not become zero.
  return std::ranges::any_of(
             kNames, [&](std::string_view name) { return function.name.equalsLowercase(name); }) &&
         std::ranges::none_of(function.values, [](const css::ComponentValue& argument) {
           return argument.isToken<css::Token::Ident>();
         });
}

css::ComponentValue CanonicalColor(const css::ComponentValue& value) {
  if (!IsSrgbColor(value)) {
    return value;
  }
  // SPEC: CSS Color 4, section 16.2 (Serializing sRGB values). CSSOM still says that a color keeps
  // its original text, but browsers follow CSS Color.
  const auto color = css::parser::ColorParser::Parse(std::span(&value, 1));
  if (color.hasError() || !color.result().hasRGBA()) {
    return value;
  }
  return ComponentFrom(SerializeColor(color.result().rgba()));
}

/// Whether \p number is so large that its rounded text can be infinity.
bool IsTooLarge(double number) {
  return !(std::abs(number) < std::numeric_limits<double>::max() / 2.0);
}

/// The number in a number, dimension or percentage.
std::optional<double> NumberIn(const css::ComponentValue& value) {
  if (const auto* dimension = value.tryGetToken<css::Token::Dimension>()) {
    return dimension->value;
  }
  if (const auto* percentage = value.tryGetToken<css::Token::Percentage>()) {
    return percentage->value;
  }
  const auto* number = value.tryGetToken<css::Token::Number>();
  return number ? std::optional(number->value) : std::nullopt;
}

css::ComponentValue CanonicalDimension(const css::Token::Dimension& dimension) {
  if (dimension.suffixUnit) {
    return ComponentFrom(SerializeLength(Lengthd(dimension.value, *dimension.suffixUnit)));
  }
  css::Token::Dimension result = dimension;
  result.valueString = RcString(SerializeNumber(dimension.value));
  result.suffixString = RcString(StringUtils::ToLowerAscii(dimension.suffixString));
  return css::ComponentValue(css::Token(std::move(result), 0));
}

/// \p value with its number as written. A size without a unit gets the unit `px`.
css::ComponentValue WithWrittenNumber(TextRule rule, const css::ComponentValue& value) {
  const auto* number = value.tryGetToken<css::Token::Number>();
  if (rule != TextRule::Size || number == nullptr) {
    return value;
  }
  return css::ComponentValue(
      css::Token(css::Token::Dimension(number->value, "px", Lengthd::Unit::Px, number->valueString,
                                       number->type),
                 0));
}

/// The canonical form of \p value, which has the number \p number.
css::ComponentValue CanonicalNumeric(TextRule rule, const css::ComponentValue& value,
                                     double number) {
  if (IsTooLarge(number)) {
    return WithWrittenNumber(rule, value);
  }
  if (const auto* dimension = value.tryGetToken<css::Token::Dimension>()) {
    return CanonicalDimension(*dimension);
  }
  if (value.isToken<css::Token::Percentage>()) {
    return ComponentFrom(rule == TextRule::Opacity
                             ? SerializeNumber(number / 100.0)
                             : SerializeLength(Lengthd(number, Lengthd::Unit::Percent)));
  }
  const bool isPixels = rule == TextRule::Size || (rule == TextRule::Length && number == 0.0);
  return ComponentFrom(isPixels ? SerializeLength(Lengthd(number, Lengthd::Unit::Px))
                                : SerializeNumber(number));
}

bool HasLengths(TextRule rule) {
  return rule == TextRule::Length || rule == TextRule::Size || rule == TextRule::LengthOrNumber ||
         rule == TextRule::Dashes;
}

css::ComponentValue CanonicalMath(const css::ComponentValue& value) {
  const auto length = css::parser::ParseMathLength(value, /*allowPercentage=*/true,
                                                   /*allowNumber=*/true);
  if (length.hasError() || length.result().hasMathExpr()) {
    return value;
  }
  // INVARIANT: The parser gives the largest number for infinity, which must not become the text.
  if (IsTooLarge(length.result().value)) {
    return value;
  }
  return ComponentFrom("calc(" + SerializeLength(length.result()) + ")");
}

/// The canonical form of \p value if it is a URL: the function `url()` with a string.
std::optional<css::ComponentValue> CanonicalUrl(const css::ComponentValue& value) {
  css::Function result("url", FileOffset::Offset(0));
  if (const auto* url = value.tryGetToken<css::Token::Url>()) {
    result.values.emplace_back(css::Token(css::Token::String(url->value), 0));
    return css::ComponentValue(std::move(result));
  }
  if (!value.is<css::Function>() || !value.get<css::Function>().name.equalsLowercase("url")) {
    return std::nullopt;
  }
  result.values = value.get<css::Function>().values;
  std::erase_if(result.values, [](const css::ComponentValue& argument) {
    return argument.isToken<css::Token::Whitespace>();
  });
  return css::ComponentValue(std::move(result));
}

css::ComponentValue CanonicalComponent(TextRule rule, const css::ComponentValue& value) {
  ++ComponentReads();
  // SPEC: CSSOM, "serialize a URL": `url("` and the escaped text of a string.
  if (auto url = CanonicalUrl(value)) {
    return std::move(*url);
  }
  if (rule == TextRule::Url) {
    return value;
  }
  if (const auto* ident = value.tryGetToken<css::Token::Ident>()) {
    return css::ComponentValue(
        css::Token(css::Token::Ident(RcString(StringUtils::ToLowerAscii(ident->value))), 0));
  }
  if (const std::optional<double> number = NumberIn(value)) {
    return CanonicalNumeric(rule, value, *number);
  }
  if (HasLengths(rule) && css::parser::IsMathFunction(value)) {
    return CanonicalMath(value);
  }
  return rule == TextRule::Color ? CanonicalColor(value) : value;
}

/// The text of \p values, each in its canonical form.
std::string ComponentsText(TextRule rule, std::span<const css::ComponentValue> values) {
  std::vector<css::ComponentValue> canonical;
  canonical.reserve(values.size());
  for (const css::ComponentValue& value : values) {
    canonical.push_back(CanonicalComponent(rule, value));
  }
  return css::SerializeComponentValues(canonical);
}

/// The text of \p values with commas between them.
std::string ListText(TextRule rule, std::span<const css::ComponentValue> values) {
  std::string text;
  for (const css::ComponentValue& value : values) {
    if (value.isToken<css::Token::Whitespace>() || value.isToken<css::Token::Comma>()) {
      continue;
    }
    const css::ComponentValue canonical = CanonicalComponent(rule, value);
    text += text.empty() ? "" : ", ";
    text += css::SerializeComponentValues(std::span(&canonical, 1));
  }
  return text;
}

/// Whether \p values is `rect()`, the only function that `clip` accepts.
bool IsRect(std::span<const css::ComponentValue> values) {
  return values.size() == 1 && values.front().is<css::Function>() &&
         values.front().get<css::Function>().name.equalsLowercase("rect");
}

/// The text of a `display` declaration. A keyword for all properties, such as `inherit`, stays.
std::string DisplayText(const css::Declaration& declaration) {
  PropertyRegistry parsed;
  parsed.parseProperty(declaration, css::Specificity::StyleAttribute());
  const Display* value = parsed.display.getStoredValue();
  if (value == nullptr) {
    return ComponentsText(TextRule::Display, declaration.values);
  }
  // SPEC: CSS Display 3, section 2: equivalent values have the text of the column "Short display".
  std::ostringstream text;
  text << *value;
  return text.str();
}

}  // namespace

std::string SerializeNumber(double value) {
  // INVARIANT: The sum turns negative zero into zero.
  return std::format("{:.15g}", value + 0.0);
}

std::string SerializeLength(const Lengthd& length) {
  return SerializeNumber(length.value) +
         StringUtils::ToLowerAscii(std::string_view(LengthUnitSuffix(length.unit)));
}

std::string SerializeColor(css::RGBA color) {
  if (color.a == 0xFF) {
    return std::format("rgb({}, {}, {})", color.r, color.g, color.b);
  }
  return std::format("rgba({}, {}, {}, {})", color.r, color.g, color.b,
                     SerializeNumber(AlphaNumber(color.a)));
}

std::string SerializePaintOrder(const PaintOrder& value) {
  if (value.isNormal) {
    return "normal";
  }
  const auto name = [](PaintComponent component) -> std::string {
    return component == PaintComponent::Fill     ? "fill"
           : component == PaintComponent::Stroke ? "stroke"
                                                 : "markers";
  };
  const auto& [first, second, third] = value.order;
  // SPEC: SVG 2, `paint-order`: what is not listed follows in the order fill, stroke, markers.
  return second < third ? name(first) : name(first) + " " + name(second);
}

std::string SerializePropertyValue(const css::Declaration& declaration) {
  const std::optional<TextRule> rule = RuleOf(declaration.name);
  if (!rule || declaration.variableReferences != css::VariableReferences::None) {
    return css::SerializeComponentValues(declaration.values);
  }
  if (rule == TextRule::Dashes) {
    return ListText(*rule, declaration.values);
  }
  if (rule == TextRule::Clip && IsRect(declaration.values)) {
    const auto& rect = declaration.values.front().get<css::Function>();
    return "rect(" + ListText(TextRule::Length, rect.values) + ")";
  }
  if (rule == TextRule::PaintOrder && declaration.values.size() > 1) {
    PropertyRegistry parsed;
    parsed.parseProperty(declaration, css::Specificity::StyleAttribute());
    const PaintOrder* value = parsed.paintOrder.getStoredValue();
    return value ? SerializePaintOrder(*value) : css::SerializeComponentValues(declaration.values);
  }
  if (rule == TextRule::Display) {
    return DisplayText(declaration);
  }
  return ComponentsText(*rule, declaration.values);
}

std::uint64_t PropertySerializationReadsForTesting() {
  return ComponentReads();
}

}  // namespace donner::svg
