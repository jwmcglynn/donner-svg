#include "donner/svg/InsertedSvgNames.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"

namespace donner::svg::internal {
namespace {

using donner::components::AttributesComponent;
using donner::components::TreeComponent;
using xml::components::kSvgNamespaceUri;

/// The declaration of a prefix, or of the default namespace if the prefix is empty.
struct NamespaceDeclaration {
  RcString prefix;  ///< Declared prefix.
  RcString uri;     ///< Namespace that the prefix gets.
};

/// The attribute that declares \p prefix, or the default namespace if it is empty.
xml::XMLQualifiedName DeclarationName(const RcString& prefix) {
  const RcString xmlns("xmlns");
  return prefix.empty() ? xml::XMLQualifiedName(xmlns) : xml::XMLQualifiedName(xmlns, prefix);
}

std::optional<RcString> AttributeValue(EntityHandle node, const xml::XMLQualifiedNameRef& name) {
  const auto* attributes = node.try_get<AttributesComponent>();
  return attributes != nullptr ? attributes->getAttribute(name) : std::nullopt;
}

/// Whether \p node has its own declaration of \p prefix.
bool DeclaresPrefix(EntityHandle node, const RcString& prefix) {
  const auto* attributes = node.try_get<AttributesComponent>();
  return attributes != nullptr &&
         std::ranges::any_of(attributes->attributes(), [&](const xml::XMLQualifiedNameRef& name) {
           return xml::DeclaredNamespacePrefix(name) == prefix;
         });
}

EntityHandle ParentOf(EntityHandle node) {
  const Entity parent = node.get<TreeComponent>().parent();
  return parent != entt::null ? EntityHandle(*node.registry(), parent) : EntityHandle();
}

EntityHandle DocumentElement(Registry& registry) {
  return EntityHandle(registry, registry.ctx().get<components::SVGDocumentContext>().rootEntity);
}

bool IsInDocumentTree(EntityHandle node) {
  const EntityHandle documentElement = DocumentElement(*node.registry());
  for (EntityHandle current = node; current; current = ParentOf(current)) {
    if (current == documentElement) {
      return true;
    }
  }
  return false;
}

/// Add the prefixes that an element with \p attributes declares to \p declared, and those of them
/// that mean the SVG namespace and are new to \p svgPrefixes.
void AddDeclaredPrefixes(const AttributesComponent& attributes, std::set<RcString>& declared,
                         std::set<RcString>& svgPrefixes) {
  for (const xml::XMLQualifiedNameRef& name : attributes.attributes()) {
    const std::optional<RcString> prefix = xml::DeclaredNamespacePrefix(name);
    if (prefix.has_value() && declared.insert(*prefix).second &&
        attributes.getAttribute(name) == kSvgNamespaceUri) {
      svgPrefixes.insert(*prefix);
    }
  }
}

/// What the ancestors of a node say about a place in the document.
struct PlaceInDocument {
  bool isInDocumentTree = false;  ///< Whether the node is the root element or inside it.
  /// Prefixes that mean the SVG namespace at the node. The default namespace has an empty prefix.
  std::set<RcString> svgPrefixes;
};

/// Find the place of \p node. Visits \p node and each of its ancestors once.
PlaceInDocument PlaceOf(EntityHandle node) {
  const Registry& registry = *node.registry();
  const Entity documentElement = DocumentElement(*node.registry()).entity();
  // INVARIANT: Look up the storages once and not for each ancestor. Each insertion takes this walk,
  // so it decides how long it takes to build a deep tree.
  const auto* trees = registry.storage<TreeComponent>();
  const auto* allAttributes = registry.storage<AttributesComponent>();

  PlaceInDocument result;
  std::set<RcString> declared;
  for (Entity current = node.entity(); current != entt::null;
       current = trees->get(current).parent()) {
    result.isInDocumentTree = result.isInDocumentTree || current == documentElement;
    if (allAttributes == nullptr || !allAttributes->contains(current)) {
      continue;
    }
    if (const auto& attributes = allAttributes->get(current); attributes.hasNamespaceOverrides()) {
      AddDeclaredPrefixes(attributes, declared, result.svgPrefixes);
    }
  }
  return result;
}

Unexpected<DomError> Refuse(std::string_view message) {
  return Unexpected(DomError{DomErrorType::OperationError, RcString(message)});
}

/**
 * Keeps the SVG elements of one subtree in the SVG namespace while the subtree is inserted, as
 * \ref InsertAllWithSvgNames describes.
 *
 * The constructor only plans the changes, so that their cost does not grow with the number of
 * declarations times the size of the document.
 */
class InsertedSvgNames {
public:
  /**
   * Plan the changes in a subtree.
   *
   * @param insertion Subtree, and an element in the document tree that will receive it.
   * @param parentPrefixes Prefixes that mean the SVG namespace at the element that will receive it.
   */
  InsertedSvgNames(const SvgInsertion& insertion, std::set<RcString> parentPrefixes)
      : root_(insertion.root),
        isMove_(IsInDocumentTree(insertion.root)),
        parentPrefixes_(std::move(parentPrefixes)) {
    // INVARIANT: A document that was not parsed has no declarations, and its elements are in the
    // SVG namespace anyway. The writer declares the namespace on the root element.
    if (parentPrefixes_.empty() &&
        PlaceOf(DocumentElement(*root_.registry())).svgPrefixes.empty()) {
      return;
    }
    if (isMove_) {
      planMove();
      return;
    }
    const RcString& parentPrefix = insertion.parent.get<TreeComponent>().tagName().namespacePrefix;
    if (parentPrefixes_.contains(parentPrefix)) {
      preferredPrefix_ = parentPrefix;
    } else if (!parentPrefixes_.empty()) {
      preferredPrefix_ = *parentPrefixes_.begin();
    }
    forEachNode([this](EntityHandle node) { planNewNode(node); });
  }

  /// Change the names and add the declarations, or change nothing if they do not fit.
  Expected<void, DomError> apply() {
    for (const Rename& rename : renames_) {
      rename.node.get<TreeComponent>().setTagName(rename.newName);
    }
    for (Declarations& declarations : declarations_) {
      if (Expected<void, DomError> declared = declare(declarations); !declared) {
        restore();
        return declared;
      }
    }
    return {};
  }

  /// Undo \ref apply.
  void restore() {
    for (const Rename& rename : renames_) {
      rename.node.get<TreeComponent>().setTagName(rename.oldName);
    }
    for (Declarations& declarations : declarations_) {
      if (declarations.isApplied) {
        removeDeclarations(declarations);
      }
    }
  }

private:
  using Budget = components::ParsedPayloadResourceBudget;

  struct Rename {
    EntityHandle node;
    xml::XMLQualifiedName oldName;
    xml::XMLQualifiedName newName;
  };

  struct Declarations {
    EntityHandle node;
    std::vector<NamespaceDeclaration> added;
    bool isApplied = false;
    std::size_t oldReservedBytes = 0;  //!< Payload bytes that \ref node had before.
  };

  /// Visit the nodes of the subtree in document order, without the instances of `<use>` elements.
  template <typename Visitor>
  void forEachNode(const Visitor& visit) const {
    donner::components::ForAllChildrenRecursivePruned(root_, [&visit](EntityHandle node) {
      if (node.all_of<components::ShadowEntityComponent>()) {
        return false;
      }
      visit(node);
      return true;
    });
  }

  /// Whether \p node is in the SVG namespace, or `std::nullopt` if it has no SVG element.
  static std::optional<bool> isInSvgNamespace(EntityHandle node) {
    const auto* type = node.try_get<components::ElementTypeComponent>();
    return type != nullptr ? std::make_optional(type->inSvgNamespace()) : std::nullopt;
  }

  static std::optional<RcString> namespaceUri(EntityHandle node, const RcString& prefix) {
    const Registry& registry = *node.registry();
    return registry.ctx().get<xml::components::XMLNamespaceContext>().getNamespaceUri(
        registry, node.entity(), prefix);
  }

  void planMove() {
    std::set<RcString> lostPrefixes;
    forEachNode([&](EntityHandle node) {
      const RcString& prefix = node.get<TreeComponent>().tagName().namespacePrefix;
      if (isInSvgNamespace(node) == true && !parentPrefixes_.contains(prefix)) {
        lostPrefixes.insert(prefix);
      }
    });
    if (lostPrefixes.empty()) {
      return;
    }
    const std::set<RcString> rootPrefixes = PlaceOf(root_).svgPrefixes;
    std::vector<NamespaceDeclaration> added;
    for (const RcString& prefix : lostPrefixes) {
      if (rootPrefixes.contains(prefix) && !DeclaresPrefix(root_, prefix)) {
        added.push_back({.prefix = prefix, .uri = RcString(kSvgNamespaceUri)});
      }
    }
    if (!added.empty()) {
      declarations_.push_back({.node = root_, .added = std::move(added)});
    }
  }

  void planNewNode(EntityHandle node) {
    std::optional<RcString> defaultUri = AttributeValue(node, xml::XMLQualifiedNameRef("xmlns"));
    if (!defaultUri) {
      defaultUri = plannedParentDefault(node);
    }
    if (const std::optional<NamespaceDeclaration> added = plannedDeclaration(node, defaultUri)) {
      declarations_.push_back({.node = node, .added = {*added}});
      if (added->prefix.empty()) {
        defaultUri = added->uri;
      }
    }
    if (defaultUri) {
      defaultUris_.emplace(node.entity(), *defaultUri);
    }
  }

  /// Default namespace that the parent of \p node will have from a declaration in the subtree.
  std::optional<RcString> plannedParentDefault(EntityHandle node) const {
    const auto it = defaultUris_.find(node.get<TreeComponent>().parent());
    return it != defaultUris_.end() ? std::make_optional(it->second) : std::nullopt;
  }

  /// Whether the default namespace is the SVG namespace after the change, where \p defaultUri is
  /// the one that the subtree declares, if any.
  bool isSvgDefault(const std::optional<RcString>& defaultUri) const {
    return defaultUri ? *defaultUri == kSvgNamespaceUri : parentPrefixes_.contains(RcString());
  }

  /// Plan the name of \p node, where \p defaultUri is the default namespace if the subtree declares
  /// one. A node without an SVG element keeps its name, which can mean another namespace at the new
  /// place.
  /// @return The namespace that \p node has to declare, if any.
  std::optional<NamespaceDeclaration> plannedDeclaration(
      EntityHandle node, const std::optional<RcString>& defaultUri) {
    const std::optional<bool> inSvgNamespace = isInSvgNamespace(node);
    if (!inSvgNamespace) {
      return std::nullopt;
    }
    return *inSvgNamespace ? planSvgName(node, defaultUri) : foreignDefault(node, defaultUri);
  }

  /// Give \p node a prefix that means the SVG namespace, or no prefix if there is none. An element
  /// that declares another default namespace itself keeps its name and declares its prefix.
  /// @return The namespace that \p node has to declare, if any.
  std::optional<NamespaceDeclaration> planSvgName(EntityHandle node,
                                                  const std::optional<RcString>& defaultUri) {
    const xml::XMLQualifiedName oldName = node.get<TreeComponent>().tagName();
    for (const RcString& prefix : {oldName.namespacePrefix, RcString(), preferredPrefix_}) {
      const std::optional<RcString> uri = prefix.empty() ? defaultUri : namespaceUri(node, prefix);
      if (uri ? *uri == kSvgNamespaceUri : parentPrefixes_.contains(prefix)) {
        planRename(node, oldName, prefix);
        return std::nullopt;
      }
    }
    const bool declaresDefault = DeclaresPrefix(node, RcString());
    const RcString prefix = declaresDefault ? oldName.namespacePrefix : RcString();
    if (DeclaresPrefix(node, prefix)) {
      return std::nullopt;
    }
    planRename(node, oldName, prefix);
    return NamespaceDeclaration{.prefix = prefix, .uri = RcString(kSvgNamespaceUri)};
  }

  /// The default namespace that \p node, which is not in the SVG namespace, has to declare because
  /// the default namespace above it would move it there.
  std::optional<NamespaceDeclaration> foreignDefault(
      EntityHandle node, const std::optional<RcString>& defaultUri) const {
    if (!node.get<TreeComponent>().tagName().namespacePrefix.empty() || !isSvgDefault(defaultUri)) {
      return std::nullopt;
    }
    const RcString currentUri = namespaceUri(node, RcString()).value_or(RcString());
    return currentUri != kSvgNamespaceUri
               ? std::make_optional(NamespaceDeclaration{.prefix = RcString(), .uri = currentUri})
               : std::nullopt;
  }

  void planRename(EntityHandle node, const xml::XMLQualifiedName& oldName, const RcString& prefix) {
    if (prefix != oldName.namespacePrefix) {
      renames_.push_back({.node = node,
                          .oldName = oldName,
                          .newName = xml::XMLQualifiedName(prefix, oldName.name)});
    }
  }

  /// Add \p declarations to their node and reserve the bytes for them. After an error, they still
  /// have to be removed.
  Expected<void, DomError> declare(Declarations& declarations) {
    const EntityHandle node = declarations.node;
    Registry& registry = *node.registry();
    auto& budget = registry.ctx().get<Budget>();
    declarations.oldReservedBytes =
        budget.reservedBytes(node.entity(), Budget::Category::Attribute);
    declarations.isApplied = true;

    // INVARIANT: Do not call the hooks that follow a changed `xmlns` attribute. They would take the
    // namespaces of a subtree without a parent from its names, and SVG elements would lose theirs.
    auto& attributes = node.get_or_emplace<AttributesComponent>();
    for (const NamespaceDeclaration& added : declarations.added) {
      attributes.setAttribute(registry, DeclarationName(added.prefix), added.uri);
    }
    if (attributes.attributeCount() > maximumAttributes()) {
      return Refuse("Element exceeds maximum attributes-per-element limit");
    }

    const std::optional<std::size_t> bytes = components::AttributePayloadBytes(node);
    if (!bytes) {
      budget.recordRejection();
    }
    if (!bytes || !budget.reserve(node.entity(), *bytes, Budget::Category::Attribute)) {
      return Refuse("Namespace declarations exceed the document parsed-payload budget");
    }
    invalidateAttachedCounts();
    return {};
  }

  void removeDeclarations(Declarations& declarations) {
    const EntityHandle node = declarations.node;
    Registry& registry = *node.registry();
    auto& attributes = node.get<AttributesComponent>();
    for (const NamespaceDeclaration& added : declarations.added) {
      attributes.removeAttribute(registry, DeclarationName(added.prefix));
    }
    (void)registry.ctx().get<Budget>().reserve(node.entity(), declarations.oldReservedBytes,
                                               Budget::Category::Attribute);
    declarations.isApplied = false;
    invalidateAttachedCounts();
  }

  std::uint64_t maximumAttributes() const {
    using Context = xml::components::XMLDocumentContext;
    const auto* context = root_.registry()->ctx().find<Context>();
    return context != nullptr ? context->maximumSourceEditAttributesPerElement
                              : Context::kDefaultMaximumSourceEditAttributesPerElement;
  }

  /// Let the next change count the attributes in the document tree again, if this changed them.
  void invalidateAttachedCounts() const {
    auto* context = root_.registry()->ctx().find<xml::components::XMLDocumentContext>();
    if (isMove_ && context != nullptr) {
      context->attachedCountsValid = false;
    }
  }

  EntityHandle root_;
  bool isMove_;                        //!< Whether the subtree is in the document tree already.
  std::set<RcString> parentPrefixes_;  //!< Prefixes that mean the SVG namespace at the parent.
  RcString preferredPrefix_;           //!< One of \ref parentPrefixes_, if there is any.
  std::unordered_map<Entity, RcString> defaultUris_;  //!< Default namespaces after the change.
  std::vector<Rename> renames_;
  std::vector<Declarations> declarations_;
};

void RestoreAll(std::span<InsertedSvgNames> names) {
  for (InsertedSvgNames& entry : std::views::reverse(names)) {
    entry.restore();
  }
}

}  // namespace

Expected<void, DomError> InsertAllWithSvgNames(
    std::span<const SvgInsertion> insertions,
    const std::function<Expected<void, DomError>()>& insert) {
  std::vector<InsertedSvgNames> names;
  names.reserve(insertions.size());
  for (const SvgInsertion& insertion : insertions) {
    if (PlaceInDocument place = PlaceOf(insertion.parent); place.isInDocumentTree) {
      names.emplace_back(insertion, std::move(place.svgPrefixes));
    }
  }
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (Expected<void, DomError> applied = names[i].apply(); !applied) {
      RestoreAll(std::span(names).first(i));
      return applied;
    }
  }
  Expected<void, DomError> inserted = insert();
  if (!inserted) {
    RestoreAll(names);
  }
  return inserted;
}

}  // namespace donner::svg::internal
