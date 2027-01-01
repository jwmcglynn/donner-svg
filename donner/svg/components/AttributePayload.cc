#include "donner/svg/components/AttributePayload.h"

#include <algorithm>
#include <limits>

#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/SVGDocumentContext.h"

namespace donner::svg::components {
namespace {

bool CheckedAdd(std::size_t& total, std::size_t value) {
  if (value > std::numeric_limits<std::size_t>::max() - total) {
    return false;
  }
  total += value;
  return true;
}

bool IsHrefDataUrl(EntityHandle element, const xml::XMLQualifiedNameRef& name,
                   std::string_view value) {
  return name.name == "href" &&
         (name.namespacePrefix.empty() ||
          xml::components::IsXLinkAttribute(*element.registry(), element.entity(), name, "href")) &&
         ParsedPayloadResourceBudget::isDataUrlValue(value);
}

}  // namespace

std::optional<std::size_t> AttributePayloadBytes(
    EntityHandle element, const std::optional<xml::XMLQualifiedNameRef>& editedName,
    std::optional<std::string_view> newValue) {
  std::size_t sourceBytes = 0;
  std::size_t opaqueDataBytes = 0;
  std::size_t attributeCount = 0;
  const auto add = [&](const xml::XMLQualifiedNameRef& name, std::string_view value) {
    ++attributeCount;
    return CheckedAdd(sourceBytes, name.namespacePrefix.size()) &&
           CheckedAdd(sourceBytes, name.name.size()) &&
           CheckedAdd(IsHrefDataUrl(element, name, value) ? opaqueDataBytes : sourceBytes,
                      value.size());
  };

  bool isRepresentable = !newValue.has_value() || add(editedName.value(), *newValue);
  if (const auto* attributes = element.try_get<donner::components::AttributesComponent>()) {
    for (const xml::XMLQualifiedNameRef& name : attributes->attributes()) {
      if (!editedName.has_value() || name != *editedName) {
        isRepresentable = isRepresentable && add(name, attributes->getAttribute(name).value());
      }
    }
  }
  return isRepresentable ? ParsedPayloadResourceBudget::estimateAttributeBytes(
                               sourceBytes, opaqueDataBytes, attributeCount)
                         : std::nullopt;
}

bool ReserveAttributes(EntityHandle element) {
  constexpr auto kAttribute = ParsedPayloadResourceBudget::Category::Attribute;
  Registry& registry = *element.registry();
  auto* budget = registry.ctx().find<ParsedPayloadResourceBudget>();
  if (budget == nullptr || !IsEntityAttachedToDocument(registry, element.entity())) {
    return true;
  }
  const std::optional<std::size_t> bytes = AttributePayloadBytes(element);
  if (bytes.has_value() && budget->reserve(element.entity(), *bytes, kAttribute)) {
    return true;
  }
  if (!bytes.has_value()) {
    budget->recordRejection();
  }
  (void)budget->reserve(element.entity(), 0, kAttribute);
  element.emplace_or_replace<NoAttributeRoomComponent>();
  if (const auto* context = registry.ctx().find<SVGDocumentContext>()) {
    // INVARIANT: Only a batch with a change looks at the marked elements when it ends.
    context->bumpMutationRevision();
  }
  return false;
}

bool HasElementWithoutAttributes(Registry& registry) {
  const auto marked = registry.view<NoAttributeRoomComponent>();
  return std::any_of(marked.begin(), marked.end(), [&registry](Entity entity) {
    return IsEntityAttachedToDocument(registry, entity);
  });
}

bool IsIdLost(Registry& registry, const RcString& id) {
  return !id.empty() && HasElementWithoutAttributes(registry) &&
         FindAttachedEntityById(registry, id) == entt::null;
}

bool HasLostStylesheet(Registry& registry) {
  const auto isAttachedStyle = [&registry](Entity entity) {
    const auto* type = registry.try_get<ElementTypeComponent>(entity);
    return type != nullptr && type->type() == ElementType::Style &&
           IsEntityAttachedToDocument(registry, entity);
  };
  const auto marked = registry.view<NoAttributeRoomComponent>();
  const auto* budget = registry.ctx().find<ParsedPayloadResourceBudget>();
  return std::any_of(marked.begin(), marked.end(), isAttachedStyle) ||
         (budget != nullptr && std::ranges::any_of(budget->refusedContents(), isAttachedStyle));
}

bool IsReferenceLost(Registry& registry, const Reference& reference) {
  return HasElementWithoutAttributes(registry) &&
         IsIdLost(registry, reference.sameDocumentId(registry));
}

}  // namespace donner::svg::components
