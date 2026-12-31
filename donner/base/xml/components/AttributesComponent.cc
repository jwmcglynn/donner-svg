#include "donner/base/xml/components/AttributesComponent.h"

#include <algorithm>
#include <entt/entity/helper.hpp>  // entt::to_entity (2-arg overload)

#include "donner/base/EcsRegistry.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"

namespace donner::components {

namespace {

template <typename FlatVector>
auto LowerBoundEntry(FlatVector& flat, const xml::XMLQualifiedNameRef& name) {
  return std::lower_bound(flat.begin(), flat.end(), name,
                          [](const auto& entry, const xml::XMLQualifiedNameRef& target) {
                            return entry.name < target;
                          });
}

}  // namespace

AttributesComponent::AttributeData* AttributesComponent::findData(
    const xml::XMLQualifiedNameRef& name) {
  if (auto* flat = std::get_if<FlatStorage>(&storage_)) {
    const auto it = LowerBoundEntry(*flat, name);
    return (it != flat->end() && it->name == name) ? &it->data : nullptr;
  }
  auto& map = *std::get<std::unique_ptr<MapStorage>>(storage_);
  const auto it = map.find(name);
  return it != map.end() ? &it->second : nullptr;
}

const AttributesComponent::AttributeData* AttributesComponent::findData(
    const xml::XMLQualifiedNameRef& name) const {
  if (const auto* flat = std::get_if<FlatStorage>(&storage_)) {
    const auto it = LowerBoundEntry(*flat, name);
    return (it != flat->end() && it->name == name) ? &it->data : nullptr;
  }
  const auto& map = *std::get<std::unique_ptr<MapStorage>>(storage_);
  const auto it = map.find(name);
  return it != map.end() ? &it->second : nullptr;
}

SmallVector<xml::XMLQualifiedNameRef, 1> AttributesComponent::findMatchingAttributes(
    const xml::XMLQualifiedNameRef& matcher) const {
  SmallVector<xml::XMLQualifiedNameRef, 1> result;

  if (matcher.namespacePrefix == "*") {
    const xml::XMLQualifiedNameRef attributeNameOnly(matcher.name);
    if (const auto* flat = std::get_if<FlatStorage>(&storage_)) {
      for (auto it = LowerBoundEntry(*flat, attributeNameOnly); it != flat->end(); ++it) {
        if (StringUtils::Equals<StringComparison::IgnoreCase>(it->name.name, matcher.name)) {
          result.push_back(xml::XMLQualifiedNameRef(it->name));
        } else {
          break;
        }
      }
      return result;
    }

    const auto& map = *std::get<std::unique_ptr<MapStorage>>(storage_);
    for (auto it = map.lower_bound(attributeNameOnly); it != map.end(); ++it) {
      if (StringUtils::Equals<StringComparison::IgnoreCase>(it->first.name, matcher.name)) {
        result.push_back(xml::XMLQualifiedNameRef(it->first));
      } else {
        break;
      }
    }
  } else if (hasAttribute(matcher)) {
    result.push_back(matcher);
  }

  return result;
}

void AttributesComponent::promoteToMap() {
  FlatStorage flat = std::move(std::get<FlatStorage>(storage_));
  auto map = std::make_unique<MapStorage>();
  for (Entry& entry : flat) {
    // INVARIANT: FlatStorage is already sorted by TransparentNameLess, so hint=end() is
    // amortized O(1) per insert.
    map->emplace_hint(map->end(), std::move(entry.name), std::move(entry.data));
  }
  storage_.emplace<std::unique_ptr<MapStorage>>(std::move(map));
}

void AttributesComponent::notifyNamespaceOverrideAdded(Registry& registry,
                                                       const xml::XMLQualifiedName& name,
                                                       const RcString& value) {
  const Entity self = entt::to_entity(registry.storage<AttributesComponent>(), *this);
  registry.ctx().get<xml::components::XMLNamespaceContext>().addNamespaceOverride(self, name,
                                                                                  value);
}

void AttributesComponent::setAttribute(Registry& registry, const xml::XMLQualifiedNameRef& name,
                                       const RcString& value) {
  ++version_;
  // INVARIANT: Overwriting an existing attribute allocates nothing. It is the common case during
  // parsing, because the XML parser stores every attribute and the SVG layer then stores the ones
  // it recognizes a second time.
  if (AttributeData* existing = findData(name); existing != nullptr) {
    existing->value = value;
    if (isNamespaceOverride(name.namespacePrefix, name.name)) {
      // INVARIANT: Overwriting replaces a declaration rather than adding one, so the count stays
      // unchanged while the resolved value is republished.
      notifyNamespaceOverrideAdded(registry, xml::XMLQualifiedName(name), value);
    }
    return;
  }

  xml::XMLQualifiedName nameAllocated(RcString(name.namespacePrefix), RcString(name.name));
  if (auto* flat = std::get_if<FlatStorage>(&storage_)) {
    if (flat->size() >= kFlatStorageLimit) {
      promoteToMap();
    } else {
      const auto insertPos = LowerBoundEntry(*flat, name);
      const auto insertedIt = flat->emplace(insertPos, std::move(nameAllocated), value);
      if (isNamespaceOverride(insertedIt->name.namespacePrefix, insertedIt->name.name)) {
        // INVARIANT: Count declarations present, not writes, so removeAttribute matches exactly.
        ++numNamespaceOverrides_;
        notifyNamespaceOverrideAdded(registry, insertedIt->name, value);
      }
      return;
    }
  }

  auto& map = *std::get<std::unique_ptr<MapStorage>>(storage_);
  const auto [insertedIt, _inserted] = map.emplace(std::move(nameAllocated), AttributeData(value));
  if (isNamespaceOverride(insertedIt->first.namespacePrefix, insertedIt->first.name)) {
    ++numNamespaceOverrides_;
    notifyNamespaceOverrideAdded(registry, insertedIt->first, value);
  }
}

void AttributesComponent::removeAttribute(Registry& registry,
                                          const xml::XMLQualifiedNameRef& name) {
  std::optional<xml::XMLQualifiedName> removedNamespace;
  bool removed = false;
  if (auto* flat = std::get_if<FlatStorage>(&storage_)) {
    const auto it = LowerBoundEntry(*flat, name);
    if (it != flat->end() && it->name == name) {
      if (isNamespaceOverride(it->name.namespacePrefix, it->name.name)) {
        removedNamespace.emplace(std::move(it->name));
      }
      flat->erase(it);
      removed = true;
    }
  } else {
    auto& map = *std::get<std::unique_ptr<MapStorage>>(storage_);
    const auto it = map.find(name);
    if (it != map.end()) {
      if (isNamespaceOverride(it->first.namespacePrefix, it->first.name)) {
        removedNamespace.emplace(it->first);
      }
      map.erase(it);
      removed = true;
    }
  }

  if (removed) {
    ++version_;
    if (removedNamespace.has_value()) {
      assert(numNamespaceOverrides_ > 0);
      --numNamespaceOverrides_;

      const Entity self = entt::to_entity(registry.storage<AttributesComponent>(), *this);
      registry.ctx().get<xml::components::XMLNamespaceContext>().removeNamespaceOverride(
          self, *removedNamespace);
    }
  }
}

}  // namespace donner::components

DONNER_INSTANTIATE_ECS_STORAGE(::donner::components::AttributesComponent)
