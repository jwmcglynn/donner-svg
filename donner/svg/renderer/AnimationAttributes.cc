#include "donner/svg/renderer/AnimationAttributes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/Utils.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/css/parser/ValueParser.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/PreserveAspectRatioComponent.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationValueMath.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/layout/SymbolComponent.h"
#include "donner/svg/components/layout/ViewBoxComponent.h"
#include "donner/svg/components/paint/ClipPathComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/MarkerComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/components/paint/StopComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextInvalidation.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/parser/AngleParser.h"
#include "donner/svg/parser/CssAttributeText.h"
#include "donner/svg/parser/CssAttributeValue.h"
#include "donner/svg/parser/CssNumberParser.h"
#include "donner/svg/parser/PathParser.h"
#include "donner/svg/parser/PreserveAspectRatioParser.h"
#include "donner/svg/parser/ViewBoxParser.h"
#include "donner/svg/renderer/AnimationFilterAttributes.h"
#include "donner/svg/renderer/AnimationSeparatedFields.h"

namespace donner::svg::components {
namespace {

bool ApplyLinearGradientLength(Registry& registry, Entity entity, std::string_view name,
                               Lengthd length) {
  using Field = std::optional<Lengthd> AnimatedLinearGradientComponent::*;
  static constexpr std::pair<std::string_view, Field> fields[] = {
      {"x1", &AnimatedLinearGradientComponent::x1},
      {"y1", &AnimatedLinearGradientComponent::y1},
      {"x2", &AnimatedLinearGradientComponent::x2},
      {"y2", &AnimatedLinearGradientComponent::y2},
  };
  for (const auto& [fieldName, field] : fields) {
    if (fieldName == name &&
        SetSeparatedField<LinearGradientComponent, AnimatedLinearGradientComponent>(
            registry, entity, field, length)) {
      return true;
    }
  }
  return false;
}

bool ApplyRadialGradientLength(Registry& registry, Entity entity, std::string_view name,
                               Lengthd length) {
  using Field = std::optional<Lengthd> AnimatedRadialGradientComponent::*;
  static constexpr std::pair<std::string_view, Field> fields[] = {
      {"cx", &AnimatedRadialGradientComponent::cx}, {"cy", &AnimatedRadialGradientComponent::cy},
      {"r", &AnimatedRadialGradientComponent::r},   {"fx", &AnimatedRadialGradientComponent::fx},
      {"fy", &AnimatedRadialGradientComponent::fy}, {"fr", &AnimatedRadialGradientComponent::fr},
  };
  for (const auto& [fieldName, field] : fields) {
    if (fieldName == name &&
        SetSeparatedField<RadialGradientComponent, AnimatedRadialGradientComponent>(
            registry, entity, field, length)) {
      return true;
    }
  }
  return false;
}

UTILS_NOINLINE bool ApplyGradientLength(Registry& registry, Entity entity, std::string_view name,
                                        std::string_view value) {
  const auto parsed = parser::ParseLengthAttributeValue(value);
  if (parsed.hasError()) {
    return false;
  }
  const Lengthd length = parsed.result();
  return ApplyLinearGradientLength(registry, entity, name, length) ||
         ApplyRadialGradientLength(registry, entity, name, length);
}

bool ApplyGradientUnits(Registry& registry, Entity entity, std::string_view value) {
  if (!registry.all_of<GradientComponent>(entity)) {
    return false;
  }
  if (const auto user = ParseUserSpaceUnits(value)) {
    return SetSeparatedField<GradientComponent, AnimatedGradientComponent>(
        registry, entity, &AnimatedGradientComponent::gradientUnits,
        *user ? GradientUnits::UserSpaceOnUse : GradientUnits::ObjectBoundingBox);
  }
  return true;
}

bool ApplyGradientSpreadMethod(Registry& registry, Entity entity, std::string_view value) {
  if (!registry.all_of<GradientComponent>(entity)) {
    return false;
  }
  static constexpr std::pair<std::string_view, GradientSpreadMethod> values[] = {
      {"pad", GradientSpreadMethod::Pad},
      {"reflect", GradientSpreadMethod::Reflect},
      {"repeat", GradientSpreadMethod::Repeat},
  };
  const RcString keyword = parser::KeywordText(value);
  for (const auto& [candidate, parsed] : values) {
    if (keyword == candidate) {
      return SetSeparatedField<GradientComponent, AnimatedGradientComponent>(
          registry, entity, &AnimatedGradientComponent::spreadMethod, parsed);
    }
  }
  return true;
}

UTILS_NOINLINE bool ApplyDiscreteAttribute(Registry& registry, Entity entity, std::string_view name,
                                           std::string_view value) {
  if (name == "gradientUnits") {
    return ApplyGradientUnits(registry, entity, value);
  }
  if (name == "spreadMethod") {
    return ApplyGradientSpreadMethod(registry, entity, value);
  }
  return false;
}

bool ApplyPatternLength(Registry& registry, Entity entity, std::string_view name, Lengthd value) {
  return ApplyRegionLength<PatternComponent, AnimatedPatternComponent>(registry, entity, name,
                                                                       value);
}

UTILS_NOINLINE bool ApplyLayoutLength(Registry& registry, Entity entity, std::string_view name,
                                      std::string_view value) {
  static constexpr std::array<std::string_view, 4> attributes = {"x", "y", "width", "height"};
  if (std::find(attributes.begin(), attributes.end(), name) == attributes.end()) {
    return false;
  }
  const auto lengths = ParseAnimationLengths(value);
  if (!lengths || lengths->size() != 1) {
    return false;
  }
  const Lengthd length = lengths->front();
  return ApplyRegionLength<MaskComponent, AnimatedMaskComponent>(registry, entity, name, length) ||
         ApplyFilterRegionLength(registry, entity, name, length) ||
         ApplyPatternLength(registry, entity, name, length);
}

bool ApplyTextLengthAdjust(Registry& registry, Entity entity, std::string_view value) {
  const RcString keyword = parser::KeywordText(value);
  if (keyword == "spacing" || keyword == "spacingAndGlyphs") {
    return SetSeparatedField<TextComponent, AnimatedTextComponent>(
        registry, entity, &AnimatedTextComponent::lengthAdjust,
        keyword == "spacing" ? LengthAdjust::Spacing : LengthAdjust::SpacingAndGlyphs);
  }
  return true;
}

UTILS_NOINLINE bool ApplyLayoutEnumeration(Registry& registry, Entity entity, std::string_view name,
                                           std::string_view value) {
  if (name == "lengthAdjust") {
    return ApplyTextLengthAdjust(registry, entity, value);
  }
  const auto user = name.ends_with("Units") ? ParseUserSpaceUnits(value) : std::nullopt;
  if (!user) {
    return false;
  }
  if (name == "patternUnits") {
    return SetSeparatedField<PatternComponent, AnimatedPatternComponent>(
        registry, entity, &AnimatedPatternComponent::patternUnits,
        *user ? PatternUnits::UserSpaceOnUse : PatternUnits::ObjectBoundingBox);
  }
  if (name == "patternContentUnits") {
    return SetSeparatedField<PatternComponent, AnimatedPatternComponent>(
        registry, entity, &AnimatedPatternComponent::patternContentUnits,
        *user ? PatternContentUnits::UserSpaceOnUse : PatternContentUnits::ObjectBoundingBox);
  }
  return ApplyFilterUnits(registry, entity, name, *user);
}

template <typename BaseComponent, typename AnimatedComponent>
bool ApplyReferenceLength(
    Registry& registry, Entity entity, std::string_view name, std::string_view value,
    std::initializer_list<std::pair<std::string_view, std::optional<Lengthd> AnimatedComponent::*>>
        fields) {
  if (!registry.all_of<BaseComponent>(entity)) {
    return false;
  }
  for (const auto& [fieldName, field] : fields) {
    if (fieldName != name) {
      continue;
    }
    if (const auto length = ParseAnimationLength(name, value)) {
      (void)SetSeparatedField<BaseComponent, AnimatedComponent>(registry, entity, field, *length);
    }
    return true;
  }
  return false;
}

UTILS_NOINLINE bool ApplyViewportReferenceLength(Registry& registry, Entity entity,
                                                 std::string_view name, std::string_view value) {
  return ApplyReferenceLength<SymbolComponent, AnimatedSymbolComponent>(
      registry, entity, name, value,
      {{"refX", &AnimatedSymbolComponent::refX}, {"refY", &AnimatedSymbolComponent::refY}});
}

bool ApplyMarkerUnits(Registry& registry, Entity entity, std::string_view value) {
  const RcString keyword = parser::KeywordText(value);
  if (keyword != "strokeWidth" && keyword != "userSpaceOnUse") {
    return false;
  }
  return SetSeparatedField<MarkerComponent, AnimatedMarkerComponent>(
      registry, entity, &AnimatedMarkerComponent::markerUnits,
      keyword == "strokeWidth" ? MarkerUnits::StrokeWidth : MarkerUnits::UserSpaceOnUse);
}

bool ApplyMarkerOrientValue(Registry& registry, Entity entity, std::string_view value) {
  if (!registry.all_of<MarkerComponent>(entity)) {
    return false;
  }
  const RcString keyword = parser::KeywordText(value);
  if (keyword == "auto" || keyword == "auto-start-reverse") {
    return SetSeparatedField<MarkerComponent, AnimatedMarkerComponent>(
        registry, entity, &AnimatedMarkerComponent::orient,
        keyword == "auto" ? MarkerOrient::Auto() : MarkerOrient::AutoStartReverse());
  }
  const auto tokens = css::parser::ValueParser::Parse(value);
  if (tokens.size() == 1) {
    const auto angle =
        parser::ParseAngle(tokens.front(), parser::AngleParseOptions::AllowNumbersInDegrees);
    if (angle.hasResult() && std::isfinite(angle.result())) {
      return SetSeparatedField<MarkerComponent, AnimatedMarkerComponent>(
          registry, entity, &AnimatedMarkerComponent::orient,
          MarkerOrient::AngleRadians(angle.result()));
    }
  }
  return true;
}

UTILS_NOINLINE bool ApplyMarkerOrientation(Registry& registry, Entity entity, std::string_view name,
                                           std::string_view value) {
  if (name == "markerUnits") {
    return ApplyMarkerUnits(registry, entity, value);
  }
  return name == "orient" && ApplyMarkerOrientValue(registry, entity, value);
}

bool ApplyMaskOrClipUnits(Registry& registry, Entity entity, std::string_view name,
                          std::string_view value) {
  const auto user = name.ends_with("Units") ? ParseUserSpaceUnits(value) : std::nullopt;
  if (!user) {
    return false;
  }
  if (name == "maskUnits") {
    return SetSeparatedField<MaskComponent, AnimatedMaskComponent>(
        registry, entity, &AnimatedMaskComponent::maskUnits,
        *user ? MaskUnits::UserSpaceOnUse : MaskUnits::ObjectBoundingBox);
  }
  if (name == "maskContentUnits") {
    return SetSeparatedField<MaskComponent, AnimatedMaskComponent>(
        registry, entity, &AnimatedMaskComponent::maskContentUnits,
        *user ? MaskContentUnits::UserSpaceOnUse : MaskContentUnits::ObjectBoundingBox);
  }
  if (name == "clipPathUnits") {
    return SetSeparatedField<ClipPathComponent, AnimatedClipPathComponent>(
        registry, entity, &AnimatedClipPathComponent::clipPathUnits,
        *user ? ClipPathUnits::UserSpaceOnUse : ClipPathUnits::ObjectBoundingBox);
  }
  return false;
}

bool ApplyTextPathSide(Registry& registry, Entity entity, std::string_view value) {
  const RcString keyword = parser::KeywordText(value);
  if (keyword != "left" && keyword != "right") {
    return true;
  }
  return SetSeparatedField<TextPathComponent, AnimatedTextPathComponent>(
      registry, entity, &AnimatedTextPathComponent::side,
      keyword == "left" ? TextPathSide::Left : TextPathSide::Right);
}

bool ApplyTextPathMethod(Registry& registry, Entity entity, std::string_view value) {
  const RcString keyword = parser::KeywordText(value);
  if (keyword != "align" && keyword != "stretch") {
    return true;
  }
  return SetSeparatedField<TextPathComponent, AnimatedTextPathComponent>(
      registry, entity, &AnimatedTextPathComponent::method,
      keyword == "align" ? TextPathMethod::Align : TextPathMethod::Stretch);
}

bool ApplyTextPathSpacing(Registry& registry, Entity entity, std::string_view value) {
  const RcString keyword = parser::KeywordText(value);
  if (keyword != "auto" && keyword != "exact") {
    return true;
  }
  return SetSeparatedField<TextPathComponent, AnimatedTextPathComponent>(
      registry, entity, &AnimatedTextPathComponent::spacing,
      keyword == "auto" ? TextPathSpacing::Auto : TextPathSpacing::Exact);
}

bool ApplyTextPathAttribute(Registry& registry, Entity entity, std::string_view name,
                            std::string_view value) {
  if (!registry.all_of<TextPathComponent>(entity)) {
    return false;
  }
  if (name == "side") {
    return ApplyTextPathSide(registry, entity, value);
  }
  if (name == "method") {
    return ApplyTextPathMethod(registry, entity, value);
  }
  if (name == "spacing") {
    return ApplyTextPathSpacing(registry, entity, value);
  }
  return false;
}

bool ApplyTextPathGeometry(Registry& registry, Entity entity, std::string_view name,
                           std::string_view value) {
  if (name != "path" || !registry.all_of<TextPathComponent>(entity)) {
    return false;
  }
  auto& budget = registry.ctx().get<AnimationResourceBudget>();
  if (value.size() > AnimationResourceBudget::kMaximumPathValueBytes ||
      !budget.reserveGeometryWork(value.size())) {
    return true;
  }
  auto parsed = parser::PathParser::Parse(value);
  if (parsed.hasError() || parsed.result().empty()) {
    return true;
  }
  return SetSeparatedField<TextPathComponent, AnimatedTextPathComponent>(
      registry, entity, &AnimatedTextPathComponent::inlinePath,
      std::optional<Path>(std::move(parsed.result())));
}

bool IsViewBoxTarget(ElementType type) {
  switch (type) {
    case ElementType::SVG:
    case ElementType::Symbol:
    case ElementType::Marker:
    case ElementType::Pattern:
    case ElementType::View: return true;
    default: return false;
  }
}

bool ApplyViewBoxOverride(Registry& registry, Entity entity, ElementType type,
                          std::string_view value) {
  if (!IsViewBoxTarget(type)) {
    return false;
  }
  const auto parsed = parser::ViewBoxParser::Parse(value);
  if (parsed.hasResult()) {
    (void)EmplaceSeparatedField(registry, entity, &AnimatedViewBoxComponent::viewBox,
                                parsed.result());
  }
  return true;
}

bool ApplyPreserveAspectRatioOverride(Registry& registry, Entity entity, ElementType type,
                                      std::string_view value) {
  const auto parsed = parser::PreserveAspectRatioParser::Parse(value);
  if (parsed.hasError()) {
    return true;
  }
  if (IsViewBoxTarget(type) || type == ElementType::Image || type == ElementType::FeImage) {
    return EmplaceSeparatedField(registry, entity,
                                 &AnimatedPreserveAspectRatioComponent::preserveAspectRatio,
                                 parsed.result());
  }
  return false;
}

bool ApplyViewportGeometry(Registry& registry, Entity entity, std::string_view name,
                           std::string_view value) {
  const auto* type = registry.try_get<ElementTypeComponent>(entity);
  if (!type) {
    return false;
  }
  if (name == "viewBox") {
    return ApplyViewBoxOverride(registry, entity, type->type(), value);
  }
  return name == "preserveAspectRatio" &&
         ApplyPreserveAspectRatioOverride(registry, entity, type->type(), value);
}

UTILS_NOINLINE bool ApplyLayoutAttribute(Registry& registry, Entity entity, std::string_view name,
                                         std::string_view value) {
  if (ApplyLayoutLength(registry, entity, name, value) ||
      ApplyLayoutEnumeration(registry, entity, name, value)) {
    return true;
  }
  if (ApplyViewportReferenceLength(registry, entity, name, value) ||
      ApplyMarkerOrientation(registry, entity, name, value) ||
      ApplyMaskOrClipUnits(registry, entity, name, value)) {
    return true;
  }
  return ApplyTextPathAttribute(registry, entity, name, value) ||
         ApplyTextPathGeometry(registry, entity, name, value) ||
         ApplyViewportGeometry(registry, entity, name, value);
}

bool ApplyStopOffset(Registry& registry, Entity entity, std::string_view name,
                     std::string_view value) {
  if (name != "offset" || !registry.all_of<StopComponent>(entity)) {
    return false;
  }
  const auto offset = parser::ParseFractionAttributeValue(value);
  if (offset.hasResult() &&
      SetSeparatedField<StopComponent, AnimatedStopComponent>(
          registry, entity, &AnimatedStopComponent::offset, static_cast<float>(offset.result()))) {
    registry.remove<ComputedStopComponent>(entity);
  }
  return true;
}

void ApplyAttribute(Registry& registry, Entity entity, std::string_view name,
                    std::string_view value) {
  if (ApplyLayoutAttribute(registry, entity, name, value)) {
    LayoutSystem().invalidate(EntityHandle(registry, entity),
                              /*viewportChanged=*/name == "viewBox");
    InvalidateAnimatedText(registry, entity);
    return;
  }
  if (!ApplyDiscreteAttribute(registry, entity, name, value) &&
      !ApplyGradientLength(registry, entity, name, value) &&
      !ApplyStopOffset(registry, entity, name, value)) {
    (void)ApplyFilterPrimitiveAttribute(registry, entity, name, value);
  }
}

void ClearAnimatedStopPool(Registry& registry) {
  for (const Entity entity : registry.view<AnimatedStopComponent>()) {
    registry.remove<ComputedStopComponent>(entity);
  }
  registry.clear<AnimatedStopComponent>();
}

void ClearAllSeparatedAnimationAttributes(Registry& registry) {
  ClearAnimatedComponentPool<AnimatedPreserveAspectRatioComponent>(registry);
  ClearAnimatedComponentPool<AnimatedViewBoxComponent>(registry, /*viewportChanged=*/true);
  ClearAnimatedComponentPool<AnimatedSymbolComponent>(registry);
  ClearAnimatedComponentPool<AnimatedPatternComponent>(registry);
  ClearAnimatedComponentPool<AnimatedGradientComponent>(registry);
  ClearAnimatedComponentPool<AnimatedLinearGradientComponent>(registry);
  ClearAnimatedComponentPool<AnimatedRadialGradientComponent>(registry);
  ClearAnimatedStopPool(registry);
  ClearAnimatedComponentPool<AnimatedMaskComponent>(registry);
  ClearAnimatedComponentPool<AnimatedClipPathComponent>(registry);
  ClearAnimatedComponentPool<AnimatedMarkerComponent>(registry);
  ClearFilterAnimation(registry);
  ClearAnimatedComponentPool<AnimatedTextComponent>(registry);
  ClearAnimatedComponentPool<AnimatedTextPathComponent>(registry);
}

void ClearEntitySeparatedAnimationAttributes(Registry& registry, Entity entity) {
  const bool hadViewBox = registry.all_of<AnimatedViewBoxComponent>(entity);
  const bool hadStop = registry.all_of<AnimatedStopComponent>(entity);
  const bool hadFilterAttributes = RemoveFilterAnimation(registry, entity);
  const bool hadOther = RemoveAnimatedComponents(
      registry, entity,
      entt::type_list<AnimatedPreserveAspectRatioComponent, AnimatedViewBoxComponent,
                      AnimatedSymbolComponent, AnimatedPatternComponent, AnimatedGradientComponent,
                      AnimatedLinearGradientComponent, AnimatedRadialGradientComponent,
                      AnimatedStopComponent, AnimatedMaskComponent, AnimatedClipPathComponent,
                      AnimatedMarkerComponent, AnimatedTextComponent, AnimatedTextPathComponent>{});
  if (!hadFilterAttributes && !hadOther) {
    return;
  }
  if (hadStop) {
    registry.remove<ComputedStopComponent>(entity);
  }
  LayoutSystem().invalidate(EntityHandle(registry, entity), hadViewBox);
  InvalidateAnimatedText(registry, entity);
}

}  // namespace

void RestoreAnimationAttributes(Registry& registry, Entity target) {
  if (target != entt::null) {
    ClearEntitySeparatedAnimationAttributes(registry, target);
  } else {
    ClearAllSeparatedAnimationAttributes(registry);
  }
}

bool ApplyAnimationAttributes(Registry& registry) {
  ClearAllSeparatedAnimationAttributes(registry);
  for (auto [entity, values] : registry.view<AnimatedValuesComponent>().each()) {
    for (const auto& [name, value] : values.overrides) {
      ApplyAttribute(registry, entity, name, value);
      if (registry.ctx().get<AnimationResourceBudget>().rejected()) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace donner::svg::components
