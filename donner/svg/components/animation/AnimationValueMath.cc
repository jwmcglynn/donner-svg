#include "donner/svg/components/animation/AnimationValueMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "donner/base/FormatNumber.h"
#include "donner/base/RcString.h"
#include "donner/base/StringUtils.h"
#include "donner/base/parser/LengthParser.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/css/parser/ColorParser.h"
#include "donner/css/parser/CssMathParser.h"
#include "donner/css/parser/ValueParser.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/parser/AngleParser.h"
#include "donner/svg/parser/CssAttributeText.h"
#include "donner/svg/parser/CssAttributeValue.h"
#include "donner/svg/parser/LengthPercentageParser.h"
#include "donner/svg/parser/ListParser.h"
#include "donner/svg/properties/PropertyParsing.h"

namespace donner::svg::components {

bool IsContextualScalarAttribute(std::string_view attribute) {
  static constexpr std::array<std::string_view, 6> names = {"opacity",        "fill-opacity",
                                                            "stroke-opacity", "stop-opacity",
                                                            "flood-opacity",  "stroke-miterlimit"};
  return std::find(names.begin(), names.end(), attribute) != names.end();
}

bool IsContextualPaintAttribute(std::string_view attribute) {
  return attribute == "color" || attribute == "fill" || attribute == "stroke" ||
         attribute == "stop-color" || attribute == "flood-color" || attribute == "lighting-color" ||
         attribute == "text-decoration-color" || attribute == "text-emphasis-color";
}

bool IsColorAttribute(std::string_view attribute) {
  return IsContextualPaintAttribute(attribute) || attribute == "background-color" ||
         attribute == "text-decoration-color" || attribute == "text-emphasis-color";
}

std::optional<std::string> SerializeAnimationUrl(std::string_view href) {
  if (href.size() > (AnimationResourceBudget::kMaximumOutputBytes - 32) / 4) {
    return std::nullopt;
  }
  std::string result = "url(\"";
  result.reserve(href.size() * 4 + 32);
  constexpr char hex[] = "0123456789abcdef";
  for (const unsigned char character : href) {
    if (character < 32 || character == 127) {
      result += '\\';
      result += hex[character >> 4];
      result += hex[character & 15];
      result += ' ';
    } else {
      if (character == '\\' || character == '"') {
        result += '\\';
      }
      result += static_cast<char>(character);
    }
  }
  result += "\")";
  return result;
}

namespace {

/// Remove white space, and one comma if \p comma is set, from the start of \p input.
/// @return Whether anything was removed.
bool SkipListSpace(std::string_view& input, bool comma) {
  const std::size_t size = input.size();
  input.remove_prefix(std::min(input.find_first_not_of(" \t\n\r\f"), size));
  if (comma && input.starts_with(',')) {
    input.remove_prefix(1);
    SkipListSpace(input, false);
  }
  return input.size() != size;
}

/// Whether \p input starts with a number or a comment. A color, for example, does not.
bool StartsLengthList(std::string_view input) {
  return !input.empty() &&
         std::string_view("+-.0123456789/").find(input.front()) != std::string_view::npos;
}

/// Shortcut for \ref ParseLengthList: reads a list of plain lengths with white space or a comma
/// between them. Any other list, valid or not, returns nullopt and is left to the list parser.
std::optional<std::vector<Lengthd>> ParsePlainLengthList(std::string_view input,
                                                         std::size_t maximumCount,
                                                         bool keepLeading) {
  donner::parser::LengthParser::Options options;
  options.unitOptional = true;
  std::vector<Lengthd> values;
  while (values.size() < maximumCount) {
    const auto parsed = donner::parser::LengthParser::Parse(input, options);
    if (parsed.hasError()) {
      return std::nullopt;
    }
    values.push_back(parsed.result().length);
    input.remove_prefix(parsed.result().consumedChars);
    if (input.empty()) {
      return values;
    }
    if (!SkipListSpace(input, true)) {
      return std::nullopt;
    }
    if (keepLeading && values.size() == maximumCount) {
      return values;
    }
  }
  return std::nullopt;
}

/// Parse one length of a list. A number out of range is clamped when \p clampNumbers is set, and
/// invalid otherwise.
std::optional<Lengthd> ParseListItem(const css::ComponentValue& item, std::string_view text,
                                     bool clampNumbers) {
  if (!item.is<css::Token>() ||
      (!clampNumbers && donner::parser::NumberParser::Parse(text).hasError())) {
    return std::nullopt;
  }
  const auto length = parser::ParseLengthPercentage(item, /*allowUserUnits=*/true);
  return length.hasResult() ? std::optional(length.result()) : std::nullopt;
}

/// Parse at most \p maximumCount lengths; a longer list is cut there when \p keepLeading is set,
/// without reading the rest, and rejected otherwise. See \ref ParseListItem for \p clampNumbers.
std::optional<std::vector<Lengthd>> ParseLengthList(std::string_view input,
                                                    std::size_t maximumCount, bool keepLeading,
                                                    bool clampNumbers) {
  SkipListSpace(input, false);
  if (!StartsLengthList(input)) {
    return std::nullopt;
  }
  if (auto plain = ParsePlainLengthList(input, maximumCount, keepLeading)) {
    return plain;
  }
  std::vector<Lengthd> values;
  bool valid = true;
  const auto error =
      parser::ListParser::Parse(input, [&](const css::ComponentValue& item, std::string_view text) {
        const auto length = ParseListItem(item, text, clampNumbers);
        valid = values.size() < maximumCount && length;
        if (valid) {
          values.push_back(*length);
        }
        return valid && !(keepLeading && values.size() == maximumCount);
      });
  return !error && valid && !values.empty() ? std::optional(std::move(values)) : std::nullopt;
}

}  // namespace

std::optional<std::vector<Lengthd>> ParseAnimationLengths(std::string_view input) {
  return ParseLengthList(input, AnimationResourceBudget::kMaximumNumbersPerValue,
                         /*keepLeading=*/false, /*clampNumbers=*/true);
}

std::optional<std::vector<Lengthd>> ParseAnimationOperandLengths(
    std::string_view input, const AnimationValueContext& context) {
  const std::size_t maximumCount = context.keepLeadingNumbers
                                       ? context.maximumNumbers
                                       : AnimationResourceBudget::kMaximumNumbersPerValue;
  return ParseLengthList(input, maximumCount, context.keepLeadingNumbers,
                         /*clampNumbers=*/context.maximumNumbers == 0);
}

namespace {

/// Record in \p context that \p length needs the metrics of a font, if there are only fallbacks.
void RecordFontMetricUse(const Lengthd& length, const AnimationValueContext& context) {
  if (length.usesFontMetricUnit() && context.usedFallbackFontMetrics != nullptr) {
    *context.usedFallbackFontMetrics = true;
  }
}

}  // namespace

std::optional<Vector2d> ParseAnimationCoordinatePair(std::string_view input,
                                                     const AnimationValueContext& context) {
  const auto lengths =
      ParseLengthList(input, /*maximumCount=*/2, /*keepLeading=*/false, /*clampNumbers=*/false);
  if (!lengths || lengths->size() != 2) {
    return std::nullopt;
  }
  const Lengthd& x = lengths->front();
  const Lengthd& y = lengths->back();
  RecordFontMetricUse(x, context);
  RecordFontMetricUse(y, context);
  const Vector2d point(x.toPixels(context.viewBox, context.fontMetrics, Lengthd::Extent::X),
                       y.toPixels(context.viewBox, context.fontMetrics, Lengthd::Extent::Y));
  return std::isfinite(point.x) && std::isfinite(point.y) ? std::optional(point) : std::nullopt;
}

namespace {

std::optional<double> ParseAnimationAngle(std::string_view input) {
  if (input.size() > AnimationResourceBudget::kMaximumPathValueBytes) {
    return std::nullopt;
  }
  const auto tokens = css::parser::ValueParser::Parse(StringUtils::TrimWhitespace(input));
  if (tokens.size() != 1) {
    return std::nullopt;
  }
  const auto angle =
      parser::ParseAngle(tokens.front(), parser::AngleParseOptions::AllowNumbersInDegrees);
  return angle.hasResult() && std::isfinite(angle.result()) ? std::optional(angle.result())
                                                            : std::nullopt;
}

std::optional<std::string> CombineAngles(std::string_view first, std::string_view second,
                                         double firstWeight, double secondWeight) {
  const auto a = ParseAnimationAngle(first);
  const auto b = ParseAnimationAngle(second);
  if (!a || !b) {
    return std::nullopt;
  }
  const double result = *a * firstWeight + *b * secondWeight;
  if (!std::isfinite(result)) {
    return std::nullopt;
  }
  return donner::detail::FormatNumberForSVG(result) + "rad";
}

}  // namespace

bool ValidAnimationNumericOperand(std::string_view input, const AnimationValueContext& context) {
  if (context.angleValue) {
    return parser::IsKeyword(input, "auto") || parser::IsKeyword(input, "auto-start-reverse") ||
           ParseAnimationAngle(input).has_value();
  }
  if (!context.maximumNumbers) {
    return true;
  }
  input = StringUtils::TrimWhitespace(input);
  const auto values = ParseAnimationOperandLengths(input, context);
  return values && values->size() <= context.maximumNumbers &&
         std::all_of(values->begin(), values->end(), [&](const Lengthd& value) {
           return value.unit == Lengthd::Unit::None ||
                  (context.percentageNumbers && value.unit == Lengthd::Unit::Percent);
         });
}

std::optional<Lengthd> ParseAnimationLength(std::string_view attribute, std::string_view value) {
  if (const auto lengths = ParseAnimationLengths(value); lengths && lengths->size() == 1) {
    return lengths->front();
  }
  if (attribute != "refX" && attribute != "refY") {
    return std::nullopt;
  }
  const bool x = attribute == "refX";
  const RcString keyword = parser::KeywordText(value);
  if (keyword == (x ? "left" : "top")) {
    return Lengthd(0, Lengthd::Unit::Percent);
  }
  if (keyword == "center") {
    return Lengthd(50, Lengthd::Unit::Percent);
  }
  if (keyword == (x ? "right" : "bottom")) {
    return Lengthd(100, Lengthd::Unit::Percent);
  }
  return std::nullopt;
}

namespace {

std::optional<css::RGBA> ParseColor(std::string_view input, const AnimationValueContext& context) {
  if (!context.colorValue || input.size() > AnimationResourceBudget::kMaximumPathValueBytes) {
    return std::nullopt;
  }
  auto parsed = css::parser::ColorParser::ParseString(input);
  if (parsed.hasError()) {
    return std::nullopt;
  }
  const css::Color color = parsed.result().resolveSystemColor(context.colorScheme);
  return color.isCurrentColor() ? context.currentColor : color.asRGBA();
}

double LinearColorChannel(double value) {
  value /= 255;
  return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
}

double EncodedColorChannel(double value) {
  return 255 * (value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1 / 2.4) - 0.055);
}

std::optional<std::string> CombineColors(css::RGBA first, css::RGBA second, double firstWeight,
                                         double secondWeight, bool linearRgb) {
  const auto channel = [firstWeight, secondWeight, linearRgb](uint8_t a, uint8_t b) {
    const double value =
        linearRgb ? EncodedColorChannel(std::clamp(
                        LinearColorChannel(a) * firstWeight + LinearColorChannel(b) * secondWeight,
                        0.0, 1.0))
                  : a * firstWeight + b * secondWeight;
    return static_cast<uint8_t>(std::round(std::clamp(value, 0.0, 255.0)));
  };
  const auto alpha = static_cast<uint8_t>(
      std::round(std::clamp(first.a * firstWeight + second.a * secondWeight, 0.0, 255.0)));
  return css::RGBA(channel(first.r, second.r), channel(first.g, second.g),
                   channel(first.b, second.b), alpha)
      .toHexString();
}

double ResolveAnimationLength(const Lengthd& length, const AnimationValueContext& context,
                              bool offset) {
  RecordFontMetricUse(length, context);
  if (context.percentageNumbers && length.unit == Lengthd::Unit::Percent) {
    return length.value / 100;
  }
  if (context.percentageBasis && length.unit == Lengthd::Unit::Percent) {
    return length.value * *context.percentageBasis / 100;
  }
  if (!context.mappedLengths) {
    return length.toPixels(context.viewBox, context.fontMetrics, context.extent);
  }
  const bool displacement = offset || context.lengthValuesAreOffsets;
  if (length.unit == Lengthd::Unit::None) {
    return length.value * context.unitlessScale + (displacement ? 0 : context.unitlessOrigin);
  }
  const double pixels = length.toPixels(context.viewBox, context.fontMetrics, context.extent);
  return pixels +
         (length.unit == Lengthd::Unit::Percent && !displacement ? context.percentageOrigin : 0);
}

struct SplitCalcLength {
  double px = 0.0;
  double pct = 0.0;
};

std::optional<double> ParseSignedPercentTerm(std::string_view inner) {
  if (inner.empty() || (inner.front() != '+' && inner.front() != '-')) {
    return std::nullopt;
  }
  const double sign = inner.front() == '-' ? -1.0 : 1.0;
  inner = StringUtils::TrimWhitespace(inner.substr(1));
  donner::parser::LengthParser::Options options;
  options.unitOptional = true;
  const auto second = donner::parser::LengthParser::Parse(inner, options);
  if (second.hasError() || !std::isfinite(second.result().length.value)) {
    return std::nullopt;
  }
  const Lengthd term = second.result().length;
  if (term.unit != Lengthd::Unit::Percent ||
      !StringUtils::TrimWhitespace(inner.substr(second.result().consumedChars)).empty()) {
    return std::nullopt;
  }
  return sign * term.value;
}

/// Parse a `calc(<length> +/- <percentage>)` produced by mixed length/percentage interpolation.
std::optional<SplitCalcLength> TryParseCalcPair(std::string_view& input) {
  if (input.size() < 6 ||
      !StringUtils::StartsWith<StringComparison::IgnoreCase>(input, std::string_view("calc("))) {
    return std::nullopt;
  }
  const std::size_t close = input.find(')');
  if (close == std::string_view::npos) {
    return std::nullopt;
  }
  std::string_view inner = StringUtils::TrimWhitespace(input.substr(5, close - 5));
  donner::parser::LengthParser::Options options;
  options.unitOptional = true;
  const auto first = donner::parser::LengthParser::Parse(inner, options);
  if (first.hasError() || !std::isfinite(first.result().length.value) ||
      first.result().length.unit != Lengthd::Unit::Px) {
    return std::nullopt;
  }
  inner = StringUtils::TrimWhitespace(inner.substr(first.result().consumedChars));
  const std::optional<double> pct = ParseSignedPercentTerm(inner);
  if (!pct) {
    return std::nullopt;
  }
  input.remove_prefix(close + 1);
  return SplitCalcLength{first.result().length.value, *pct};
}

struct ParsedLengthItem {
  Lengthd length;
  std::optional<SplitCalcLength> calcPair;
};

/// Consume the separator after a list item: whitespace, a comma, or nothing before a signed number.
/// @return False when \p input continues without a valid separator or ends after a comma.
bool ConsumeLengthSeparator(std::string_view& input) {
  const auto trimmed = StringUtils::TrimWhitespace(input);
  const bool separated = trimmed.size() != input.size();
  input = trimmed;
  if (input.empty()) {
    return true;
  }
  if (input.front() == ',') {
    input = StringUtils::TrimWhitespace(input.substr(1));
    return !input.empty();
  }
  return separated || input.front() == '-' || input.front() == '+';
}

std::optional<std::vector<ParsedLengthItem>> ParseCalcAwareLengthList(std::string_view input,
                                                                      std::size_t maximumCount) {
  donner::parser::LengthParser::Options options;
  options.unitOptional = true;
  std::vector<ParsedLengthItem> values;
  const parser::CssAttributeText attribute(input);
  input = StringUtils::TrimWhitespace(attribute.text());
  while (!input.empty()) {
    if (values.size() >= maximumCount) {
      return std::nullopt;
    }
    if (auto calc = TryParseCalcPair(input)) {
      values.push_back(ParsedLengthItem{Lengthd(), calc});
    } else {
      auto parsed = donner::parser::LengthParser::Parse(input, options);
      if (parsed.hasError() || !std::isfinite(parsed.result().length.value)) {
        return std::nullopt;
      }
      values.push_back(ParsedLengthItem{parsed.result().length, std::nullopt});
      input.remove_prefix(parsed.result().consumedChars);
    }
    if (!ConsumeLengthSeparator(input)) {
      return std::nullopt;
    }
  }
  return values.empty() ? std::nullopt : std::optional(std::move(values));
}

SplitCalcLength ToSplitCalc(const ParsedLengthItem& item, const AnimationValueContext& context,
                            bool isOffset) {
  if (item.calcPair) {
    return *item.calcPair;
  }
  if (item.length.unit == Lengthd::Unit::Percent) {
    return SplitCalcLength{0.0, item.length.value};
  }
  return SplitCalcLength{ResolveAnimationLength(item.length, context, isOffset), 0.0};
}

bool NeedsSplitCalc(const ParsedLengthItem& first, const ParsedLengthItem& second) {
  if (first.calcPair.has_value() || second.calcPair.has_value()) {
    return true;
  }
  if (first.length.unit == second.length.unit) {
    return false;
  }
  return first.length.unit == Lengthd::Unit::Percent ||
         second.length.unit == Lengthd::Unit::Percent;
}

bool AppendSplitCalcItem(std::string& output, const ParsedLengthItem& first,
                         const ParsedLengthItem& second, double firstWeight, double secondWeight,
                         const AnimationValueContext& context, bool secondIsOffset) {
  const SplitCalcLength a = ToSplitCalc(first, context, false);
  const SplitCalcLength b = ToSplitCalc(second, context, secondIsOffset);
  const double px = a.px * firstWeight + b.px * secondWeight;
  const double pct = a.pct * firstWeight + b.pct * secondWeight;
  if (!std::isfinite(px) || !std::isfinite(pct)) {
    return false;
  }
  if (pct == 0.0) {
    output.append(std::string_view(Lengthd(px, Lengthd::Unit::Px).toRcString()));
  } else if (px == 0.0) {
    output.append(std::string_view(Lengthd(pct, Lengthd::Unit::Percent).toRcString()));
  } else {
    output.append("calc(");
    output.append(donner::detail::FormatNumberForSVG(px));
    output.append(pct >= 0.0 ? "px + " : "px - ");
    output.append(donner::detail::FormatNumberForSVG(std::abs(pct)));
    output.append("%)");
  }
  return true;
}

bool AppendCalcAwareItem(std::string& output, const ParsedLengthItem& first,
                         const ParsedLengthItem& second, double firstWeight, double secondWeight,
                         const AnimationValueContext& context, bool secondIsOffset) {
  if (NeedsSplitCalc(first, second)) {
    return AppendSplitCalcItem(output, first, second, firstWeight, secondWeight, context,
                               secondIsOffset);
  }
  const bool sameUnit = first.length.unit == second.length.unit;
  const double a =
      sameUnit ? first.length.value : ResolveAnimationLength(first.length, context, false);
  const double b = sameUnit ? second.length.value
                            : ResolveAnimationLength(second.length, context, secondIsOffset);
  const double value = a * firstWeight + b * secondWeight;
  if (!std::isfinite(value)) {
    return false;
  }
  const Lengthd::Unit unit =
      sameUnit ? first.length.unit
               : ((context.mappedLengths || context.emitPxForMixedLengths) ? Lengthd::Unit::Px
                                                                           : Lengthd::Unit::None);
  output.append(std::string_view(Lengthd(value, unit).toRcString()));
  return true;
}

std::optional<std::string> CombineCalcAwareLengths(const std::vector<ParsedLengthItem>& first,
                                                   const std::vector<ParsedLengthItem>& second,
                                                   double firstWeight, double secondWeight,
                                                   const AnimationValueContext& context,
                                                   bool secondIsOffset) {
  if (first.size() != second.size()) {
    return std::nullopt;
  }
  std::string output;
  for (std::size_t i = 0; i < first.size(); ++i) {
    if (i != 0) {
      output.push_back(' ');
    }
    if (!AppendCalcAwareItem(output, first[i], second[i], firstWeight, secondWeight, context,
                             secondIsOffset)) {
      return std::nullopt;
    }
  }
  return output;
}

std::optional<std::string> TryCombineCalcAwareValues(std::string_view first,
                                                     std::string_view second, double firstWeight,
                                                     double secondWeight,
                                                     const AnimationValueContext& context,
                                                     bool secondIsOffset) {
  const auto a = ParseCalcAwareLengthList(first, AnimationResourceBudget::kMaximumNumbersPerValue);
  const auto b = ParseCalcAwareLengthList(second, AnimationResourceBudget::kMaximumNumbersPerValue);
  if (!a || !b) {
    return std::nullopt;
  }
  return CombineCalcAwareLengths(*a, *b, firstWeight, secondWeight, context, secondIsOffset);
}

double ResolveCalcAwareLength(const ParsedLengthItem& item, const AnimationValueContext& context) {
  if (item.calcPair) {
    return item.calcPair->px +
           ResolveAnimationLength(Lengthd(item.calcPair->pct, Lengthd::Unit::Percent), context,
                                  false);
  }
  return ResolveAnimationLength(item.length, context, false);
}

std::optional<double> TryCalcAwareValueDistance(std::string_view first, std::string_view second,
                                                const AnimationValueContext& context) {
  const auto a = ParseCalcAwareLengthList(first, AnimationResourceBudget::kMaximumNumbersPerValue);
  const auto b = ParseCalcAwareLengthList(second, AnimationResourceBudget::kMaximumNumbersPerValue);
  if (!a || !b || a->size() != b->size()) {
    return std::nullopt;
  }
  double distance = 0.0;
  for (std::size_t i = 0; i < a->size(); ++i) {
    distance = std::hypot(distance, ResolveCalcAwareLength((*a)[i], context) -
                                        ResolveCalcAwareLength((*b)[i], context));
  }
  return std::isfinite(distance) ? std::optional(distance) : std::nullopt;
}

std::optional<std::string> CombineLengths(const std::vector<Lengthd>& first,
                                          const std::vector<Lengthd>& second, double firstWeight,
                                          double secondWeight, const AnimationValueContext& context,
                                          bool secondIsOffset) {
  if (first.size() != second.size()) {
    return std::nullopt;
  }
  std::string output;
  for (std::size_t i = 0; i < first.size(); ++i) {
    const bool sameUnit = first[i].unit == second[i].unit;
    const double a = sameUnit ? first[i].value : ResolveAnimationLength(first[i], context, false);
    const double b =
        sameUnit ? second[i].value : ResolveAnimationLength(second[i], context, secondIsOffset);
    const double value = a * firstWeight + b * secondWeight;
    if (!std::isfinite(value)) {
      return std::nullopt;
    }
    if (i != 0) {
      output.push_back(' ');
    }
    const Lengthd::Unit unit =
        sameUnit ? first[i].unit
                 : ((context.mappedLengths || context.emitPxForMixedLengths) ? Lengthd::Unit::Px
                                                                             : Lengthd::Unit::None);
    output.append(std::string_view(Lengthd(value, unit).toRcString()));
  }
  return output;
}

/// A sum of lengths with at most one term for each unit. Absolute lengths share one unitless term.
struct LengthSum {
  std::vector<Lengthd> terms;
  bool hasLengthUnit = false;
};

bool IsFontRelative(const Lengthd& length) {
  return length.unit == Lengthd::Unit::Em || length.unit == Lengthd::Unit::Rem ||
         length.usesFontMetricUnit();
}

/// Whether a font-relative length has to be combined with a length in another unit.
bool MixesFontUnits(const std::vector<Lengthd>& first, const std::vector<Lengthd>& second) {
  if (first.size() != second.size()) {
    return false;
  }
  for (std::size_t i = 0; i < first.size(); ++i) {
    if (first[i].unit != second[i].unit &&
        (IsFontRelative(first[i]) || IsFontRelative(second[i]))) {
      return true;
    }
  }
  return false;
}

bool AddTerm(LengthSum& sum, const Lengthd& length, double weight) {
  sum.hasLengthUnit |= length.unit != Lengthd::Unit::None;
  Lengthd term =
      length.isAbsoluteSize() ? Lengthd(length.toPixels(Box2d(), FontMetrics())) : length;
  term.value *= weight;
  if (!std::isfinite(term.value)) {
    return false;
  }
  const auto same = std::find_if(sum.terms.begin(), sum.terms.end(),
                                 [&](const Lengthd& other) { return other.unit == term.unit; });
  if (same == sum.terms.end()) {
    sum.terms.push_back(term);
  } else {
    same->value += term.value;
    if (!std::isfinite(same->value)) {
      return false;
    }
  }
  return true;
}

/// Find the earliest `" + "` or `" - "` separator in \p input, with the next term's sign.
std::pair<std::size_t, double> NextTermSeparator(std::string_view input) {
  constexpr std::string_view kPlus = " + ";
  constexpr std::string_view kMinus = " - ";
  const std::size_t plusPos = input.find(kPlus);
  const std::size_t minusPos = input.find(kMinus);
  if (plusPos < minusPos) {
    return {plusPos, 1.0};
  }
  if (minusPos < plusPos) {
    return {minusPos, -1.0};
  }
  return {input.size(), 1.0};
}

/// Read the terms between the parentheses of a `calc()` sum or difference. A number is refused,
/// also 0, because `calc()` cannot add it to a length.
std::optional<LengthSum> ReadSumTerms(std::string_view input) {
  LengthSum sum;
  double weight = 1.0;
  while (true) {
    const auto [end, nextWeight] = NextTermSeparator(input);
    const auto parsed = donner::parser::LengthParser::Parse(input.substr(0, end));
    if (parsed.hasError() || parsed.result().consumedChars != end ||
        !std::isfinite(parsed.result().length.value) ||
        parsed.result().length.unit == Lengthd::Unit::None ||
        !AddTerm(sum, parsed.result().length, weight)) {
      return std::nullopt;
    }
    if (end == input.size()) {
      return sum;
    }
    weight = nextWeight;
    input.remove_prefix(end + 3);
  }
}

/// Remove one item of a list from the start of \p input: a `calc()` sum as written by \ref SumText,
/// or a plain length. Any other function is refused.
std::optional<LengthSum> TakeListItem(std::string_view& input) {
  constexpr std::string_view kCalc = "calc(";
  std::optional<LengthSum> sum;
  if (StringUtils::StartsWith<StringComparison::IgnoreCase>(input, kCalc)) {
    const std::size_t end = input.find(')');
    if (end == std::string_view::npos) {
      return std::nullopt;
    }
    sum = ReadSumTerms(input.substr(kCalc.size(), end - kCalc.size()));
    input.remove_prefix(end + 1);
    return sum;
  }
  const std::size_t end = std::min(input.find_first_of(" ,"), input.size());
  if (const auto length = ParseAnimationLengths(input.substr(0, end));
      length && length->size() == 1 && AddTerm(sum.emplace(), length->front(), 1)) {
    input.remove_prefix(end);
    return sum;
  }
  input.remove_prefix(end);
  return std::nullopt;
}

/// Read a list of lengths and `calc()` sums.
std::optional<std::vector<LengthSum>> ReadSumList(std::string_view input) {
  std::vector<LengthSum> sums;
  input = StringUtils::TrimWhitespace(input);
  while (!input.empty()) {
    auto sum = TakeListItem(input);
    if (!sum || sums.size() == AnimationResourceBudget::kMaximumNumbersPerValue) {
      return std::nullopt;
    }
    sums.push_back(std::move(*sum));
    input = StringUtils::TrimWhitespace(input);
    if (input.starts_with(',')) {
      input = StringUtils::TrimWhitespace(input.substr(1));
    }
  }
  return sums.empty() ? std::nullopt : std::optional(std::move(sums));
}

std::optional<std::vector<LengthSum>> SumsOf(const std::vector<Lengthd>& lengths) {
  std::vector<LengthSum> sums(lengths.size());
  for (std::size_t i = 0; i < lengths.size(); ++i) {
    if (!AddTerm(sums[i], lengths[i], 1)) {
      return std::nullopt;
    }
  }
  return sums;
}

/// Write one sum: a plain length if one term is left without the zeros, otherwise `calc()`.
std::string SumText(LengthSum sum, bool emitPx = false) {
  std::erase_if(sum.terms, [](const Lengthd& term) { return term.value == 0; });
  if (sum.terms.empty()) {
    return sum.hasLengthUnit ? "0px" : "0";
  }
  if (sum.terms.size() == 1) {
    if (emitPx && sum.terms.front().unit == Lengthd::Unit::None) {
      sum.terms.front().unit = Lengthd::Unit::Px;
    }
    return std::string(std::string_view(sum.terms.front().toRcString()));
  }
  std::string output = "calc(";
  for (Lengthd& term : sum.terms) {
    if (&term != &sum.terms.front()) {
      output += " + ";
    }
    if (term.unit == Lengthd::Unit::None) {
      term.unit = Lengthd::Unit::Px;
    }
    output += std::string_view(term.toRcString());
  }
  return output + ")";
}

std::optional<std::string> CombineLengthSums(const std::vector<LengthSum>& first,
                                             const std::vector<LengthSum>& second,
                                             double firstWeight, double secondWeight,
                                             bool emitPx = false) {
  if (first.size() != second.size()) {
    return std::nullopt;
  }
  std::string output;
  for (std::size_t i = 0; i < first.size(); ++i) {
    LengthSum sum;
    sum.hasLengthUnit = first[i].hasLengthUnit || second[i].hasLengthUnit;
    for (const Lengthd& term : first[i].terms) {
      if (!AddTerm(sum, term, firstWeight)) {
        return std::nullopt;
      }
    }
    for (const Lengthd& term : second[i].terms) {
      if (!AddTerm(sum, term, secondWeight)) {
        return std::nullopt;
      }
    }
    if (i != 0) {
      output.push_back(' ');
    }
    output += SumText(std::move(sum), emitPx);
  }
  return output;
}

void ExpandNumberPair(std::optional<std::vector<Lengthd>>& values, bool numberPair) {
  if (numberPair && values && values->size() == 1) {
    values->push_back(values->front());
  }
}

/// Whether two lists have to be combined as \ref LengthSum values. A list that is not made of plain
/// lengths can hold sums of a lower layer.
bool NeedsLengthSums(const std::optional<std::vector<Lengthd>>& a,
                     const std::optional<std::vector<Lengthd>>& b,
                     const AnimationValueContext& context) {
  return context.keepFontUnits && (!a || !b || MixesFontUnits(*a, *b));
}

/// Combine two lists in which font-relative units meet other units.
/// @param a The lengths of \p first, or nullopt if it is not a list of plain lengths.
/// @param b The lengths of \p second, likewise.
/// @return The combined list, or nullopt if one of them is no list of lengths and sums.
std::optional<std::string> CombineFontUnits(std::string_view first, std::string_view second,
                                            const std::optional<std::vector<Lengthd>>& a,
                                            const std::optional<std::vector<Lengthd>>& b,
                                            double firstWeight, double secondWeight,
                                            bool emitPx = false) {
  const auto firstSums = a ? SumsOf(*a) : ReadSumList(first);
  const auto secondSums = b ? SumsOf(*b) : ReadSumList(second);
  return firstSums && secondSums
             ? CombineLengthSums(*firstSums, *secondSums, firstWeight, secondWeight, emitPx)
             : std::nullopt;
}

std::optional<double> AngleValueDistance(std::string_view first, std::string_view second) {
  const auto a = ParseAnimationAngle(first);
  const auto b = ParseAnimationAngle(second);
  if (!a || !b || !std::isfinite(*b - *a)) {
    return std::nullopt;
  }
  return std::abs(*b - *a);
}

std::optional<double> ColorValueDistance(std::string_view first, std::string_view second,
                                         const AnimationValueContext& context) {
  const auto ca = ParseColor(first, context);
  const auto cb = ParseColor(second, context);
  if (!ca || !cb) {
    return std::nullopt;
  }
  const auto channel = [&](uint8_t value) {
    return context.linearRgb ? LinearColorChannel(value) : static_cast<double>(value);
  };
  return std::hypot(channel(ca->r) - channel(cb->r), channel(ca->g) - channel(cb->g),
                    channel(ca->b) - channel(cb->b));
}

bool AppendNonEmptyLayer(std::vector<std::string_view>& layers, std::string_view raw,
                         std::size_t maximumCount) {
  const std::string_view layer = StringUtils::TrimWhitespace(raw);
  if (layer.empty() || layers.size() >= maximumCount) {
    return false;
  }
  layers.push_back(layer);
  return true;
}

/// Return the offset of the next top-level comma from \p start, `input.size()` if none exists,
/// or `std::nullopt` if parentheses are unbalanced.
std::optional<std::size_t> FindNextTopLevelComma(std::string_view input, std::size_t start) {
  int depth = 0;
  for (std::size_t i = start; i < input.size(); ++i) {
    if (input[i] == '(') {
      ++depth;
    } else if (input[i] == ')') {
      if (--depth < 0) {
        return std::nullopt;
      }
    } else if (input[i] == ',' && depth == 0) {
      return i;
    }
  }
  return depth == 0 ? std::optional(input.size()) : std::nullopt;
}

/// Split a CSS list on top-level commas, preserving commas inside function parentheses.
std::optional<std::vector<std::string_view>> SplitTopLevelCommaLayers(std::string_view input,
                                                                      std::size_t maximumCount) {
  std::vector<std::string_view> layers;
  std::size_t start = 0;
  while (true) {
    const std::optional<std::size_t> comma = FindNextTopLevelComma(input, start);
    if (!comma || !AppendNonEmptyLayer(layers, input.substr(start, *comma - start), maximumCount)) {
      return std::nullopt;
    }
    if (*comma == input.size()) {
      return layers;
    }
    start = *comma + 1;
  }
}

std::optional<std::string> TryCombineCommaLayerCalcValues(std::string_view first,
                                                          std::string_view second,
                                                          double firstWeight, double secondWeight,
                                                          const AnimationValueContext& context,
                                                          bool secondIsOffset) {
  const parser::CssAttributeText firstText(first);
  const parser::CssAttributeText secondText(second);
  const auto firstLayers =
      SplitTopLevelCommaLayers(firstText.text(), AnimationResourceBudget::kMaximumNumbersPerValue);
  const auto secondLayers =
      SplitTopLevelCommaLayers(secondText.text(), AnimationResourceBudget::kMaximumNumbersPerValue);
  if (!firstLayers || !secondLayers || firstLayers->size() != secondLayers->size()) {
    return std::nullopt;
  }
  std::string output;
  for (std::size_t i = 0; i < firstLayers->size(); ++i) {
    const auto combined = TryCombineCalcAwareValues(
        (*firstLayers)[i], (*secondLayers)[i], firstWeight, secondWeight, context, secondIsOffset);
    if (!combined) {
      return std::nullopt;
    }
    if (i != 0) {
      output.append(", ");
    }
    output.append(*combined);
  }
  return output;
}

std::optional<double> TryCommaLayerCalcValueDistance(std::string_view first,
                                                     std::string_view second,
                                                     const AnimationValueContext& context) {
  const parser::CssAttributeText firstText(first);
  const parser::CssAttributeText secondText(second);
  const auto firstLayers =
      SplitTopLevelCommaLayers(firstText.text(), AnimationResourceBudget::kMaximumNumbersPerValue);
  const auto secondLayers =
      SplitTopLevelCommaLayers(secondText.text(), AnimationResourceBudget::kMaximumNumbersPerValue);
  if (!firstLayers || !secondLayers || firstLayers->size() != secondLayers->size()) {
    return std::nullopt;
  }
  double distance = 0.0;
  for (std::size_t i = 0; i < firstLayers->size(); ++i) {
    const auto layerDistance =
        TryCalcAwareValueDistance((*firstLayers)[i], (*secondLayers)[i], context);
    if (!layerDistance) {
      return std::nullopt;
    }
    distance = std::hypot(distance, *layerDistance);
  }
  return std::isfinite(distance) ? std::optional(distance) : std::nullopt;
}

/// Read a math function that is a number as a `line-height`, such as `calc(1 + 1)`.
/// @param input Operand text. @param context Target that relative units refer to.
/// @param isOffset Whether \p input is a displacement, which can be negative.
/// @return The number, or nullopt for any other value, also for a math function that is a length.
std::optional<double> ParseLineHeightMathNumber(std::string_view input,
                                                const AnimationValueContext& context,
                                                bool isOffset) {
  if (input.size() > AnimationResourceBudget::kMaximumPathValueBytes) {
    return std::nullopt;
  }
  const auto components = css::parser::ValueParser::Parse(StringUtils::TrimWhitespace(input));
  if (components.size() != 1 || !css::parser::IsMathFunction(components.front())) {
    return std::nullopt;
  }
  const auto lineHeight = parser::ParseLineHeightMath(
      components.front(), isOffset ? -std::numeric_limits<double>::infinity() : 0.0);
  if (lineHeight.hasError() || !lineHeight.result().isNumber()) {
    return std::nullopt;
  }
  const CssMathScalar& number = lineHeight.result().number;
  if (number.expr && number.expr->usesFontMetricUnit() && context.usedFallbackFontMetrics) {
    *context.usedFallbackFontMetrics = true;
  }
  const double value = number.evaluate(context.viewBox, context.fontMetrics, context.extent);
  return std::isfinite(value) ? std::optional(value) : std::nullopt;
}

/// Like \ref ParseAnimationOperandLengths, and a math function that is a number counts as one
/// where \p context distinguishes numbers from lengths.
std::optional<std::vector<Lengthd>> ParseLengthsOrMathNumber(std::string_view input,
                                                             const AnimationValueContext& context,
                                                             bool isOffset) {
  auto lengths = ParseAnimationOperandLengths(input, context);
  if (!lengths && context.distinguishUnitlessNumberAndLength) {
    if (const auto number = ParseLineHeightMathNumber(input, context, isOffset)) {
      lengths.emplace(1, Lengthd(*number));
    }
  }
  return lengths;
}

bool IsUnitlessNumberOperand(const std::optional<std::vector<Lengthd>>& lengths) {
  return lengths.has_value() && lengths->size() == 1 &&
         lengths->front().unit == Lengthd::Unit::None;
}

bool HasUnitlessNumberLengthMismatch(const std::optional<std::vector<Lengthd>>& first,
                                     const std::optional<std::vector<Lengthd>>& second,
                                     const AnimationValueContext& context) {
  return context.distinguishUnitlessNumberAndLength &&
         IsUnitlessNumberOperand(first) != IsUnitlessNumberOperand(second);
}

std::optional<std::string> TryCombineLengthOrCalcValues(std::string_view first,
                                                        std::string_view second, double firstWeight,
                                                        double secondWeight,
                                                        const AnimationValueContext& context,
                                                        bool secondIsOffset) {
  auto a = ParseLengthsOrMathNumber(first, context, context.lengthValuesAreOffsets);
  auto b =
      ParseLengthsOrMathNumber(second, context, secondIsOffset || context.lengthValuesAreOffsets);
  if (HasUnitlessNumberLengthMismatch(a, b, context)) {
    return std::nullopt;
  }
  ExpandNumberPair(a, context.numberPair);
  ExpandNumberPair(b, context.numberPair);
  if (NeedsLengthSums(a, b, context)) {
    if (auto combined = CombineFontUnits(first, second, a, b, firstWeight, secondWeight,
                                         context.emitPxForMixedLengths)) {
      return combined;
    }
  }
  if (context.preserveCalcPercentage) {
    if (auto combined = TryCombineCalcAwareValues(first, second, firstWeight, secondWeight, context,
                                                  secondIsOffset)) {
      return combined;
    }
  }
  if (a && b) {
    return CombineLengths(*a, *b, firstWeight, secondWeight, context, secondIsOffset);
  }
  return std::nullopt;
}

}  // namespace

bool CanParseAnimationLengthSum(std::string_view input) {
  return ReadSumList(input).has_value();
}

bool AnimationValueIsNonNegative(std::string_view attribute) {
  static constexpr std::array<std::string_view, 14> kNonNegative = {"width",
                                                                    "height",
                                                                    "r",
                                                                    "rx",
                                                                    "ry",
                                                                    "fr",
                                                                    "stroke-width",
                                                                    "stroke-dasharray",
                                                                    "font-size",
                                                                    "markerWidth",
                                                                    "markerHeight",
                                                                    "stroke-miterlimit",
                                                                    "path-length",
                                                                    "line-height"};
  return std::find(kNonNegative.begin(), kNonNegative.end(), attribute) != kNonNegative.end();
}

std::string ClampCombinedAnimationValue(std::string_view attribute, std::string value) {
  if (!AnimationValueIsNonNegative(attribute)) {
    return value;
  }
  // INVARIANT: Clamp only single terms here. The sign of a `calc()` sum can depend on the font of
  // the element, so the reader of the value clamps it.
  auto sums = ReadSumList(value);
  const auto negative = [](const LengthSum& sum) {
    return sum.terms.size() == 1 && sum.terms.front().value < 0;
  };
  if (!sums || std::none_of(sums->begin(), sums->end(), negative)) {
    return value;
  }
  std::string output;
  for (LengthSum& sum : *sums) {
    if (!output.empty()) {
      output.push_back(' ');
    }
    output += negative(sum) ? (sum.hasLengthUnit ? "0px" : "0") : SumText(std::move(sum));
  }
  return output;
}

namespace {

constexpr std::size_t kMaximumAnimTextShadows = 64;

struct AnimTextShadow {
  double offsetX = 0.0;
  double offsetY = 0.0;
  double blurRadius = 0.0;
  css::RGBA color{0, 0, 0, 0};
};

void SkipAnimShadowWhitespace(std::span<const css::ComponentValue>& remaining) {
  while (!remaining.empty() && remaining.front().isToken<css::Token::Whitespace>()) {
    remaining = remaining.subspan(1);
  }
}

std::optional<double> ResolveAnimShadowDimension(const css::Token::Dimension& dim,
                                                 const AnimationValueContext& context,
                                                 bool nonNegative) {
  if (!dim.suffixUnit || *dim.suffixUnit == Lengthd::Unit::Percent || !std::isfinite(dim.value)) {
    return std::nullopt;
  }
  if (nonNegative && dim.value < 0.0) {
    return std::nullopt;
  }
  const double px = ResolveAnimationLength(Lengthd(dim.value, *dim.suffixUnit), context, false);
  return std::isfinite(px) ? std::optional<double>(px) : std::nullopt;
}

std::optional<double> ResolveAnimShadowMath(const css::ComponentValue& arg,
                                            const AnimationValueContext& context,
                                            bool nonNegative) {
  const double minClamp = nonNegative ? 0.0 : -std::numeric_limits<double>::infinity();
  auto parsed = parser::ParseLengthPercentage(arg, false, false, minClamp);
  if (parsed.hasError()) {
    return std::nullopt;
  }
  const double px = ResolveAnimationLength(parsed.result(), context, false);
  return (std::isfinite(px) && (!nonNegative || px >= 0.0)) ? std::optional<double>(px)
                                                            : std::nullopt;
}

std::optional<double> ConsumeAnimShadowLength(std::span<const css::ComponentValue>& remaining,
                                              const AnimationValueContext& context,
                                              bool nonNegative) {
  if (remaining.empty()) {
    return std::nullopt;
  }
  const css::ComponentValue& arg = remaining.front();
  std::optional<double> result;
  if (css::parser::IsMathFunction(arg)) {
    result = ResolveAnimShadowMath(arg, context, nonNegative);
  } else if (const auto* dim = arg.tryGetToken<css::Token::Dimension>()) {
    result = ResolveAnimShadowDimension(*dim, context, nonNegative);
  } else if (const auto* num = arg.tryGetToken<css::Token::Number>()) {
    if (std::isfinite(num->value) && num->value == 0.0) {
      result = 0.0;
    }
  }
  if (result.has_value()) {
    remaining = remaining.subspan(1);
  }
  return result;
}

bool TryConsumeAnimShadowColor(std::span<const css::ComponentValue>& remaining,
                               const AnimationValueContext& context,
                               std::optional<css::RGBA>& outColor) {
  if (remaining.empty()) {
    return false;
  }
  auto parsed = css::parser::ColorParser::Parse(remaining.subspan(0, 1));
  if (parsed.hasError()) {
    return false;
  }
  const css::Color color = parsed.result().resolveSystemColor(context.colorScheme);
  outColor = color.isCurrentColor() ? context.currentColor : color.asRGBA();
  remaining = remaining.subspan(1);
  SkipAnimShadowWhitespace(remaining);
  return true;
}

std::optional<AnimTextShadow> ParseSingleAnimTextShadow(
    std::span<const css::ComponentValue>& remaining, const AnimationValueContext& context) {
  SkipAnimShadowWhitespace(remaining);
  std::optional<css::RGBA> color;
  const bool hasLeadingColor = TryConsumeAnimShadowColor(remaining, context, color);
  const std::optional<double> offsetX = ConsumeAnimShadowLength(remaining, context, false);
  SkipAnimShadowWhitespace(remaining);
  const std::optional<double> offsetY = ConsumeAnimShadowLength(remaining, context, false);
  if (!offsetX || !offsetY) {
    return std::nullopt;
  }
  SkipAnimShadowWhitespace(remaining);
  const double blur = ConsumeAnimShadowLength(remaining, context, true).value_or(0.0);
  SkipAnimShadowWhitespace(remaining);
  if (!hasLeadingColor) {
    (void)TryConsumeAnimShadowColor(remaining, context, color);
  }
  return AnimTextShadow{*offsetX, *offsetY, blur, color.value_or(context.currentColor)};
}

std::optional<std::vector<AnimTextShadow>> ParseAnimTextShadowList(
    std::string_view input, const AnimationValueContext& context) {
  if (input.size() > AnimationResourceBudget::kMaximumPathValueBytes) {
    return std::nullopt;
  }
  const std::vector<css::ComponentValue> components = css::parser::ValueParser::Parse(input);
  std::span<const css::ComponentValue> remaining = components;
  SkipAnimShadowWhitespace(remaining);
  if (remaining.empty()) {
    return std::nullopt;
  }
  if (const auto* ident = remaining.front().tryGetToken<css::Token::Ident>();
      ident && ident->value.equalsLowercase("none")) {
    remaining = remaining.subspan(1);
    SkipAnimShadowWhitespace(remaining);
    return remaining.empty() ? std::optional(std::vector<AnimTextShadow>{}) : std::nullopt;
  }
  std::vector<AnimTextShadow> result;
  while (!remaining.empty()) {
    if (result.size() >= kMaximumAnimTextShadows) {
      return std::nullopt;
    }
    const auto shadow = ParseSingleAnimTextShadow(remaining, context);
    if (!shadow) {
      return std::nullopt;
    }
    result.push_back(*shadow);
    if (remaining.empty()) {
      return result;
    }
    if (!remaining.front().isToken<css::Token::Comma>()) {
      return std::nullopt;
    }
    remaining = remaining.subspan(1);
  }
  return std::nullopt;
}

std::optional<std::string> CombineSingleAnimTextShadow(const AnimTextShadow& a,
                                                       const AnimTextShadow& b, double firstWeight,
                                                       double secondWeight, bool linearRgb) {
  const double ox = a.offsetX * firstWeight + b.offsetX * secondWeight;
  const double oy = a.offsetY * firstWeight + b.offsetY * secondWeight;
  const double blur = std::max(0.0, a.blurRadius * firstWeight + b.blurRadius * secondWeight);
  const auto color = CombineColors(a.color, b.color, firstWeight, secondWeight, linearRgb);
  if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(blur) || !color) {
    return std::nullopt;
  }
  return donner::detail::FormatNumberForSVG(ox) + "px " + donner::detail::FormatNumberForSVG(oy) +
         "px " + donner::detail::FormatNumberForSVG(blur) + "px " + *color;
}

std::optional<std::string> CombineAnimTextShadows(std::string_view first, std::string_view second,
                                                  double firstWeight, double secondWeight,
                                                  const AnimationValueContext& context) {
  const auto a = ParseAnimTextShadowList(first, context);
  const auto b = ParseAnimTextShadowList(second, context);
  if (!a || !b) {
    return std::nullopt;
  }
  const std::size_t count = std::max(a->size(), b->size());
  if (count == 0) {
    return std::string("none");
  }
  std::string output;
  const AnimTextShadow emptyShadow;
  for (std::size_t i = 0; i < count; ++i) {
    const AnimTextShadow& sa = i < a->size() ? (*a)[i] : emptyShadow;
    const AnimTextShadow& sb = i < b->size() ? (*b)[i] : emptyShadow;
    const auto combined =
        CombineSingleAnimTextShadow(sa, sb, firstWeight, secondWeight, context.linearRgb);
    if (!combined) {
      return std::nullopt;
    }
    if (i > 0) {
      output += ", ";
    }
    output += *combined;
  }
  return output;
}

std::optional<double> AnimTextShadowDistance(std::string_view first, std::string_view second,
                                             const AnimationValueContext& context) {
  const auto a = ParseAnimTextShadowList(first, context);
  const auto b = ParseAnimTextShadowList(second, context);
  if (!a || !b) {
    return std::nullopt;
  }
  const std::size_t count = std::max(a->size(), b->size());
  const AnimTextShadow emptyShadow;
  const auto colorChannel = [&](uint8_t value) {
    return context.linearRgb ? LinearColorChannel(value) : static_cast<double>(value);
  };
  const auto alphaChannel = [&](uint8_t value) {
    return context.linearRgb ? static_cast<double>(value) / 255.0 : static_cast<double>(value);
  };
  double distance = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const AnimTextShadow& sa = i < a->size() ? (*a)[i] : emptyShadow;
    const AnimTextShadow& sb = i < b->size() ? (*b)[i] : emptyShadow;
    distance = std::hypot(distance, sa.offsetX - sb.offsetX);
    distance = std::hypot(distance, sa.offsetY - sb.offsetY);
    distance = std::hypot(distance, sa.blurRadius - sb.blurRadius);
    distance = std::hypot(distance, colorChannel(sa.color.r) - colorChannel(sb.color.r));
    distance = std::hypot(distance, colorChannel(sa.color.g) - colorChannel(sb.color.g));
    distance = std::hypot(distance, colorChannel(sa.color.b) - colorChannel(sb.color.b));
    distance = std::hypot(distance, alphaChannel(sa.color.a) - alphaChannel(sb.color.a));
  }
  return distance;
}

}  // namespace

std::optional<std::string> CombineAnimationValues(std::string_view first, std::string_view second,
                                                  double firstWeight, double secondWeight,
                                                  const AnimationValueContext& context,
                                                  bool secondIsOffset) {
  if (!std::isfinite(firstWeight) || !std::isfinite(secondWeight)) {
    return std::nullopt;
  }
  if (context.angleValue) {
    return CombineAngles(first, second, firstWeight, secondWeight);
  }
  if (context.textShadowValue) {
    return CombineAnimTextShadows(first, second, firstWeight, secondWeight, context);
  }
  if (context.preserveCommaLayers) {
    return TryCombineCommaLayerCalcValues(first, second, firstWeight, secondWeight, context,
                                          secondIsOffset);
  }
  if (auto combined = TryCombineLengthOrCalcValues(first, second, firstWeight, secondWeight,
                                                   context, secondIsOffset)) {
    return combined;
  }
  const auto firstColor = ParseColor(first, context);
  const auto secondColor = ParseColor(second, context);
  if (firstColor && secondColor) {
    return CombineColors(*firstColor, *secondColor, firstWeight, secondWeight, context.linearRgb);
  }
  return std::nullopt;
}

std::optional<double> LengthValueDistance(std::span<const Lengthd> first,
                                          std::span<const Lengthd> second,
                                          const AnimationValueContext& context) {
  if (first.size() != second.size()) {
    return std::nullopt;
  }
  double distance = 0;
  for (std::size_t i = 0; i < first.size(); ++i) {
    distance = std::hypot(distance, ResolveAnimationLength(first[i], context, false) -
                                        ResolveAnimationLength(second[i], context, false));
  }
  return distance;
}

std::optional<double> AnimationValueDistance(std::string_view first, std::string_view second,
                                             const AnimationValueContext& context) {
  if (context.angleValue) {
    return AngleValueDistance(first, second);
  }
  if (context.textShadowValue) {
    return AnimTextShadowDistance(first, second, context);
  }
  if (context.preserveCommaLayers) {
    return TryCommaLayerCalcValueDistance(first, second, context);
  }
  auto a = ParseLengthsOrMathNumber(first, context, context.lengthValuesAreOffsets);
  auto b = ParseLengthsOrMathNumber(second, context, context.lengthValuesAreOffsets);
  if (HasUnitlessNumberLengthMismatch(a, b, context)) {
    return std::nullopt;
  }
  if (context.preserveCalcPercentage) {
    if (auto distance = TryCalcAwareValueDistance(first, second, context)) {
      return distance;
    }
  }
  ExpandNumberPair(a, context.numberPair);
  ExpandNumberPair(b, context.numberPair);
  if (a && b && a->size() == b->size()) {
    return LengthValueDistance(*a, *b, context);
  }
  return ColorValueDistance(first, second, context);
}

}  // namespace donner::svg::components
