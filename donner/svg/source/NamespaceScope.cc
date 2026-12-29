#include "donner/svg/source/NamespaceScope.h"

#include <cstdint>
#include <ranges>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"

namespace donner::svg::source {
namespace {

using donner::components::AttributesComponent;
using donner::components::TreeComponent;

/// The scope that was last computed for an element with children.
struct NamespaceScopeComponent {
  /// \ref AttributesComponent::version when \ref scope was computed.
  std::uint64_t attributesVersion = 0;
  /// Scope around the element.
  std::shared_ptr<const NamespaceScope> parent;
  /// Scope inside of the element, the same as \ref parent if it declares nothing.
  std::shared_ptr<const NamespaceScope> scope;
};

/// The prefix that the attribute \p name declares. The prefix `xmlns` can also be a part of the
/// local name.
std::optional<RcString> DeclaredPrefix(const xml::XMLQualifiedNameRef& name) {
  constexpr std::string_view kPrefix = "xmlns:";
  const std::string_view localName = name.name;
  if (name.namespacePrefix == "xmlns") {
    return localName.empty() ? std::nullopt : std::make_optional(RcString(localName));
  }
  if (!name.namespacePrefix.empty()) {
    return std::nullopt;
  }
  if (localName == "xmlns") {
    return RcString();
  }
  return localName.starts_with(kPrefix)
             ? std::make_optional(RcString(localName.substr(kPrefix.size())))
             : std::nullopt;
}

/// The scope of \p element as a child of an element with the scope \p parent. Returns the last one
/// if it is still right.
std::shared_ptr<const NamespaceScope> StoredScope(Registry& registry, Entity element,
                                                  std::shared_ptr<const NamespaceScope> parent) {
  const auto* attributes = registry.try_get<AttributesComponent>(element);
  if (attributes == nullptr) {
    return parent;
  }
  auto& stored = registry.get_or_emplace<NamespaceScopeComponent>(element);
  if (stored.scope == nullptr || stored.attributesVersion != attributes->version() ||
      stored.parent != parent) {
    stored.attributesVersion = attributes->version();
    stored.scope = NamespaceScopeInside(registry, element, parent);
    stored.parent = std::move(parent);
  }
  return stored.scope;
}

/// Whether \p prefix means the same in both scopes, or is not declared in \p used.
bool MeansTheSame(const RcString& prefix, const NamespaceScope* used, const NamespaceScope* scope) {
  const std::optional<RcString> name = FindNamespace(used, prefix);
  return !name.has_value() || name == FindNamespace(scope, prefix);
}

}  // namespace

std::shared_ptr<const NamespaceScope> NamespaceScopeOf(Registry& registry, Entity node) {
  std::vector<Entity> ancestors;
  for (Entity current = registry.get<TreeComponent>(node).parent();
       current != entt::null && registry.valid(current);
       current = registry.get<TreeComponent>(current).parent()) {
    ancestors.push_back(current);
  }
  std::shared_ptr<const NamespaceScope> scope;
  for (const Entity ancestor : ancestors | std::views::reverse) {
    scope = StoredScope(registry, ancestor, std::move(scope));
  }
  return NamespaceScopeInside(registry, node, std::move(scope));
}

std::shared_ptr<const NamespaceScope> NamespaceScopeInside(
    const Registry& registry, Entity element, std::shared_ptr<const NamespaceScope> parent) {
  const auto* attributes = registry.try_get<AttributesComponent>(element);
  if (attributes == nullptr) {
    return parent;
  }
  std::unordered_map<RcString, RcString> names;
  attributes->forEachAttributeName([&](const xml::XMLQualifiedNameRef& name) {
    if (const std::optional<RcString> prefix = DeclaredPrefix(name)) {
      names.try_emplace(*prefix, attributes->getAttribute(name).value_or(RcString()));
    }
  });
  if (names.empty()) {
    return parent;
  }
  return std::make_shared<const NamespaceScope>(
      NamespaceScope{.parent = std::move(parent), .names = std::move(names)});
}

std::optional<RcString> FindNamespace(const NamespaceScope* scope, const RcString& prefix) {
  for (; scope != nullptr; scope = scope->parent.get()) {
    if (const auto it = scope->names.find(prefix); it != scope->names.end()) {
      return it->second;
    }
  }
  return std::nullopt;
}

RcString DefaultNamespaceIn(const NamespaceScope* scope) {
  return FindNamespace(scope, RcString()).value_or(RcString());
}

bool HasSameNamespaces(const NamespaceScope* used, const NamespaceScope* scope) {
  if (DefaultNamespaceIn(used) != DefaultNamespaceIn(scope)) {
    return false;
  }
  std::unordered_set<const NamespaceScope*> around;
  for (const NamespaceScope* current = scope; current != nullptr; current = current->parent.get()) {
    around.insert(current);
  }
  // INVARIANT: A prefix can only differ if it is declared inside of the innermost scope that both
  // have. So the cost does not depend on the number of declarations that they share.
  const NamespaceScope* shared = used;
  for (; shared != nullptr && !around.contains(shared); shared = shared->parent.get()) {}
  for (const NamespaceScope* start : {used, scope}) {
    for (const NamespaceScope* current = start; current != shared;
         current = current->parent.get()) {
      for (const auto& [prefix, name] : current->names) {
        if (!MeansTheSame(prefix, used, scope)) {
          return false;
        }
      }
    }
  }
  return true;
}

}  // namespace donner::svg::source
