#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/Expected.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/RcString.h"
#include "donner/base/xml/XMLQualifiedName.h"

namespace donner::components {

/// Kind of atomic tree mutation carried inside a \ref TreeChange group.
enum class TreeChangeKind : std::uint8_t {
  SetAttribute,                   ///< Set `attributeName` to `value` on `node`.
  RemoveAttribute,                ///< Remove `attributeName` from `node`.
  InsertNode,                     ///< Insert `child` under `node` before `reference` (or append).
  RemoveNode,                     ///< Remove `child` from `node`.
  ReplaceText,                    ///< Replace the text/node value of `node` with `value`.
  ReplaceElementKeepingChildren,  ///< Replace `node` with `child`, moving children onto `child`.
};

/**
 * One primitive change to the XML/SVG document tree.
 *
 * A move is represented as a \ref TreeChangeKind::RemoveNode followed by a
 * \ref TreeChangeKind::InsertNode in the same group.
 */
struct TreeChange {
  /// Operation kind.
  TreeChangeKind kind = TreeChangeKind::SetAttribute;
  /// Target element/node or parent.
  EntityHandle node;
  /// Child or replacement element handle.
  EntityHandle child;
  /// Sibling to insert before, or invalid.
  EntityHandle reference;
  /// Qualified name for attribute changes.
  xml::XMLQualifiedName attributeName = xml::XMLQualifiedName("");
  /// New attribute or text value.
  RcString value;
  /// Whether a `transform` attribute write should mark settled paint dirty.
  bool markSettledTransformPaint = true;
  /// When true, the caller already updated model-level state (such as `StyleComponent`), so
  /// \ref ExecuteTreeChanges skips \ref TreeModelHooks::applyAttribute.
  bool skipModelHook = false;

  /// Convenience builder for \ref TreeChangeKind::SetAttribute.
  static TreeChange SetAttribute(EntityHandle node, const xml::XMLQualifiedNameRef& name,
                                 const RcString& value, bool markSettledTransformPaint = true);

  /// Convenience builder for \ref TreeChangeKind::RemoveAttribute.
  static TreeChange RemoveAttribute(EntityHandle node, const xml::XMLQualifiedNameRef& name);

  /// Convenience builder for \ref TreeChangeKind::InsertNode.
  static TreeChange InsertNode(EntityHandle parent, EntityHandle child,
                               EntityHandle reference = EntityHandle());

  /// Convenience builder for \ref TreeChangeKind::RemoveNode.
  static TreeChange RemoveNode(EntityHandle parent, EntityHandle child);

  /// Convenience builder for \ref TreeChangeKind::ReplaceText.
  static TreeChange ReplaceText(EntityHandle node, const RcString& value);

  /// Convenience builder for \ref TreeChangeKind::ReplaceElementKeepingChildren.
  static TreeChange ReplaceElementKeepingChildren(EntityHandle oldElement, EntityHandle newElement);
};

/**
 * Optional observer attached to a document tree to keep a projection (such as source text) in
 * lockstep with committed \ref TreeChange groups.
 *
 * All validation and memory reservation happen in \ref check before any tree state changes, so
 * \ref commit cannot fail.
 */
class TreeObserver {
public:
  virtual ~TreeObserver() = default;

  /**
   * Validate and prepare \p group without mutating any visible state.
   *
   * The observer may append or splice neighboring whitespace changes into \p group (for example
   * carrying indentation when moving a node). The executor re-validates resource limits if
   * \p group grows.
   *
   * @param group Ordered list of primitive tree changes to execute atomically.
   * @return Empty success value, or a \ref DomError refusing the entire group.
   */
  virtual Expected<void, DomError> check(std::vector<TreeChange>& group) = 0;

  /// Commit the changes previously prepared by \ref check. Cannot fail.
  virtual void commit() = 0;

  /// Whether the caller of \ref ExecuteTreeChanges still uses the nodes that the changes remove.
  /// Otherwise they are freed, unless something else holds them.
  [[nodiscard]] virtual bool usesRemovedNodes() const { return false; }

  /// Current accepted source text, or empty when no source view is attached.
  [[nodiscard]] virtual std::string_view sourceText() const { return {}; }

  /// Current source revision, or `0` when no source view is attached.
  [[nodiscard]] virtual std::uint64_t sourceVersion() const { return 0; }

  /// Configured source-size limit in bytes, or `0` when no source view is attached.
  [[nodiscard]] virtual std::size_t maximumSourceSize() const { return 0; }

  /// Whether the attached source view has no unaccepted edits covering the document.
  [[nodiscard]] virtual bool hasCleanSourceProjection() const { return false; }

  /// Full byte range of \p node in the attached source view, if attached.
  [[nodiscard]] virtual std::optional<SourceRange> nodeRange(EntityHandle /*node*/) const {
    return std::nullopt;
  }

  /// Byte range of \p node's opening tag in the attached source view, if available.
  [[nodiscard]] virtual std::optional<SourceRange> openingTagRange(EntityHandle /*node*/) const {
    return std::nullopt;
  }

  /// Byte range of \p node's closing tag in the attached source view, if available.
  [[nodiscard]] virtual std::optional<SourceRange> closingTagRange(EntityHandle /*node*/) const {
    return std::nullopt;
  }

  /// Byte range of \p node's inner content/value in the attached source view, if available.
  [[nodiscard]] virtual std::optional<SourceRange> valueRange(EntityHandle /*node*/) const {
    return std::nullopt;
  }

  /// Byte range of \p name's attribute on \p node in the attached source view, if available.
  [[nodiscard]] virtual std::optional<SourceRange> attributeRange(
      EntityHandle /*node*/, const xml::XMLQualifiedNameRef& /*name*/) const {
    return std::nullopt;
  }

  /// Unquoted byte range of \p name's attribute value on \p node in the attached source view.
  [[nodiscard]] virtual std::optional<SourceRange> attributeValueRange(
      EntityHandle /*node*/, const xml::XMLQualifiedNameRef& /*name*/) const {
    return std::nullopt;
  }
};

/**
 * Optional document-layer hooks called by \ref ExecuteTreeChanges when applying validated changes.
 *
 * Plain XML documents leave these empty and fall back to direct \ref TreeComponent,
 * \ref AttributesComponent, and \ref XMLValueComponent mutations.
 */
struct TreeModelHooks {
  /// Acquires write access and defers detached-node collection for the duration of the group. It is
  /// read without access, so it is set when the document is created and never changes.
  std::function<std::shared_ptr<void>()> acquireWriteBatch;

  /// Root element of the document. In a document made by code it is not a child of the document
  /// node, so the limits count its nodes from here.
  Entity documentElement = entt::null;

  /// Whether \p entity is in the tree only to draw the document, such as an instance of a shared
  /// element. Limits do not count it.
  bool (*isOnlyForDrawing)(const Registry& registry, Entity entity) = nullptr;

  /// Called after an attribute is set or removed on \p element.
  std::function<void(EntityHandle element, const xml::XMLQualifiedNameRef& name, bool removed,
                     bool markSettledTransformPaint)>
      applyAttribute;

  /// Called after text/value or structural child changes affecting \p element's contents.
  std::function<void(EntityHandle element)> applyContents;

  /// Called before a group of several changes. While the returned object exists, the other hooks do
  /// not update the contents of an element, because \ref applyContents follows for each one once.
  std::function<std::shared_ptr<void>()> deferContents;

  /// Applies a validated node insertion (including document-specific invalidation and lifetimes).
  std::function<void(EntityHandle parent, EntityHandle child, EntityHandle reference)> onInsert;

  /// Applies a validated node removal (including document-specific invalidation and lifetimes).
  std::function<void(EntityHandle parent, EntityHandle child)> onRemove;

  /// Applies a validated element replacement moving children from \p oldElement to \p newElement.
  std::function<void(EntityHandle oldElement, EntityHandle newElement)> onReplaceElement;

  /// Called once when all changes of an edit are made. \p changes is empty for an attribute that is
  /// changed without \ref ExecuteTreeChanges.
  std::function<void(std::span<const TreeChange> changes)> afterChanges;

  /// Raises the document mutation revision once after a non-empty group commits.
  std::function<void(EntityHandle anchor)> bumpRevision;
};

/// Whether \p name is a valid name of an element or an attribute, with at most one prefix. The
/// prefix can also be a part of the local name.
[[nodiscard]] bool IsValidXmlName(const xml::XMLQualifiedNameRef& name);

/**
 * Check that a node of the type of \p parent can have a child of the type of \p child, and the name
 * of \p child. Does not look at the descendants of \p child, which had the same check.
 *
 * @param registry Registry with both nodes.
 * @param parent Node that gets the child.
 * @param child Node to insert.
 * @return The error if the insertion is not possible.
 */
[[nodiscard]] Expected<void, DomError> CheckInsertedNode(const Registry& registry, Entity parent,
                                                         Entity child);

/**
 * Validate, check with any attached \ref TreeObserver, and atomically apply \p group.
 *
 * Step 1 acquires the optional write batch and validates arguments, cycles, XML names, and
 * attached-only node/depth/attribute limits sequentially across \p group. Step 2 calls
 * `observer->check(group)` if attached and re-checks limits if \p group grew. Step 3 applies all
 * changes, notifies \ref TreeModelHooks, calls `observer->commit()`, and bumps revision once.
 *
 * @param registry Registry owning the document tree.
 * @param group Ordered list of tree changes to validate and apply.
 * @return Empty success value, or a \ref DomError leaving the tree and observer untouched.
 */
Expected<void, DomError> ExecuteTreeChanges(Registry& registry, std::vector<TreeChange>& group);

/// Why a group of tree changes is refused.
struct TreeChangeError {
  DomError error;  ///< The error for the caller of a DOM method.
  /// The limit that the tree would go over, or \ref DiagnosticKind::General.
  DiagnosticKind kind = DiagnosticKind::General;
};

/// Like \ref ExecuteTreeChanges, for a caller that has to know which limit refused the group.
Expected<void, TreeChangeError> TryTreeChanges(Registry& registry, std::vector<TreeChange>& group);

}  // namespace donner::components
