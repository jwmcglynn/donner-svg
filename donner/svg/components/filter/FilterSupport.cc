#include "donner/svg/components/filter/FilterSupport.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>

#include "donner/base/parser/NumberParser.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ReferenceQueries.h"
#include "donner/svg/components/filter/FilterAttributeParser.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/filter/FilterSystem.h"

namespace donner::svg::components {
namespace {

/// The `<filter>` that contains \p primitive, or null.
Entity OwningFilter(const Registry& registry, Entity primitive) {
  for (Entity current = ParentOf(registry, primitive); current != entt::null;
       current = ParentOf(registry, current)) {
    if (IsElementType(registry, current, ElementType::Filter)) {
      return current;
    }
  }
  return entt::null;
}

/// For each `<filter>`, the filters that take their primitives from it through `href`.
std::unordered_map<Entity, std::vector<Entity>> FilterInheritors(Registry& registry) {
  std::unordered_map<Entity, std::vector<Entity>> inheritors;
  for (const auto& [entity, filter] : registry.view<const FilterComponent>().each()) {
    if (!filter.href.has_value()) {
      continue;
    }
    if (const std::optional<ResolvedReference> resolved = filter.href->resolve(registry)) {
      inheritors[resolved->handle.entity()].push_back(entity);
    }
  }
  return inheritors;
}

/// An `feImage` fragment reference: the `<filter>` holding the primitive and the element it draws.
struct FeImageReference {
  Entity filter;  //!< The `<filter>` that contains the `feImage`.
  Entity target;  //!< The element the fragment reference resolves to.
};

/// Resolve every same-document `feImage` fragment reference once.
std::vector<FeImageReference> FeImageReferences(Registry& registry) {
  std::vector<FeImageReference> references;
  for (const auto& [entity, image] : registry.view<const FEImageComponent>().each()) {
    const Entity target = ResolveFragment(registry, image.href);
    const Entity filter = target != entt::null ? OwningFilter(registry, entity) : entt::null;
    if (filter != entt::null) {
      references.push_back({filter, target});
    }
  }
  return references;
}

/// The filters of \p references whose target is drawn with a change, leaving out those already in
/// \p visited (and adding the rest).
std::vector<Entity> FiltersDrawingChanges(const std::vector<FeImageReference>& references,
                                          const std::function<bool(Entity)>& drawnWithChange,
                                          std::unordered_set<Entity>& visited) {
  std::vector<Entity> filters;
  for (const FeImageReference& reference : references) {
    if (drawnWithChange(reference.target) && visited.insert(reference.filter).second) {
      filters.push_back(reference.filter);
    }
  }
  return filters;
}

/// Whether the resolved filter of \p instance draws one of \p filters, either as its single
/// `url()` or as one `url()` stage of a filter list.
bool DrawsAnyFilter(Registry& registry, const RenderingInstanceComponent& instance,
                    const std::unordered_set<Entity>& filters) {
  if (!instance.resolvedFilter.has_value()) {
    return false;
  }
  if (const auto* reference = std::get_if<ResolvedReference>(&*instance.resolvedFilter)) {
    return filters.contains(reference->handle.entity());
  }
  for (const FilterEffect& effect : std::get<std::vector<FilterEffect>>(*instance.resolvedFilter)) {
    if (!effect.is<FilterEffect::ElementReference>()) {
      continue;
    }
    const std::optional<ResolvedReference> resolved =
        effect.get<FilterEffect::ElementReference>().reference.resolve(registry);
    if (resolved.has_value() && filters.contains(resolved->handle.entity())) {
      return true;
    }
  }
  return false;
}

/// The rendering instances whose filter draws one of \p filters.
std::vector<Entity> FilterHosts(Registry& registry, const std::unordered_set<Entity>& filters) {
  std::vector<Entity> hosts;
  for (const auto& [entity, instance] : registry.view<const RenderingInstanceComponent>().each()) {
    if (DrawsAnyFilter(registry, instance, filters)) {
      hosts.push_back(entity);
    }
  }
  return hosts;
}

std::string_view ValueString(const parser::PropertyParseFnParams& params) {
  if (const std::string_view* value = std::get_if<std::string_view>(&params.valueOrComponents)) {
    return *value;
  }

  return std::string_view();
}

ParseDiagnostic InvalidAttributeValue(std::string_view name, std::string_view value) {
  std::string reason = "Invalid " + std::string(name) + " value '" + std::string(value) + "'";
  return ParseDiagnostic::Error(RcString(reason), FileOffset::Offset(0));
}

std::optional<FEColorMatrixComponent::Type> ParseFeColorMatrixType(std::string_view value) {
  using Type = FEColorMatrixComponent::Type;
  if (value == "matrix") {
    return Type::Matrix;
  } else if (value == "saturate") {
    return Type::Saturate;
  } else if (value == "hueRotate") {
    return Type::HueRotate;
  } else if (value == "luminanceToAlpha") {
    return Type::LuminanceToAlpha;
  }
  return std::nullopt;
}

/// Parse numbers separated by any mix of whitespace and commas.
std::optional<std::vector<double>> ParseFeColorMatrixValues(std::string_view value) {
  constexpr std::string_view kSeparators = " ,\t\n\r";
  std::vector<double> values;
  for (std::size_t start = value.find_first_not_of(kSeparators); start != std::string_view::npos;
       start = value.find_first_not_of(kSeparators)) {
    value.remove_prefix(start);
    const auto maybeNumber = donner::parser::NumberParser::Parse(value);
    if (!maybeNumber.hasResult()) {
      return std::nullopt;
    }
    values.push_back(maybeNumber.result().number);
    value.remove_prefix(maybeNumber.result().consumedChars);
  }
  return values;
}

ParseResult<bool> ParseFeColorMatrixPresentationAttribute(
    EntityHandle handle, std::string_view name, const parser::PropertyParseFnParams& params) {
  auto& component = handle.get<FEColorMatrixComponent>();
  const bool isKeyword = params.explicitState != PropertyState::NotSet;
  const std::string_view value = ValueString(params);

  if (name == "type") {
    const std::optional<FEColorMatrixComponent::Type> type =
        isKeyword ? FEColorMatrixComponent::Type::Matrix : ParseFeColorMatrixType(value);
    if (!type) {
      return InvalidAttributeValue(name, value);
    }
    component.type = *type;
    return true;
  }

  if (name == "values") {
    std::optional<std::vector<double>> values =
        isKeyword ? std::vector<double>() : ParseFeColorMatrixValues(value);
    if (!values) {
      return InvalidAttributeValue(name, value);
    }
    component.values = std::move(*values);
    return true;
  }

  return false;
}

ParseResult<bool> ParseFeGaussianBlurPresentationAttribute(
    EntityHandle handle, std::string_view name, const parser::PropertyParseFnParams& params) {
  if (name != "stdDeviation") {
    return false;
  }

  auto& component = handle.get<FEGaussianBlurComponent>();
  if (params.explicitState != PropertyState::NotSet) {
    component.stdDeviationX = 0.0;
    component.stdDeviationY = 0.0;
    return true;
  }

  const std::string_view value = ValueString(params);
  const std::optional<Vector2d> stdDeviation = ParseFilterNumberPair(value);
  if (!stdDeviation) {
    return InvalidAttributeValue(name, value);
  }

  component.stdDeviationX = stdDeviation->x;
  component.stdDeviationY = stdDeviation->y;
  return true;
}

}  // namespace

std::optional<ResolvedFilterEffect> ResolveFilterEffects(EntityHandle element,
                                                         const std::vector<FilterEffect>& effects) {
  // INVARIANT: Resolve a single element reference here. Only the resolved reference carries the
  // filter region of the `<filter>` element.
  if (effects.size() != 1 || !effects.front().is<FilterEffect::ElementReference>()) {
    return effects;
  }
  Registry& registry = *element.registry();
  const Reference& reference = effects.front().get<FilterEffect::ElementReference>().reference;
  const auto resolved = reference.resolve(registry);
  if (resolved && HasSvgNamespace(registry, *resolved) &&
      resolved->handle.all_of<FilterComponent>()) {
    return *resolved;
  }
  // INVARIANT: Keep a reference to a filter that lost its id to a limit. The renderer hides the
  // element for it, but draws it without a filter for an empty list.
  return IsReferenceLost(registry, reference) ? effects : std::vector<FilterEffect>();
}

bool FilterMakesLayer(const Registry& registry, const ResolvedFilterEffect& filter) {
  if (const auto* reference = std::get_if<ResolvedReference>(&filter)) {
    return !registry.all_of<FilterPrimitiveLimitExceededComponent>(reference->handle.entity());
  }
  const auto& effects = std::get<std::vector<FilterEffect>>(filter);
  const auto isReference = [](const FilterEffect& effect) {
    return effect.is<FilterEffect::ElementReference>();
  };
  const auto isNone = [](const FilterEffect& effect) { return effect.is<FilterEffect::None>(); };
  return effects.size() <= kMaximumFilterGraphNodes &&
         std::none_of(effects.begin(), effects.end(), isReference) &&
         !std::all_of(effects.begin(), effects.end(), isNone);
}

void InstantiateComputedFilters(Registry& registry, ParseWarningSink& warningSink) {
  FilterSystem().instantiateAllComputedComponents(registry, warningSink);
}

void ReportOmittedFilters(Registry& /*registry*/, ParseWarningSink& /*warningSink*/) {}

void ClearComputedFilters(Registry& registry) {
  registry.clear<ComputedFilterComponent>();
  registry.clear<FilterPrimitiveLimitExceededComponent>();
}

bool AnyFilterReadsBackdrop(const Registry& registry, const std::function<bool(Entity)>& include) {
  const auto view = registry.view<const ComputedFilterComponent>();
  return std::any_of(view.begin(), view.end(), [&](Entity entity) {
    const auto& filter = view.get<const ComputedFilterComponent>(entity);
    return StandardInputUsage(filter.filterGraph).readsBackdrop() && include(entity);
  });
}

const Property<css::Color>* FilterFloodColor(const Registry& registry, Entity source) {
  if (const auto* flood = registry.try_get<FEFloodComponent>(source)) {
    return &flood->floodColor;
  }
  const auto* shadow = registry.try_get<FEDropShadowComponent>(source);
  return shadow ? &shadow->floodColor : nullptr;
}

const Property<double>* FilterFloodOpacity(const Registry& registry, Entity source) {
  if (const auto* flood = registry.try_get<FEFloodComponent>(source)) {
    return &flood->floodOpacity;
  }
  const auto* shadow = registry.try_get<FEDropShadowComponent>(source);
  return shadow ? &shadow->floodOpacity : nullptr;
}

const Property<css::Color>* FilterLightingColor(const Registry& registry, Entity source) {
  if (const auto* diffuse = registry.try_get<FEDiffuseLightingComponent>(source)) {
    return &diffuse->lightingColor;
  }
  const auto* specular = registry.try_get<FESpecularLightingComponent>(source);
  return specular ? &specular->lightingColor : nullptr;
}

void WarmFilterStyleTypes() {
  static_cast<void>(entt::type_id<FEFloodComponent>());
  static_cast<void>(entt::type_id<FEDropShadowComponent>());
  static_cast<void>(entt::type_id<FEDiffuseLightingComponent>());
  static_cast<void>(entt::type_id<FESpecularLightingComponent>());
}

ParseResult<bool> ParseFilterPresentationAttribute(ElementType type, EntityHandle handle,
                                                   std::string_view name,
                                                   const parser::PropertyParseFnParams& params) {
  switch (type) {
    case ElementType::FeFlood: return ParseFeFloodPresentationAttribute(handle, name, params);
    case ElementType::FeColorMatrix:
      return ParseFeColorMatrixPresentationAttribute(handle, name, params);
    case ElementType::FeGaussianBlur:
      return ParseFeGaussianBlurPresentationAttribute(handle, name, params);
    case ElementType::FeDropShadow:
      return ParseFeDropShadowPresentationAttribute(handle, name, params);
    case ElementType::FeDiffuseLighting:
      return ParseFeDiffuseLightingPresentationAttribute(handle, name, params);
    case ElementType::FeSpecularLighting:
      return ParseFeSpecularLightingPresentationAttribute(handle, name, params);
    default: return false;
  }
}

bool HasFilterImages(const Registry& registry) {
  return !registry.view<const FEImageComponent>().empty();
}

bool AnyFilterImage(const Registry& registry, const std::function<bool(const RcString&)>& visit) {
  const auto view = registry.view<const FEImageComponent>();
  return std::any_of(view.begin(), view.end(), [&](Entity entity) {
    return visit(view.get<const FEImageComponent>(entity).href);
  });
}

bool VisitFilterImageDocuments(const Registry& registry, const std::function<bool()>& step,
                               const std::function<bool(const SVGDocumentHandle&)>& visit) {
  for (const auto& [entity, filter] : registry.view<const ComputedFilterComponent>().each()) {
    if (!step()) {
      return false;
    }
    for (const auto& node : filter.filterGraph.nodes) {
      if (!step()) {
        return false;
      }
      const auto* image = std::get_if<filter_primitive::Image>(&node.primitive);
      if (image && !visit(image->svgSubDocument)) {
        return false;
      }
    }
  }
  return true;
}

bool FilterDrawsUnpreparedImage(const Registry& registry, Entity filter, bool fragmentsPrepared,
                                const std::function<bool(const SVGDocumentHandle&)>& prepared) {
  const auto* computed = registry.try_get<ComputedFilterComponent>(filter);
  if (!computed) {
    return false;
  }
  const auto& nodes = computed->filterGraph.nodes;
  return std::any_of(nodes.begin(), nodes.end(), [&](const auto& node) {
    const auto* image = std::get_if<filter_primitive::Image>(&node.primitive);
    return image && ((!image->fragmentId.empty() && !fragmentsPrepared) ||
                     (image->svgSubDocument && !prepared(image->svgSubDocument)));
  });
}

FilterImageScan ScanFiltersForImages(const Registry& registry,
                                     const std::function<bool(std::size_t)>& admit) {
  const auto* filters = registry.storage<ComputedFilterComponent>();
  if (!filters) {
    return FilterImageScan::None;
  }
  for (const auto& [entity, filter] : filters->each()) {
    const auto& nodes = filter.filterGraph.nodes;
    if (!admit(1 + nodes.size())) {
      return FilterImageScan::OverBudget;
    }
    if (std::any_of(nodes.begin(), nodes.end(), [](const auto& node) {
          return std::holds_alternative<filter_primitive::Image>(node.primitive);
        })) {
      return FilterImageScan::Found;
    }
  }
  return FilterImageScan::None;
}

std::function<bool()> FilterImageInvalidator(Registry& registry,
                                             std::function<bool(Entity)> drawnWithChange,
                                             std::function<void(Entity)> markHost) {
  if (!HasFilterImages(registry)) {
    return {};
  }
  return [&registry, drawnWithChange = std::move(drawnWithChange), markHost = std::move(markHost),
          references = FeImageReferences(registry),
          inheritors = std::optional<std::unordered_map<Entity, std::vector<Entity>>>(),
          visited = std::unordered_set<Entity>()]() mutable {
    bool progressed = false;
    for (std::vector<Entity> reached = FiltersDrawingChanges(references, drawnWithChange, visited);
         !reached.empty(); reached = FiltersDrawingChanges(references, drawnWithChange, visited)) {
      progressed = true;
      if (!inheritors.has_value()) {
        inheritors = FilterInheritors(registry);
      }
      AddInheritingResources(*inheritors, visited, reached);
      const std::unordered_set<Entity> filters(reached.begin(), reached.end());
      for (const Entity host : FilterHosts(registry, filters)) {
        markHost(host);
      }
    }
    return progressed;
  };
}

std::vector<Entity> FilterHostsReferencingIds(Registry& registry,
                                              const std::unordered_set<RcString>& changedIds) {
  std::unordered_set<Entity> visited;
  std::vector<Entity> filters;
  for (const auto& [entity, filter] : registry.view<const FilterComponent>().each()) {
    if (OptionalReferencesChangedId(registry, filter.href, changedIds) &&
        visited.insert(entity).second) {
      filters.push_back(entity);
    }
  }
  for (const auto& [entity, image] : registry.view<const FEImageComponent>().each()) {
    if (!HrefReferencesChangedId(registry, image.href, changedIds)) {
      continue;
    }
    if (const Entity filter = OwningFilter(registry, entity);
        filter != entt::null && visited.insert(filter).second) {
      filters.push_back(filter);
    }
  }
  if (filters.empty()) {
    return {};
  }
  const std::unordered_map<Entity, std::vector<Entity>> inheritors = FilterInheritors(registry);
  AddInheritingResources(inheritors, visited, filters);
  const std::unordered_set<Entity> filterSet(filters.begin(), filters.end());
  return FilterHosts(registry, filterSet);
}

}  // namespace donner::svg::components
