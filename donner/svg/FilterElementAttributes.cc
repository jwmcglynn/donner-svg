#include <array>
#include <cstddef>
#include <entt/entity/fwd.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/RcString.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/ElementAttributeParsing.h"
#include "donner/svg/FilterElements.h"
#include "donner/svg/components/filter/FilterAttributeParser.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterGraph.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/filter/FilterUnits.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/parser/CssAttributeValue.h"

namespace donner::svg::details {

using parser::IsKeyword;
using xml::XMLQualifiedNameRef;

namespace {

/**
 * Parse the `in` attribute value into a \ref FilterInput.
 *
 * Standard keywords: SourceGraphic, SourceAlpha, FillPaint, StrokePaint, BackgroundImage and
 * BackgroundAlpha. Any other non-empty string is treated as a named result reference.
 *
 * BackgroundImage and BackgroundAlpha read the Filter Effects backdrop, what the nearest isolation
 * group painted beneath the element. The SVG 1.1 `enable-background` snapshot they once read was
 * removed in SVG 2 and is not implemented.
 *
 * @param value Attribute value.
 * @return The parsed FilterInput.
 */
components::FilterInput ParseFilterInput(std::string_view value) {
  return components::FilterInput::FromAttribute(value);
}

/// \ref ParseFilterInput, where an empty value means the attribute is absent. Filter Effects
/// treats a reference to a result that does not exist like an unspecified input.
std::optional<components::FilterInput> ParseOptionalFilterInput(std::string_view value) {
  if (value.empty()) {
    return std::nullopt;
  }
  return ParseFilterInput(value);
}

/**
 * Parses the `in`, `in2`, and `result` attributes common to all filter primitives.
 * Returns true if the attribute was handled.
 *
 * @param element The filter primitive element to set the values on.
 * @param name The attribute name.
 * @param value The attribute value.
 * @return True if the attribute was `in`, `in2`, or `result`.
 */
bool ParseFilterPrimitiveAttributes(SVGElement& element, const XMLQualifiedNameRef& name,
                                    std::string_view value) {
  auto& primitive = element.unsafeEntityHandle().get<components::FilterPrimitiveComponent>();
  if (name == XMLQualifiedNameRef("in")) {
    primitive.in = ParseOptionalFilterInput(value);
    return true;
  }
  if (name == XMLQualifiedNameRef("in2")) {
    primitive.in2 = ParseOptionalFilterInput(value);
    return true;
  }
  if (name == XMLQualifiedNameRef("result")) {
    primitive.result = value.empty() ? std::nullopt : std::optional<RcString>(RcString(value));
    return true;
  }
  return false;
}

/**
 * Parses an attribute that is specific to one kind of filter element into its \p Component.
 *
 * @param element The filter element, which must have a \p Component.
 * @param name The attribute name.
 * @param value The attribute value.
 * @return True if the element has its own meaning for the attribute.
 */
template <typename Component>
bool ParseFilterElementAttribute(SVGElement& element, const XMLQualifiedNameRef& name,
                                 std::string_view value) {
  return name.namespacePrefix.empty() &&
         components::ParseFilterAttribute(element.unsafeEntityHandle().get<Component>(), name.name,
                                          value);
}

/**
 * Parses `x`, `y`, `width` and `height` of a filter or filter primitive into \p region, a
 * component whose region fields are optional. A value that does not parse leaves the field unset,
 * as it is when the attribute is absent, so parsing an empty value restores the default.
 *
 * @return True if the attribute was one of the four.
 */
template <typename Region>
bool ParseFilterRegionAttribute(AttributeParseContext& context, Region& region,
                                const XMLQualifiedNameRef& name, std::string_view value) {
  std::optional<Lengthd>* field = nullptr;
  if (name == XMLQualifiedNameRef("x")) {
    field = &region.x;
  } else if (name == XMLQualifiedNameRef("y")) {
    field = &region.y;
  } else if (name == XMLQualifiedNameRef("width")) {
    field = &region.width;
  } else if (name == XMLQualifiedNameRef("height")) {
    field = &region.height;
  } else {
    return false;
  }
  *field = value.empty() ? std::nullopt : ParseLengthAttribute(context, value);
  return true;
}

/// \ref ParseFilterRegionAttribute for a filter primitive's subregion.
bool ParsePrimitiveSubregion(AttributeParseContext& context, SVGElement& element,
                             const XMLQualifiedNameRef& name, std::string_view value) {
  return ParseFilterRegionAttribute(
      context, element.unsafeEntityHandle().get<components::FilterPrimitiveComponent>(), name,
      value);
}

template <typename T>
std::optional<ParseDiagnostic> ParseAttribute(AttributeParseContext& context, T element,
                                              const XMLQualifiedNameRef& name,
                                              std::string_view value);

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFilterElement>(AttributeParseContext& context,
                                                                SVGFilterElement element,
                                                                const XMLQualifiedNameRef& name,
                                                                std::string_view value) {
  if (ParseFilterRegionAttribute(
          context, element.unsafeEntityHandle().get<components::FilterComponent>(), name, value)) {
    return std::nullopt;
  } else if (name == XMLQualifiedNameRef("filterUnits")) {
    auto& filter = element.unsafeEntityHandle().get<components::FilterComponent>();
    filter.filterUnits.reset();
    if (IsKeyword(value, "userSpaceOnUse")) {
      filter.filterUnits = FilterUnits::UserSpaceOnUse;
    } else if (IsKeyword(value, "objectBoundingBox")) {
      filter.filterUnits = FilterUnits::ObjectBoundingBox;
    } else if (!value.empty()) {
      ParseDiagnostic err;
      err.reason = "Invalid filterUnits value '" + std::string(value) + "'";
      context.addSubparserWarning(std::move(err), value);
    }
  } else if (name == XMLQualifiedNameRef("primitiveUnits")) {
    auto& filter = element.unsafeEntityHandle().get<components::FilterComponent>();
    filter.primitiveUnits.reset();
    if (IsKeyword(value, "userSpaceOnUse")) {
      filter.primitiveUnits = PrimitiveUnits::UserSpaceOnUse;
    } else if (IsKeyword(value, "objectBoundingBox")) {
      filter.primitiveUnits = PrimitiveUnits::ObjectBoundingBox;
    } else if (!value.empty()) {
      ParseDiagnostic err;
      err.reason = "Invalid primitiveUnits value '" + std::string(value) + "'";
      context.addSubparserWarning(std::move(err), value);
    }
  } else if (name == XMLQualifiedNameRef("color-interpolation-filters")) {
    auto& filter = element.unsafeEntityHandle().get<components::FilterComponent>();
    filter.colorInterpolationFilters.reset();
    if (IsKeyword(value, "sRGB")) {
      filter.colorInterpolationFilters = ColorInterpolationFilters::SRGB;
    } else if (IsKeyword(value, "linearRGB")) {
      filter.colorInterpolationFilters = ColorInterpolationFilters::LinearRGB;
    }
  } else if (IsPlainOrXLinkHref(element, name)) {
    if (!IsOverriddenXLinkHref(element, name)) {
      auto& filter = element.unsafeEntityHandle().get<components::FilterComponent>();
      filter.href =
          value.empty() ? std::nullopt : std::optional<Reference>(Reference(RcString(value)));
    }
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEGaussianBlurElement>(
    AttributeParseContext& context, SVGFEGaussianBlurElement element,
    const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (name == XMLQualifiedNameRef("stdDeviation")) {
    const components::FEGaussianBlurComponent defaults;
    auto& feBlur =
        element.unsafeEntityHandle().get_or_emplace<components::FEGaussianBlurComponent>();
    feBlur.stdDeviationX = defaults.stdDeviationX;
    feBlur.stdDeviationY = defaults.stdDeviationY;
    if (const std::optional<Vector2d> stdDeviation = components::ParseFilterNumberPair(value)) {
      feBlur.stdDeviationX = stdDeviation->x;
      feBlur.stdDeviationY = stdDeviation->y;
    } else {
      ParseDiagnostic err;
      err.reason = "Invalid stdDeviation value '" + std::string(value) + "'";
      context.addSubparserWarning(std::move(err), value);
    }
  } else if (ParseFilterElementAttribute<components::FEGaussianBlurComponent>(element, name,
                                                                              value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEBlendElement>(AttributeParseContext& context,
                                                                 SVGFEBlendElement element,
                                                                 const XMLQualifiedNameRef& name,
                                                                 std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (name == XMLQualifiedNameRef("mode")) {
    element.unsafeEntityHandle().get<components::FEBlendComponent>().mode =
        components::FEBlendComponent::ModeFromAttribute(value);
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEComponentTransferElement>(
    AttributeParseContext& context, SVGFEComponentTransferElement element,
    const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEFuncRElement>(AttributeParseContext& context,
                                                                 SVGFEFuncRElement element,
                                                                 const XMLQualifiedNameRef& name,
                                                                 std::string_view value) {
  if (ParseFilterElementAttribute<components::FEFuncComponent>(element, name, value)) {
    return std::nullopt;
  }
  return ParseCommonAttribute(context, element, name, value);
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEFuncGElement>(AttributeParseContext& context,
                                                                 SVGFEFuncGElement element,
                                                                 const XMLQualifiedNameRef& name,
                                                                 std::string_view value) {
  if (ParseFilterElementAttribute<components::FEFuncComponent>(element, name, value)) {
    return std::nullopt;
  }
  return ParseCommonAttribute(context, element, name, value);
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEFuncBElement>(AttributeParseContext& context,
                                                                 SVGFEFuncBElement element,
                                                                 const XMLQualifiedNameRef& name,
                                                                 std::string_view value) {
  if (ParseFilterElementAttribute<components::FEFuncComponent>(element, name, value)) {
    return std::nullopt;
  }
  return ParseCommonAttribute(context, element, name, value);
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEFuncAElement>(AttributeParseContext& context,
                                                                 SVGFEFuncAElement element,
                                                                 const XMLQualifiedNameRef& name,
                                                                 std::string_view value) {
  if (ParseFilterElementAttribute<components::FEFuncComponent>(element, name, value)) {
    return std::nullopt;
  }
  return ParseCommonAttribute(context, element, name, value);
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEColorMatrixElement>(
    AttributeParseContext& context, SVGFEColorMatrixElement element,
    const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterElementAttribute<components::FEColorMatrixComponent>(element, name,
                                                                             value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFECompositeElement>(
    AttributeParseContext& context, SVGFECompositeElement element, const XMLQualifiedNameRef& name,
    std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (name == XMLQualifiedNameRef("operator")) {
    element.unsafeEntityHandle().get<components::FECompositeComponent>().op =
        components::FECompositeComponent::OperatorFromAttribute(value);
  } else if (name == XMLQualifiedNameRef("k1")) {
    element.unsafeEntityHandle().get<components::FECompositeComponent>().k1 =
        components::ParseFilterNumber(value).value_or(components::FECompositeComponent().k1);
  } else if (name == XMLQualifiedNameRef("k2")) {
    element.unsafeEntityHandle().get<components::FECompositeComponent>().k2 =
        components::ParseFilterNumber(value).value_or(components::FECompositeComponent().k2);
  } else if (name == XMLQualifiedNameRef("k3")) {
    element.unsafeEntityHandle().get<components::FECompositeComponent>().k3 =
        components::ParseFilterNumber(value).value_or(components::FECompositeComponent().k3);
  } else if (name == XMLQualifiedNameRef("k4")) {
    element.unsafeEntityHandle().get<components::FECompositeComponent>().k4 =
        components::ParseFilterNumber(value).value_or(components::FECompositeComponent().k4);
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEDropShadowElement>(
    AttributeParseContext& context, SVGFEDropShadowElement element, const XMLQualifiedNameRef& name,
    std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterElementAttribute<components::FEDropShadowComponent>(element, name, value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEFloodElement>(AttributeParseContext& context,
                                                                 SVGFEFloodElement element,
                                                                 const XMLQualifiedNameRef& name,
                                                                 std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEMorphologyElement>(
    AttributeParseContext& context, SVGFEMorphologyElement element, const XMLQualifiedNameRef& name,
    std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterElementAttribute<components::FEMorphologyComponent>(element, name, value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEDisplacementMapElement>(
    AttributeParseContext& context, SVGFEDisplacementMapElement element,
    const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterElementAttribute<components::FEDisplacementMapComponent>(element, name,
                                                                                 value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEImageElement>(AttributeParseContext& context,
                                                                 SVGFEImageElement element,
                                                                 const XMLQualifiedNameRef& name,
                                                                 std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (IsPlainOrXLinkHref(element, name)) {
    if (!IsOverriddenXLinkHref(element, name)) {
      auto& comp = element.unsafeEntityHandle().get<components::FEImageComponent>();
      comp.href = RcString(value);
      // INVARIANT: Also set on ImageComponent so ResourceManagerContext loads the image.
      if (value.empty()) {
        element.unsafeEntityHandle().remove<components::ImageComponent>();
      } else {
        element.unsafeEntityHandle().get_or_emplace<components::ImageComponent>().href =
            RcString(value);
      }
    }
  } else if (ParseFilterElementAttribute<components::FEImageComponent>(element, name, value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEDiffuseLightingElement>(
    AttributeParseContext& context, SVGFEDiffuseLightingElement element,
    const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterElementAttribute<components::FEDiffuseLightingComponent>(element, name,
                                                                                 value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFESpecularLightingElement>(
    AttributeParseContext& context, SVGFESpecularLightingElement element,
    const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterElementAttribute<components::FESpecularLightingComponent>(element, name,
                                                                                  value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEDistantLightElement>(
    AttributeParseContext& context, SVGFEDistantLightElement element,
    const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParseFilterElementAttribute<components::LightSourceComponent>(element, name, value)) {
    return std::nullopt;
  }
  return ParseCommonAttribute(context, element, name, value);
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEPointLightElement>(
    AttributeParseContext& context, SVGFEPointLightElement element, const XMLQualifiedNameRef& name,
    std::string_view value) {
  if (ParseFilterElementAttribute<components::LightSourceComponent>(element, name, value)) {
    return std::nullopt;
  }
  return ParseCommonAttribute(context, element, name, value);
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFESpotLightElement>(
    AttributeParseContext& context, SVGFESpotLightElement element, const XMLQualifiedNameRef& name,
    std::string_view value) {
  if (ParseFilterElementAttribute<components::LightSourceComponent>(element, name, value)) {
    return std::nullopt;
  }
  return ParseCommonAttribute(context, element, name, value);
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEConvolveMatrixElement>(
    AttributeParseContext& context, SVGFEConvolveMatrixElement element,
    const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterElementAttribute<components::FEConvolveMatrixComponent>(element, name,
                                                                                value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFETurbulenceElement>(
    AttributeParseContext& context, SVGFETurbulenceElement element, const XMLQualifiedNameRef& name,
    std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterElementAttribute<components::FETurbulenceComponent>(element, name, value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFETileElement>(AttributeParseContext& context,
                                                                SVGFETileElement element,
                                                                const XMLQualifiedNameRef& name,
                                                                std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEOffsetElement>(AttributeParseContext& context,
                                                                  SVGFEOffsetElement element,
                                                                  const XMLQualifiedNameRef& name,
                                                                  std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else if (name == XMLQualifiedNameRef("dx")) {
    const std::optional<double> dx = components::ParseFilterNumber(value);
    element.unsafeEntityHandle().get_or_emplace<components::FEOffsetComponent>().dx =
        dx.value_or(components::FEOffsetComponent().dx);
  } else if (name == XMLQualifiedNameRef("dy")) {
    const std::optional<double> dy = components::ParseFilterNumber(value);
    element.unsafeEntityHandle().get_or_emplace<components::FEOffsetComponent>().dy =
        dy.value_or(components::FEOffsetComponent().dy);
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEMergeElement>(AttributeParseContext& context,
                                                                 SVGFEMergeElement element,
                                                                 const XMLQualifiedNameRef& name,
                                                                 std::string_view value) {
  if (ParsePrimitiveSubregion(context, element, name, value)) {
    return std::nullopt;
  } else if (ParseFilterPrimitiveAttributes(element, name, value)) {
    return std::nullopt;
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

template <>
std::optional<ParseDiagnostic> ParseAttribute<SVGFEMergeNodeElement>(
    AttributeParseContext& context, SVGFEMergeNodeElement element, const XMLQualifiedNameRef& name,
    std::string_view value) {
  if (name == XMLQualifiedNameRef("in")) {
    element.unsafeEntityHandle().get<components::FEMergeNodeComponent>().in =
        ParseOptionalFilterInput(value);
  } else {
    return ParseCommonAttribute(context, element, name, value);
  }

  return std::nullopt;
}

using ParseFilterAttributeFn = std::optional<ParseDiagnostic> (*)(AttributeParseContext&,
                                                                  SVGElement&,
                                                                  const XMLQualifiedNameRef&,
                                                                  std::string_view);

/// Attribute handlers of the filter elements, indexed by \ref ElementType.
template <typename... Types>
constexpr std::array<ParseFilterAttributeFn, kElementTypeCount> BuildParseFilterAttributeTable(
    entt::type_list<Types...>) {
  std::array<ParseFilterAttributeFn, kElementTypeCount> table = {};
  ((table[static_cast<std::size_t>(Types::Type)] =
        [](AttributeParseContext& context, SVGElement& element, const XMLQualifiedNameRef& name,
           std::string_view value) {
          return ParseAttribute<Types>(context, element.cast<Types>(), name, value);
        }),
   ...);
  return table;
}

}  // namespace

std::optional<ParseDiagnostic> ApplyFilterElementAttribute(AttributeParseContext& context,
                                                           SVGElement& element,
                                                           const XMLQualifiedNameRef& name,
                                                           std::string_view value) {
  static constexpr auto kTable = BuildParseFilterAttributeTable(FilterSVGElements());
  return kTable[static_cast<std::size_t>(element.type())](context, element, name, value);
}

}  // namespace donner::svg::details
