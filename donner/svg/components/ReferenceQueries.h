#pragma once
/// @file
/// Small queries about the references between elements, shared by the systems that invalidate the
/// elements that draw others.

#include <cstddef>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/graph/Reference.h"

namespace donner::svg::components {

/// Resolve a same-document fragment reference such as `#id`; external references resolve to null.
inline Entity ResolveFragment(Registry& registry, const RcString& href) {
  const std::optional<ResolvedReference> resolved = Reference(href).resolve(registry);
  return resolved.has_value() ? resolved->handle.entity() : entt::null;
}

/// The parent of \p entity in the document tree, or null.
inline Entity ParentOf(const Registry& registry, Entity entity) {
  const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
  return tree != nullptr ? tree->parent() : entt::null;
}

/// Whether \p entity is an element of \p type.
inline bool IsElementType(const Registry& registry, Entity entity, ElementType type) {
  const auto* component = registry.try_get<ElementTypeComponent>(entity);
  return component != nullptr && component->type() == type;
}

/// Whether \p reference names an element of its own document by an id in \p changedIds.
inline bool ReferencesChangedId(const Registry& registry, const Reference& reference,
                                const std::unordered_set<RcString>& changedIds) {
  const RcString id = reference.decodedFragment();
  return !id.empty() && changedIds.contains(id) && !reference.isExternal(registry);
}

/// \ref ReferencesChangedId for a reference that may be absent.
inline bool OptionalReferencesChangedId(const Registry& registry,
                                        const std::optional<Reference>& reference,
                                        const std::unordered_set<RcString>& changedIds) {
  return reference.has_value() && ReferencesChangedId(registry, *reference, changedIds);
}

/// \ref ReferencesChangedId for the text of an `href`, which may be empty.
inline bool HrefReferencesChangedId(const Registry& registry, const RcString& href,
                                    const std::unordered_set<RcString>& changedIds) {
  return !href.empty() && ReferencesChangedId(registry, Reference(href), changedIds);
}

/// Add to \p resources those that inherit their content from one of them through `href`,
/// breadth first; \p visited stops cycles.
inline void AddInheritingResources(
    const std::unordered_map<Entity, std::vector<Entity>>& inheritors,
    std::unordered_set<Entity>& visited, std::vector<Entity>& resources) {
  for (std::size_t i = 0; i < resources.size(); ++i) {
    const auto it = inheritors.find(resources[i]);
    if (it == inheritors.end()) {
      continue;
    }
    for (const Entity inheritor : it->second) {
      if (visited.insert(inheritor).second) {
        resources.push_back(inheritor);
      }
    }
  }
}

}  // namespace donner::svg::components
