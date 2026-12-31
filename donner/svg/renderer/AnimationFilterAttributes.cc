#include "donner/svg/renderer/AnimationFilterAttributes.h"

#include <cmath>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/svg/components/animation/AnimationNumericAttributes.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/filter/FilterAttributeParser.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/parser/CssAttributeText.h"
#include "donner/svg/parser/CssAttributeValue.h"
#include "donner/svg/renderer/AnimationSeparatedFields.h"

namespace donner::svg::components {
namespace {

std::optional<double> Number(std::string_view value) {
  const parser::CssAttributeText attribute(value);
  value = StringUtils::TrimCssWhitespace(attribute.text());
  const auto result = donner::parser::NumberParser::Parse(value);
  if (result.hasError() || result.result().consumedChars != value.size() ||
      !std::isfinite(result.result().number)) {
    return std::nullopt;
  }
  return result.result().number;
}

/// Set \p field to the entry of \p values named \p value. Unknown keywords change nothing.
/// @return Whether \p entity has a \p BaseComponent.
template <typename BaseComponent, typename AnimatedComponent, typename Value, std::size_t N>
UTILS_NOINLINE bool SetSeparatedKeyword(Registry& registry, Entity entity,
                                        std::optional<Value> AnimatedComponent::* field,
                                        std::string_view value,
                                        const std::pair<std::string_view, Value> (&values)[N]) {
  const RcString keyword = parser::KeywordText(value);
  for (const auto& [candidate, parsed] : values) {
    if (keyword == candidate) {
      return SetSeparatedField<BaseComponent>(registry, entity, field, parsed);
    }
  }
  return registry.all_of<BaseComponent>(entity);
}

UTILS_NOINLINE bool ApplyFilterNumber(Registry& registry, Entity entity, std::string_view name,
                                      double value) {
  return VisitAnimationNumberAttribute(
      registry, entity, name, [&](const auto& component, auto, auto field) {
        (void)SetSeparatedField<std::decay_t<decltype(component)>>(registry, entity, field, value);
      });
}

/// Parse an animated number list.
/// @param value Sampled value.
/// @param keepLeading When nonzero, keep at most this many numbers of a longer list without
///   reading the rest; otherwise reject a list over the general animation number cap.
std::optional<std::vector<double>> AnimationNumbers(std::string_view value,
                                                    std::size_t keepLeading = 0) {
  std::vector<double> result;
  const parser::CssAttributeText attribute(value);
  value = StringUtils::TrimWhitespace(attribute.text());
  while (!value.empty()) {
    if (keepLeading != 0 && result.size() == keepLeading) {
      break;
    }
    const auto parsed = donner::parser::NumberParser::Parse(value);
    if (parsed.hasError() || !std::isfinite(parsed.result().number) ||
        (keepLeading == 0 && result.size() >= AnimationResourceBudget::kMaximumNumbersPerValue)) {
      return std::nullopt;
    }
    result.push_back(parsed.result().number);
    value.remove_prefix(parsed.result().consumedChars);
    value = StringUtils::TrimWhitespace(value);
    if (!value.empty() && value.front() == ',') {
      value = StringUtils::TrimWhitespace(value.substr(1));
    }
  }
  return result.empty() ? std::nullopt : std::optional(std::move(result));
}

UTILS_NOINLINE bool ApplyFilterList(Registry& registry, Entity entity, std::string_view name,
                                    std::string_view value) {
  if (name != "values" && name != "kernelMatrix" && name != "tableValues") {
    return false;
  }
  const auto numbers = AnimationNumbers(value, AnimatedFilterListCapacity(name));
  if (!numbers) {
    return true;
  }
  if (name == "values") {
    (void)SetSeparatedField<FEColorMatrixComponent>(
        registry, entity, &AnimatedFEColorMatrixComponent::values, *numbers);
  }
  if (name == "kernelMatrix") {
    (void)SetSeparatedField<FEConvolveMatrixComponent>(
        registry, entity, &AnimatedFEConvolveMatrixComponent::kernelMatrix, *numbers);
  }
  if (name == "tableValues") {
    (void)SetSeparatedField<FEFuncComponent>(registry, entity,
                                             &AnimatedFEFuncComponent::tableValues, *numbers);
  }
  return true;
}

/// Parse an animated attribute of one or two finite numbers.
std::optional<Vector2d> AnimationNumberPair(std::string_view value) {
  const std::optional<Vector2d> pair = ParseFilterNumberPair(value);
  if (!pair || !std::isfinite(pair->x) || !std::isfinite(pair->y)) {
    return std::nullopt;
  }
  return pair;
}

UTILS_NOINLINE bool ApplyFilterPair(Registry& registry, Entity entity, std::string_view name,
                                    std::string_view value) {
  if (name == "kernelUnitLength") {
    if (const std::optional<Vector2d> length = ParseKernelUnitLength(value)) {
      (void)SetSeparatedField<FEConvolveMatrixComponent>(
          registry, entity, &AnimatedFEConvolveMatrixComponent::kernelUnitLength, *length);
    }
    return true;
  }
  if (name != "baseFrequency" && name != "radius") {
    return false;
  }
  const std::optional<Vector2d> pair = AnimationNumberPair(value);
  if (!pair) {
    return true;
  }
  if (name == "baseFrequency") {
    (void)SetSeparatedField<FETurbulenceComponent>(
        registry, entity, &AnimatedFETurbulenceComponent::baseFrequency, *pair);
  } else {
    (void)SetSeparatedField<FEMorphologyComponent>(registry, entity,
                                                   &AnimatedFEMorphologyComponent::radius, *pair);
  }
  return true;
}

std::optional<int> AnimationInteger(double value, int minimum, int maximum) {
  if (!std::isfinite(value) || value < minimum || value > maximum) {
    return std::nullopt;
  }
  return static_cast<int>(value);
}

/// Apply an animated feConvolveMatrix order of one or two numbers. An order over the limit fails
/// closed, as the parser does for an authored one; other invalid orders are ignored.
void ApplyConvolveOrder(Registry& registry, Entity entity, const std::vector<double>& numbers) {
  if (numbers.size() > 2) {
    return;
  }
  const auto x = AnimationInteger(numbers.front(), 1, kMaximumFilterConvolveOrder);
  const auto y = AnimationInteger(numbers.back(), 1, kMaximumFilterConvolveOrder);
  using Animated = AnimatedFEConvolveMatrixComponent;
  std::optional<Animated::Order> order;
  if (x && y) {
    order = Animated::Order{*x, *y, false};
  } else if ((x ? numbers.back() : numbers.front()) > kMaximumFilterConvolveOrder) {
    const FEConvolveMatrixComponent defaults;
    order = Animated::Order{defaults.orderX, defaults.orderY, true};
  }
  if (order) {
    (void)SetSeparatedField<FEConvolveMatrixComponent>(registry, entity, &Animated::order, order);
  }
}

bool ApplyFilterInteger(Registry& registry, Entity entity, std::string_view name,
                        std::string_view value) {
  if (name != "order" && name != "numOctaves" && name != "targetX" && name != "targetY") {
    return false;
  }
  const auto numbers = AnimationNumbers(value);
  if (!numbers) {
    return true;
  }
  if (name == "order") {
    ApplyConvolveOrder(registry, entity, *numbers);
    return true;
  }
  if (numbers->size() != 1) {
    return true;
  }
  const auto number = AnimationInteger(numbers->front(), std::numeric_limits<int>::min(),
                                       std::numeric_limits<int>::max());
  if (!number) {
    return true;
  }
  if (name == "numOctaves") {
    return SetSeparatedField<FETurbulenceComponent>(
        registry, entity, &AnimatedFETurbulenceComponent::numOctaves, *number);
  }
  const auto field = name == "targetX" ? &AnimatedFEConvolveMatrixComponent::targetX
                                       : &AnimatedFEConvolveMatrixComponent::targetY;
  return SetSeparatedField<FEConvolveMatrixComponent>(registry, entity, field, *number);
}

bool ApplyFilterBoolean(Registry& registry, Entity entity, std::string_view name,
                        std::string_view value) {
  if (name != "preserveAlpha" && name != "stitchTiles") {
    return false;
  }
  const RcString keyword = parser::KeywordText(value);
  if (name == "preserveAlpha" && (keyword == "true" || keyword == "false")) {
    return SetSeparatedField<FEConvolveMatrixComponent>(
        registry, entity, &AnimatedFEConvolveMatrixComponent::preserveAlpha, keyword == "true");
  }
  if (name == "stitchTiles" && (keyword == "stitch" || keyword == "noStitch")) {
    return SetSeparatedField<FETurbulenceComponent>(
        registry, entity, &AnimatedFETurbulenceComponent::stitchTiles, keyword == "stitch");
  }
  return false;
}

bool ApplyFilterEdgeMode(Registry& registry, Entity entity, std::string_view name,
                         std::string_view value) {
  if (name != "edgeMode") {
    return false;
  }
  using Convolve = FEConvolveMatrixComponent::EdgeMode;
  using Blur = FEGaussianBlurComponent::EdgeMode;
  struct EdgeModeEntry {
    std::string_view keyword;
    Convolve convolve;
    Blur blur;
  };
  static constexpr EdgeModeEntry entries[] = {
      {"none", Convolve::None, Blur::None},
      {"duplicate", Convolve::Duplicate, Blur::Duplicate},
      {"wrap", Convolve::Wrap, Blur::Wrap},
  };
  const RcString keyword = parser::KeywordText(value);
  for (const auto& entry : entries) {
    if (keyword == entry.keyword) {
      return SetSeparatedField<FEConvolveMatrixComponent>(
                 registry, entity, &AnimatedFEConvolveMatrixComponent::edgeMode, entry.convolve) ||
             SetSeparatedField<FEGaussianBlurComponent, AnimatedFEGaussianBlurComponent>(
                 registry, entity, &AnimatedFEGaussianBlurComponent::edgeMode, entry.blur);
    }
  }
  return true;
}

bool ApplyFilterChannel(Registry& registry, Entity entity, std::string_view name,
                        std::string_view value) {
  if (name != "xChannelSelector" && name != "yChannelSelector") {
    return false;
  }
  using Channel = FEDisplacementMapComponent::Channel;
  static constexpr std::pair<std::string_view, Channel> values[] = {
      {"R", Channel::R}, {"G", Channel::G}, {"B", Channel::B}, {"A", Channel::A}};
  const auto field = name == "xChannelSelector"
                         ? &AnimatedFEDisplacementMapComponent::xChannelSelector
                         : &AnimatedFEDisplacementMapComponent::yChannelSelector;
  (void)SetSeparatedKeyword<FEDisplacementMapComponent>(registry, entity, field, value, values);
  return true;
}

bool IsFilterReferenceAttribute(std::string_view name) {
  return name == "in" || name == "in2" || name == "result";
}

bool ApplyFilterInputReference(Registry& registry, Entity entity, std::string_view name,
                               std::string_view value) {
  if (!IsFilterReferenceAttribute(name) ||
      !registry.any_of<FilterPrimitiveComponent, FEMergeNodeComponent>(entity)) {
    return false;
  }
  if (!registry.ctx().get<AnimationResourceBudget>().reserveOutput(value.size())) {
    return true;
  }
  if (name == "result") {
    return SetSeparatedField<FilterPrimitiveComponent, AnimatedFilterPrimitiveComponent>(
        registry, entity, &AnimatedFilterPrimitiveComponent::result, RcString(value));
  }
  const auto input = FilterInput::FromAttribute(value);
  if (name == "in2") {
    return SetSeparatedField<FilterPrimitiveComponent, AnimatedFilterPrimitiveComponent>(
        registry, entity, &AnimatedFilterPrimitiveComponent::in2, input);
  }
  return SetSeparatedField<FilterPrimitiveComponent, AnimatedFilterPrimitiveComponent>(
             registry, entity, &AnimatedFilterPrimitiveComponent::in, input) ||
         SetSeparatedField<FEMergeNodeComponent>(registry, entity,
                                                 &AnimatedFEMergeNodeComponent::in, input);
}

UTILS_NOINLINE bool ApplyFilterControl(Registry& registry, Entity entity, std::string_view name,
                                       std::string_view value) {
  return ApplyFilterInteger(registry, entity, name, value) ||
         ApplyFilterBoolean(registry, entity, name, value) ||
         ApplyFilterEdgeMode(registry, entity, name, value) ||
         ApplyFilterChannel(registry, entity, name, value) ||
         ApplyFilterInputReference(registry, entity, name, value);
}

bool ApplyCompositeOperator(Registry& registry, Entity entity, std::string_view value) {
  using Operator = FECompositeComponent::Operator;
  static constexpr std::pair<std::string_view, Operator> values[] = {
      {"over", Operator::Over},
      {"in", Operator::In},
      {"out", Operator::Out},
      {"atop", Operator::Atop},
      {"xor", Operator::Xor},
      {"lighter", Operator::Lighter},
      {"arithmetic", Operator::Arithmetic},
  };
  return SetSeparatedKeyword<FECompositeComponent>(
      registry, entity, &AnimatedFECompositeComponent::op, value, values);
}

bool ApplyMorphologyOperator(Registry& registry, Entity entity, std::string_view value) {
  using Operator = FEMorphologyComponent::Operator;
  static constexpr std::pair<std::string_view, Operator> values[] = {
      {"erode", Operator::Erode},
      {"dilate", Operator::Dilate},
  };
  return SetSeparatedKeyword<FEMorphologyComponent>(
      registry, entity, &AnimatedFEMorphologyComponent::op, value, values);
}

bool ApplyFilterOperator(Registry& registry, Entity entity, std::string_view value) {
  return ApplyCompositeOperator(registry, entity, value) ||
         ApplyMorphologyOperator(registry, entity, value);
}

bool ApplyColorMatrixType(Registry& registry, Entity entity, std::string_view value) {
  using Type = FEColorMatrixComponent::Type;
  static constexpr std::pair<std::string_view, Type> values[] = {
      {"matrix", Type::Matrix},
      {"saturate", Type::Saturate},
      {"hueRotate", Type::HueRotate},
      {"luminanceToAlpha", Type::LuminanceToAlpha},
  };
  return SetSeparatedKeyword<FEColorMatrixComponent>(
      registry, entity, &AnimatedFEColorMatrixComponent::type, value, values);
}

bool ApplyFunctionType(Registry& registry, Entity entity, std::string_view value) {
  using Type = FEFuncComponent::FuncType;
  static constexpr std::pair<std::string_view, Type> values[] = {
      {"identity", Type::Identity}, {"table", Type::Table}, {"discrete", Type::Discrete},
      {"linear", Type::Linear},     {"gamma", Type::Gamma},
  };
  return SetSeparatedKeyword<FEFuncComponent>(registry, entity, &AnimatedFEFuncComponent::type,
                                              value, values);
}

bool ApplyTurbulenceType(Registry& registry, Entity entity, std::string_view value) {
  using Type = FETurbulenceComponent::Type;
  static constexpr std::pair<std::string_view, Type> values[] = {
      {"fractalNoise", Type::FractalNoise},
      {"turbulence", Type::Turbulence},
  };
  return SetSeparatedKeyword<FETurbulenceComponent>(
      registry, entity, &AnimatedFETurbulenceComponent::type, value, values);
}

bool ApplyFilterType(Registry& registry, Entity entity, std::string_view value) {
  return ApplyColorMatrixType(registry, entity, value) ||
         ApplyFunctionType(registry, entity, value) || ApplyTurbulenceType(registry, entity, value);
}

bool ApplyBlendMode(Registry& registry, Entity entity, std::string_view value) {
  using Mode = FEBlendComponent::Mode;
  static constexpr std::pair<std::string_view, Mode> values[] = {
      {"normal", Mode::Normal},
      {"multiply", Mode::Multiply},
      {"screen", Mode::Screen},
      {"darken", Mode::Darken},
      {"lighten", Mode::Lighten},
      {"overlay", Mode::Overlay},
      {"color-dodge", Mode::ColorDodge},
      {"color-burn", Mode::ColorBurn},
      {"hard-light", Mode::HardLight},
      {"soft-light", Mode::SoftLight},
      {"difference", Mode::Difference},
      {"exclusion", Mode::Exclusion},
      {"hue", Mode::Hue},
      {"saturation", Mode::Saturation},
      {"color", Mode::Color},
      {"luminosity", Mode::Luminosity},
  };
  return SetSeparatedKeyword<FEBlendComponent>(registry, entity, &AnimatedFEBlendComponent::mode,
                                               value, values);
}

bool ApplyFilterKeyword(Registry& registry, Entity entity, std::string_view name,
                        std::string_view value) {
  return (name == "operator" && ApplyFilterOperator(registry, entity, value)) ||
         (name == "type" && ApplyFilterType(registry, entity, value)) ||
         (name == "mode" && ApplyBlendMode(registry, entity, value));
}

bool ApplyStdDeviation(Registry& registry, Entity entity, std::string_view name,
                       std::string_view value) {
  if (name != "stdDeviation") {
    return false;
  }
  const std::optional<Vector2d> deviation = AnimationNumberPair(value);
  if (!deviation) {
    return true;
  }
  if (!SetSeparatedField<FEGaussianBlurComponent>(
          registry, entity, &AnimatedFEGaussianBlurComponent::stdDeviation, *deviation)) {
    (void)SetSeparatedField<FEDropShadowComponent>(
        registry, entity, &AnimatedFEDropShadowComponent::stdDeviation, *deviation);
  }
  return true;
}

template <typename... AnimatedComponents>
void ClearAnimatedComponentPools(Registry& registry, entt::type_list<AnimatedComponents...>) {
  (ClearAnimatedComponentPool<AnimatedComponents>(registry), ...);
}

}  // namespace

bool ApplyFilterRegionLength(Registry& registry, Entity entity, std::string_view name,
                             Lengthd value) {
  return ApplyRegionLength<FilterComponent, AnimatedFilterComponent>(registry, entity, name, value);
}

bool ApplyFilterUnits(Registry& registry, Entity entity, std::string_view name, bool userSpace) {
  if (name == "filterUnits") {
    return SetSeparatedField<FilterComponent, AnimatedFilterComponent>(
        registry, entity, &AnimatedFilterComponent::filterUnits,
        userSpace ? FilterUnits::UserSpaceOnUse : FilterUnits::ObjectBoundingBox);
  }
  if (name == "primitiveUnits") {
    return SetSeparatedField<FilterComponent, AnimatedFilterComponent>(
        registry, entity, &AnimatedFilterComponent::primitiveUnits,
        userSpace ? PrimitiveUnits::UserSpaceOnUse : PrimitiveUnits::ObjectBoundingBox);
  }
  return false;
}

bool ApplyFilterPrimitiveAttribute(Registry& registry, Entity entity, std::string_view name,
                                   std::string_view value) {
  if (ApplyFilterControl(registry, entity, name, value) ||
      ApplyFilterKeyword(registry, entity, name, value) ||
      ApplyFilterList(registry, entity, name, value) ||
      ApplyFilterPair(registry, entity, name, value) ||
      ApplyStdDeviation(registry, entity, name, value)) {
    return true;
  }
  const std::optional<double> number = Number(value);
  return number && ApplyFilterNumber(registry, entity, name, *number);
}

void ApplyFilterReference(Registry& registry, Entity entity, const std::optional<RcString>& value) {
  if (auto* filter = registry.try_get<FilterComponent>(entity)) {
    filter->href = value ? std::optional(Reference(*value)) : std::nullopt;
  }
  if (auto* image = registry.try_get<FEImageComponent>(entity)) {
    image->href = value.value_or(RcString());
  }
}

void ClearFilterAnimation(Registry& registry) {
  ClearAnimatedComponentPool<AnimatedFilterComponent>(registry);
  ClearAnimatedComponentPools(registry, AnimatedFilterPrimitiveParameters{});
}

bool RemoveFilterAnimation(Registry& registry, Entity entity) {
  const bool hadPrimitiveAttributes =
      RemoveAnimatedComponents(registry, entity, AnimatedFilterPrimitiveParameters{});
  return RemoveAnimatedComponents(registry, entity, entt::type_list<AnimatedFilterComponent>{}) ||
         hadPrimitiveAttributes;
}

}  // namespace donner::svg::components
