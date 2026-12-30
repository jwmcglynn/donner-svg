#include "donner/svg/FilterElements.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <entt/entity/fwd.hpp>
#include <utility>

#include "donner/svg/AllSVGElements.h"
#include "donner/svg/ComponentCopy.h"
#include "donner/svg/ElementFactory.h"
#include "donner/svg/FilterAttributes.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"

namespace donner::svg::details {

namespace {

/// Creators of the filter elements, indexed by \ref ElementType.
template <typename... Types>
constexpr std::array<ElementCreator, kElementTypeCount> MakeFilterCreators(
    entt::type_list<Types...>) {
  std::array<ElementCreator, kElementTypeCount> creators = {};
  ((creators[static_cast<std::size_t>(Types::Type)] = [](EntityHandle handle) -> SVGElement {
     return ElementFactory::CreateOn<Types>(handle);
   }),
   ...);
  return creators;
}

/// Components that hold the parsed attributes of filter elements.
using FilterComponents =
    entt::type_list<components::FEBlendComponent, components::FEColorMatrixComponent,
                    components::FEComponentTransferComponent, components::FECompositeComponent,
                    components::FEConvolveMatrixComponent, components::FEDiffuseLightingComponent,
                    components::FEDisplacementMapComponent, components::FEDropShadowComponent,
                    components::FEFloodComponent, components::FEFuncComponent,
                    components::FEGaussianBlurComponent, components::FEImageComponent,
                    components::FEMergeComponent, components::FEMergeNodeComponent,
                    components::FEMorphologyComponent, components::FEOffsetComponent,
                    components::FESpecularLightingComponent, components::FETileComponent,
                    components::FETurbulenceComponent, components::FilterComponent,
                    components::FilterPrimitiveComponent, components::LightSourceComponent>;

template <typename Component, std::size_t N>
bool HasNamedParameter(EntityHandle handle, std::string_view name,
                       const std::array<std::string_view, N>& names) {
  return handle.all_of<Component>() && std::ranges::find(names, name) != names.end();
}

bool IsSeparatedColorFilterParameter(EntityHandle handle, std::string_view name) {
  constexpr std::array<std::string_view, 1> kBlend{"mode"};
  constexpr std::array<std::string_view, 5> kComposite{"operator", "k1", "k2", "k3", "k4"};
  constexpr std::array<std::string_view, 2> kColorMatrix{"type", "values"};
  constexpr std::array<std::string_view, 7> kFunc{"type",      "tableValues", "slope", "intercept",
                                                  "amplitude", "exponent",    "offset"};
  constexpr std::array<std::string_view, 1> kMergeNode{"in"};
  return HasNamedParameter<components::FEBlendComponent>(handle, name, kBlend) ||
         HasNamedParameter<components::FECompositeComponent>(handle, name, kComposite) ||
         HasNamedParameter<components::FEColorMatrixComponent>(handle, name, kColorMatrix) ||
         HasNamedParameter<components::FEFuncComponent>(handle, name, kFunc) ||
         HasNamedParameter<components::FEMergeNodeComponent>(handle, name, kMergeNode);
}

bool IsSeparatedSamplingFilterParameter(EntityHandle handle, std::string_view name) {
  constexpr std::array<std::string_view, 2> kBlur{"stdDeviation", "edgeMode"};
  constexpr std::array<std::string_view, 2> kOffset{"dx", "dy"};
  constexpr std::array<std::string_view, 8> kConvolve{"order",    "kernelMatrix", "divisor",
                                                      "bias",     "targetX",      "targetY",
                                                      "edgeMode", "preserveAlpha"};
  constexpr std::array<std::string_view, 3> kDisplace{"scale", "xChannelSelector",
                                                      "yChannelSelector"};
  constexpr std::array<std::string_view, 3> kDropShadow{"dx", "dy", "stdDeviation"};
  constexpr std::array<std::string_view, 2> kMorph{"operator", "radius"};
  constexpr std::array<std::string_view, 5> kTurb{"type", "baseFrequency", "numOctaves", "seed",
                                                  "stitchTiles"};
  return HasNamedParameter<components::FEGaussianBlurComponent>(handle, name, kBlur) ||
         HasNamedParameter<components::FEOffsetComponent>(handle, name, kOffset) ||
         HasNamedParameter<components::FEConvolveMatrixComponent>(handle, name, kConvolve) ||
         HasNamedParameter<components::FEDisplacementMapComponent>(handle, name, kDisplace) ||
         HasNamedParameter<components::FEDropShadowComponent>(handle, name, kDropShadow) ||
         HasNamedParameter<components::FEMorphologyComponent>(handle, name, kMorph) ||
         HasNamedParameter<components::FETurbulenceComponent>(handle, name, kTurb);
}

bool IsSeparatedLightingFilterParameter(EntityHandle handle, std::string_view name) {
  constexpr std::array<std::string_view, 2> kDiffuse{"surfaceScale", "diffuseConstant"};
  constexpr std::array<std::string_view, 3> kSpecular{"surfaceScale", "specularConstant",
                                                      "specularExponent"};
  constexpr std::array<std::string_view, 10> kLight{
      "azimuth",          "elevation",        "x", "y", "z", "pointsAtX", "pointsAtY", "pointsAtZ",
      "specularExponent", "limitingConeAngle"};
  return HasNamedParameter<components::FEDiffuseLightingComponent>(handle, name, kDiffuse) ||
         HasNamedParameter<components::FESpecularLightingComponent>(handle, name, kSpecular) ||
         HasNamedParameter<components::LightSourceComponent>(handle, name, kLight);
}

}  // namespace

ElementCreator FindFilterElementCreator(ElementType type) {
  static constexpr auto kCreators = MakeFilterCreators(FilterSVGElements());
  return kCreators[static_cast<std::size_t>(type)];
}

void CopyFilterElementState(EntityHandle source, EntityHandle target) {
  [&]<typename... Components>(entt::type_list<Components...>) {
    (CopyComponent<Components>(source, target), ...);
  }(FilterComponents{});
}

bool IsSeparatedFilterAttribute(EntityHandle handle, std::string_view name) {
  constexpr std::array<std::string_view, 6> kFilter{"filterUnits", "primitiveUnits", "x",
                                                    "y",           "width",          "height"};
  constexpr std::array<std::string_view, 3> kPrim{"result", "in", "in2"};
  return HasNamedParameter<components::FilterComponent>(handle, name, kFilter) ||
         HasNamedParameter<components::FilterPrimitiveComponent>(handle, name, kPrim) ||
         IsSeparatedColorFilterParameter(handle, name) ||
         IsSeparatedSamplingFilterParameter(handle, name) ||
         IsSeparatedLightingFilterParameter(handle, name);
}

bool ReconcileFilterElementHref(EntityHandle handle, const std::optional<RcString>& href) {
  bool changed = false;
  if (auto* filter = handle.try_get<components::FilterComponent>()) {
    const std::optional<Reference> reference =
        href && !href->empty() ? std::optional<Reference>(Reference(*href)) : std::nullopt;
    changed = std::exchange(filter->href, reference) != reference;
  } else if (auto* image = handle.try_get<components::FEImageComponent>()) {
    const RcString imageHref = href.value_or(RcString());
    changed = std::exchange(image->href, imageHref) != imageHref;
  }
  if (changed) {
    InvalidateComputedFilters(ElementAnchor(handle));
  }
  return changed;
}

bool ResetRemovedFilterAttribute(EntityHandle handle, const xml::XMLQualifiedNameRef& name) {
  if (handle.get<components::ElementTypeComponent>().type() != ElementType::FeConvolveMatrix ||
      name != xml::XMLQualifiedNameRef("order")) {
    return false;
  }
  auto& convolve = handle.get_or_emplace<components::FEConvolveMatrixComponent>();
  const components::FEConvolveMatrixComponent defaults;
  convolve.orderX = defaults.orderX;
  convolve.orderY = defaults.orderY;
  convolve.orderExceedsLimit = defaults.orderExceedsLimit;
  return true;
}

}  // namespace donner::svg::details
