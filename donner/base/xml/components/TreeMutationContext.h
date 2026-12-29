#pragma once
/// @file

#include <cstdint>
#include <functional>
#include <memory>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcStringOrRef.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeObserver.h"
#include "donner/base/xml/components/XMLValueComponent.h"

namespace donner::components {

/**
 * Document-local hooks for tree mutations.
 *
 * Always installed in `Registry::ctx()` by the owning document model:
 * \ref donner::xml::XMLDocument installs the `Default*` callbacks below (which operate on
 * \ref TreeComponent directly), and a document model built on top may overwrite the individual
 * callbacks after construction, for example to add invalidation and lifetime tracking.
 * \ref donner::xml::XMLNode mutation methods always go through the context, so the lookup never
 * needs to fall back to a direct \ref TreeComponent path -
 * `Registry::ctx().contains<TreeMutationContext>()` is an invariant of any registry exposed
 * through one of the document facades.
 */
struct TreeMutationContext {
  /// Default ctor installs the basic XML callbacks. A document model built on top may overwrite the
  /// individual function fields after construction.
  TreeMutationContext()
      : insertBefore(DefaultInsertBefore),
        appendChild(DefaultAppendChild),
        replaceChild(DefaultReplaceChild),
        removeChild(DefaultRemoveChild),
        remove(DefaultRemove),
        setValue(DefaultSetValue),
        retainRemovedNodes(DefaultRetainRemovedNodes),
        freeRemovedNodes(DefaultFreeRemovedNodes) {}

  /// Callback for `insertBefore(parent, newNode, referenceNode)`.
  std::function<void(EntityHandle parent, EntityHandle newNode, EntityHandle referenceNode)>
      insertBefore;

  /// Callback for `appendChild(parent, child)`.
  std::function<void(EntityHandle parent, EntityHandle child)> appendChild;

  /// Callback for `replaceChild(parent, newChild, oldChild)`.
  std::function<void(EntityHandle parent, EntityHandle newChild, EntityHandle oldChild)>
      replaceChild;

  /// Callback for `removeChild(parent, child)`.
  std::function<void(EntityHandle parent, EntityHandle child)> removeChild;

  /// Callback for `remove(entity)`.
  std::function<void(EntityHandle entity)> remove;

  /// Callback for a node value assignment, allowing document-specific style invalidation.
  std::function<void(EntityHandle node, const RcStringOrRef& value)> setValue;

  /**
   * Called by an edit that removes nodes and then still uses them. A model that frees removed nodes
   * keeps them while the returned object exists. The result may be null.
   */
  std::function<std::shared_ptr<void>()> retainRemovedNodes;

  /// Called when an edit no longer needs the nodes that it or an earlier edit removed.
  std::function<void()> freeRemovedNodes;

  /**
   * Called for each insertion made directly on a node, through
   * \ref donner::xml::XMLNode::insertBefore, \ref donner::xml::XMLNode::appendChild or
   * \ref donner::xml::XMLNode::replaceChild. Empty by default.
   *
   * The callback must call `change` once, which makes the change. It can then update what it
   * derives from the tree, in the same lock if it uses one. `insertedNode` is the root of the
   * inserted subtree (or an invalid handle when not an insertion).
   */
  std::function<void(const std::function<void()>& change, EntityHandle insertedNode)> directChange;

  /// The basic XML model never frees removed nodes, so there is nothing to retain.
  static std::shared_ptr<void> DefaultRetainRemovedNodes() { return nullptr; }

  /// The basic XML model never frees removed nodes.
  static void DefaultFreeRemovedNodes() {}

  /// Whether \p node, and the detached subtree that contains it, stays alive after the subtree was
  /// removed. Unset if the document never destroys detached nodes. Used to count the nodes that an
  /// edit leaves in the document.
  std::function<bool(EntityHandle node)> isRetainedWhenDetached;

  /// Assign a value in the basic XML model.
  /// @param node Node receiving the new value.
  /// @param value New text or node value.
  static void DefaultSetValue(EntityHandle node, const RcStringOrRef& value) {
    node.get_or_emplace<donner::xml::components::XMLValueComponent>().value = RcString(value);
  }

  /**
   * Optional observer (for example a source view) kept in sync via \ref ExecuteTreeChanges.
   *
   * The pointer changes only with write access. The owner of the observer can release it at any
   * time and on any thread, without access to the document. Whoever uses the observer holds the
   * result of \ref currentObserver meanwhile, so that it stays alive.
   */
  std::weak_ptr<TreeObserver> observer;

  /// The observer, or null if there is none or its owner released it.
  [[nodiscard]] std::shared_ptr<TreeObserver> currentObserver() const { return observer.lock(); }

  /// Whether there is an observer that its owner did not release.
  [[nodiscard]] bool hasObserver() const { return !observer.expired(); }

  /// Optional document-layer hooks invoked by \ref ExecuteTreeChanges.
  TreeModelHooks modelHooks;

  /// Number of children that edits read to find the text of their parent, so that tests can compare
  /// it with the size of an edit.
  std::uint64_t textSiblingsRead = 0;

  /// Parent whose text is still right after the last change of the tree, which added or removed one
  /// of its child elements. Lets \ref TreeModelHooks::applyContents skip reading its children.
  Entity parentWithCurrentText = entt::null;

  /// Basic XML defaults - operate on \ref TreeComponent directly.
  static void DefaultInsertBefore(EntityHandle parent, EntityHandle newNode,
                                  EntityHandle referenceNode) {
    parent.get<TreeComponent>().insertBefore(*parent.registry(), newNode.entity(),
                                             referenceNode ? referenceNode.entity() : entt::null);
  }

  /// Append a child through the default ECS tree operation.
  /// @param parent Destination parent in the same registry as the child.
  /// @param child Element to append.
  static void DefaultAppendChild(EntityHandle parent, EntityHandle child) {
    parent.get<TreeComponent>().appendChild(*parent.registry(), child.entity());
  }

  /// Replace a child through the default ECS tree operation.
  /// @param parent Parent containing the old child.
  /// @param newChild Replacement child in the same registry.
  /// @param oldChild Child to replace.
  static void DefaultReplaceChild(EntityHandle parent, EntityHandle newChild,
                                  EntityHandle oldChild) {
    parent.get<TreeComponent>().replaceChild(*parent.registry(), newChild.entity(),
                                             oldChild.entity());
  }

  /// Detach a child through the default ECS tree operation.
  /// @param parent Parent containing the child.
  /// @param child Child to detach.
  static void DefaultRemoveChild(EntityHandle parent, EntityHandle child) {
    parent.get<TreeComponent>().removeChild(*parent.registry(), child.entity());
  }

  /// Detach an entity through the default ECS tree operation.
  /// @param entity Entity to remove from its parent.
  static void DefaultRemove(EntityHandle entity) {
    entity.get<TreeComponent>().remove(*entity.registry());
  }
};

}  // namespace donner::components
