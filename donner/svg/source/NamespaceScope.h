#pragma once
/// @file

#include <memory>
#include <optional>
#include <unordered_map>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"

namespace donner::svg::source {

/**
 * The namespace declarations of an element, and those around it. It never changes, so everything
 * that needs the namespaces of a place in the document shares one object.
 *
 * A null pointer is the scope of a place without any declaration.
 */
struct NamespaceScope {
  /// Scope around the element.
  std::shared_ptr<const NamespaceScope> parent;
  /// Namespace names by prefix. The prefix of the default namespace is empty.
  std::unordered_map<RcString, RcString> names;
};

/**
 * The namespaces that are in scope for \p node, including its own declarations. While the
 * declarations stay the same, this returns the same object for all nodes without own declarations.
 *
 * @param registry Registry of the document. Stores the scopes of the ancestors of \p node.
 * @param node Node in a tree.
 */
[[nodiscard]] std::shared_ptr<const NamespaceScope> NamespaceScopeOf(Registry& registry,
                                                                     Entity node);

/**
 * The scope that \p element would have as a child of an element with the scope \p parent.
 *
 * @param registry Registry of the document.
 * @param element Element whose declarations are used.
 * @param parent Scope around the element.
 */
[[nodiscard]] std::shared_ptr<const NamespaceScope> NamespaceScopeInside(
    const Registry& registry, Entity element, std::shared_ptr<const NamespaceScope> parent);

/// The name of the namespace with \p prefix in \p scope, or `std::nullopt` if it is not declared.
[[nodiscard]] std::optional<RcString> FindNamespace(const NamespaceScope* scope,
                                                    const RcString& prefix);

/// The name of the default namespace in \p scope, which is empty without a declaration.
[[nodiscard]] RcString DefaultNamespaceIn(const NamespaceScope* scope);

/// Whether \p scope has every prefix of \p used, with the same namespace, and the same default
/// namespace.
[[nodiscard]] bool HasSameNamespaces(const NamespaceScope* used, const NamespaceScope* scope);

}  // namespace donner::svg::source
