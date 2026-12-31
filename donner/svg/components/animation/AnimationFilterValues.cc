#include "donner/svg/components/animation/AnimationFilterValues.h"

#include <utility>
#include <variant>

#include "donner/base/FormatNumber.h"
#include "donner/base/Length.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/animation/AnimationNumericAttributes.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"

namespace donner::svg::components {
namespace {

std::string SerializeValue(double value) {
  return donner::detail::FormatNumberForSVG(value);
}

std::string SerializeValue(int value) {
  return std::to_string(value);
}

std::string SerializeValue(const Lengthd& value) {
  return std::string(std::string_view(value.toRcString()));
}

std::optional<std::string> FilterPrimitiveRegionBaseValue(const FilterPrimitiveComponent& primitive,
                                                          std::string_view name) {
  using Field = std::optional<Lengthd> FilterPrimitiveComponent::*;
  const std::pair<std::string_view, Field> fields[] = {
      {"x", &FilterPrimitiveComponent::x},
      {"y", &FilterPrimitiveComponent::y},
      {"width", &FilterPrimitiveComponent::width},
      {"height", &FilterPrimitiveComponent::height}};
  for (const auto& [attribute, field] : fields) {
    if (attribute == name && (primitive.*field).has_value()) {
      return SerializeValue(*(primitive.*field));
    }
  }
  return std::nullopt;
}

std::string NumberPair(double first, double second) {
  return donner::detail::FormatNumberForSVG(first) + " " +
         donner::detail::FormatNumberForSVG(second);
}

/// The text of an `in` attribute. The implicit previous input is an empty string, so that an
/// underlying sample leaves the binding untouched.
std::string FilterInputBaseValue(const std::optional<FilterInput>& input,
                                 AnimationResourceBudget& budget) {
  if (!input || std::holds_alternative<FilterInput::Previous>(input->value)) {
    return {};
  }
  if (const auto* named = std::get_if<FilterInput::Named>(&input->value)) {
    return budget.reserveSourceBytes(named->name.size()) ? named->name.str() : std::string{};
  }
  switch (std::get<FilterStandardInput>(input->value)) {
    case FilterStandardInput::SourceGraphic: return "SourceGraphic";
    case FilterStandardInput::SourceAlpha: return "SourceAlpha";
    case FilterStandardInput::FillPaint: return "FillPaint";
    case FilterStandardInput::StrokePaint: return "StrokePaint";
    case FilterStandardInput::BackgroundImage: return "BackgroundImage";
    case FilterStandardInput::BackgroundAlpha: return "BackgroundAlpha";
  }
  return {};
}

std::optional<std::string> FilterReferenceBaseValue(Registry& registry, Entity target,
                                                    std::string_view name,
                                                    AnimationResourceBudget& budget) {
  if (const auto* primitive = registry.try_get<FilterPrimitiveComponent>(target)) {
    if (name == "in" || name == "in2") {
      return FilterInputBaseValue(name == "in" ? primitive->in : primitive->in2, budget);
    }
    if (name == "result") {
      return primitive->result && budget.reserveSourceBytes(primitive->result->size())
                 ? primitive->result->str()
                 : std::string{};
    }
  }
  if (name == "in") {
    if (const auto* merge = registry.try_get<FEMergeNodeComponent>(target)) {
      return FilterInputBaseValue(merge->in, budget);
    }
  }
  return std::nullopt;
}

std::optional<std::string> ConvolvePairBaseValue(Registry& registry, Entity target,
                                                 std::string_view name) {
  const auto* convolution = registry.try_get<FEConvolveMatrixComponent>(target);
  if (!convolution) {
    return std::nullopt;
  }
  if (name == "order") {
    return NumberPair(convolution->orderX, convolution->orderY);
  }
  if (name == "kernelUnitLength") {
    const Vector2d length = convolution->kernelUnitLength.value_or(Vector2d(1.0, 1.0));
    return NumberPair(length.x, length.y);
  }
  return std::nullopt;
}

std::optional<std::string> FilterPairBaseValue(Registry& registry, Entity target,
                                               std::string_view name) {
  if (name == "stdDeviation") {
    if (const auto* blur = registry.try_get<FEGaussianBlurComponent>(target)) {
      return NumberPair(blur->stdDeviationX, blur->stdDeviationY);
    }
    if (const auto* shadow = registry.try_get<FEDropShadowComponent>(target)) {
      return NumberPair(shadow->stdDeviationX, shadow->stdDeviationY);
    }
  }
  if (name == "radius") {
    if (const auto* morph = registry.try_get<FEMorphologyComponent>(target)) {
      return NumberPair(morph->radiusX, morph->radiusY);
    }
  }
  if (name == "baseFrequency") {
    if (const auto* noise = registry.try_get<FETurbulenceComponent>(target)) {
      return NumberPair(noise->baseFrequencyX, noise->baseFrequencyY);
    }
  }
  return ConvolvePairBaseValue(registry, target, name);
}

std::optional<std::string> FilterIntegerBaseValue(Registry& registry, Entity target,
                                                  std::string_view name) {
  if (name == "numOctaves") {
    if (const auto* noise = registry.try_get<FETurbulenceComponent>(target)) {
      return SerializeValue(noise->numOctaves);
    }
  }
  const auto* convolution = registry.try_get<FEConvolveMatrixComponent>(target);
  if (!convolution) {
    return std::nullopt;
  }
  if (name == "targetX") {
    return SerializeValue(convolution->targetX.value_or(convolution->orderX / 2));
  }
  if (name == "targetY") {
    return SerializeValue(convolution->targetY.value_or(convolution->orderY / 2));
  }
  return std::nullopt;
}

std::optional<std::string> FilterNumberBaseValue(Registry& registry, Entity target,
                                                 std::string_view name,
                                                 AnimationResourceBudget& budget) {
  if (auto pair = FilterPairBaseValue(registry, target, name)) {
    return pair;
  }
  if (auto integer = FilterIntegerBaseValue(registry, target, name)) {
    return integer;
  }
  if (name == "divisor") {
    if (const auto* convolution = registry.try_get<FEConvolveMatrixComponent>(target);
        convolution && !convolution->divisor) {
      if (!budget.reserveGeometryWork(convolution->kernelMatrix.size())) {
        return std::string{};
      }
      double sum = 0;
      for (double value : convolution->kernelMatrix) {
        sum += value;
      }
      return SerializeValue(sum == 0 ? 1 : sum);
    }
  }
  std::optional<std::string> result;
  VisitAnimationNumberAttribute(
      registry, target, name, [&](const auto& component, auto field, auto) {
        const auto& value = component.*field;
        if constexpr (requires { value.has_value(); }) {
          result = value ? SerializeValue(*value) : std::optional(std::string{});
        } else {
          result = SerializeValue(value);
        }
      });
  return result;
}

}  // namespace

bool IsFilterPrimitive(const Registry& registry, Entity target) {
  return registry.all_of<FilterPrimitiveComponent>(target);
}

std::optional<std::string> FilterRegionBaseValue(Registry& registry, Entity target,
                                                 std::string_view name,
                                                 AnimationResourceBudget& budget,
                                                 InheritanceReferenceReader readReference) {
  if (const auto* primitive = registry.try_get<FilterPrimitiveComponent>(target)) {
    return FilterPrimitiveRegionBaseValue(*primitive, name);
  }
  if (!registry.all_of<FilterComponent>(target)) {
    return std::nullopt;
  }
  using Field = std::optional<Lengthd> FilterComponent::*;
  const std::pair<std::string_view, Field> fields[] = {{"x", &FilterComponent::x},
                                                       {"y", &FilterComponent::y},
                                                       {"width", &FilterComponent::width},
                                                       {"height", &FilterComponent::height}};
  for (const auto& [attribute, field] : fields) {
    if (attribute == name) {
      const Lengthd fallback(name == "x" || name == "y" ? -10 : 120, Lengthd::Unit::Percent);
      return SerializeValue(InheritedResourceField(registry, target, field, budget, readReference)
                                .value_or(fallback));
    }
  }
  return std::nullopt;
}

std::optional<std::string> FilterAttributeBaseValue(Registry& registry, Entity target,
                                                    std::string_view name,
                                                    AnimationResourceBudget& budget) {
  if (auto value = FilterReferenceBaseValue(registry, target, name, budget)) {
    return value;
  }
  return FilterNumberBaseValue(registry, target, name, budget);
}

std::optional<bool> FilterUsesBoundingBoxUnits(Registry& registry, Entity target,
                                               AnimationResourceBudget& budget,
                                               InheritanceReferenceReader readReference) {
  if (registry.all_of<FilterComponent>(target)) {
    return InheritedResourceField(registry, target, &FilterComponent::filterUnits, budget,
                                  readReference, "filterUnits")
               .value_or(FilterUnits::Default) == FilterUnits::ObjectBoundingBox;
  }
  if (registry.all_of<FilterPrimitiveComponent>(target)) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(target);
    if (tree && registry.all_of<FilterComponent>(tree->parent())) {
      return InheritedResourceField(registry, tree->parent(), &FilterComponent::primitiveUnits,
                                    budget, readReference, "primitiveUnits")
                 .value_or(PrimitiveUnits::Default) == PrimitiveUnits::ObjectBoundingBox;
    }
  }
  return std::nullopt;
}

bool HasFilterNumber(Registry& registry, Entity target, std::string_view name) {
  return VisitAnimationNumberAttribute(registry, target, name, [](const auto&, auto, auto) {});
}

std::size_t FilterListCapacity(const Registry& registry, Entity target, std::string_view name) {
  if ((name == "values" && registry.all_of<FEColorMatrixComponent>(target)) ||
      (name == "kernelMatrix" && registry.all_of<FEConvolveMatrixComponent>(target)) ||
      (name == "tableValues" && registry.all_of<FEFuncComponent>(target))) {
    return AnimatedFilterListCapacity(name);
  }
  return 0;
}

int MaximumFilterOrder() {
  return kMaximumFilterConvolveOrder;
}

std::optional<RcString> FilterReferenceValue(const Registry& registry, Entity target) {
  if (const auto* image = registry.try_get<FEImageComponent>(target)) {
    return image->href;
  }
  const auto* filter = registry.try_get<FilterComponent>(target);
  return filter && filter->href ? std::optional(filter->href->href) : std::nullopt;
}

}  // namespace donner::svg::components
