#pragma once
/// @file

#include <optional>
#include <string>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Expected.h"
#include "donner/base/xml/XMLWriter.h"

namespace donner::xml::internal {

/// Optional customization for writing raw ECS tree entities.
struct XmlEntityWriteOptions {
  /// Returns true for entities that should be omitted (for example shadow trees).
  bool (*skipEntity)(const Registry&, Entity) = nullptr;
  /// Returns true for element entities created without an `XMLNodeTypeComponent`.
  bool (*isElementEntity)(const Registry&, Entity) = nullptr;
  /// Namespace URI of the root element. If not empty, the root element declares it for its own
  /// prefix, or as the default namespace, unless it has such a declaration.
  std::string_view rootNamespaceUri;
  /// Returns whether an element belongs to \ref rootNamespaceUri, or `std::nullopt` if unknown. If
  /// set, a root element outside of that namespace does not declare it, and every element without a
  /// prefix gets a default namespace declaration if the text would otherwise change the answer.
  std::optional<bool> (*isInRootNamespace)(const Registry&, Entity) = nullptr;
  /// If set, the root element also declares every namespace prefix that names in the subtree use
  /// and that it only inherits, so the text stands on its own. A prefix is looked up from the root
  /// element upwards and then, for an element outside of the document tree, from this entity.
  Entity inheritedNamespaceScope = entt::null;
  /// When set, overrides the parent default namespace URI assumed while writing \p root so
  /// unprefixed elements emit `xmlns` only when their namespace differs from the insertion site.
  std::optional<RcString> parentDefaultNamespaceUri;
};

/**
 * Validate whether \p name is a valid XML 1.0 NCName (no colon, valid start/name chars).
 *
 * @param name Candidate local name or namespace prefix.
 */
bool IsValidXmlNCName(std::string_view name);

/**
 * Write \p root and its descendants as well-formed XML without adding whitespace.
 * Refuses unrepresentable names, characters, comments, CDATA, or PIs rather than omitting them.
 *
 * @param root Entity handle carrying a `TreeComponent`.
 * @param options Optional skip predicate and namespace declarations of the root element.
 * @return Serialized XML bytes, or a \ref WriteError.
 */
Expected<std::string, WriteError> WriteXmlEntity(EntityHandle root,
                                                 XmlEntityWriteOptions options = {});

}  // namespace donner::xml::internal
