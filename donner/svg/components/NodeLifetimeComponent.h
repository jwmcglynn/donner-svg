#pragma once
/// @file

#include <atomic>
#include <cassert>
#include <cstdint>
#include <limits>
#include <memory>

#include "donner/base/EcsRegistry.h"

namespace donner::svg::components {

/**
 * Counts the public SVG DOM element wrappers of a node, and whether the node is detached. The
 * \ref NodeLifetimeComponent of the node and each wrapper own one reference.
 *
 * Both are in one atomic value, so that the release of the last wrapper and the removal of the node
 * cannot miss each other: the second of the two steps always sees the first.
 *
 * - A new component starts with one reference and the flag set.
 * - A new wrapper or a copy adds a reference.
 * - Insertion into the document clears the flag. Removal sets it, and then the collector reads the
 *   count.
 * - The end of a wrapper drops a reference. If the flag was set and there were two references
 *   before, this was the last wrapper, and the collector reads the count again under write access.
 * - The end of the component drops a reference too. Whoever drops the last one destroys this state.
 *
 * Wrappers are only made from another wrapper, or from the document under read or write access. The
 * collector frees nodes under write access, so it sees every wrapper that was made before, and none
 * can be made from the document while it runs.
 */
struct NodeExternalRefState {
  static constexpr std::uint32_t kDetached = 1;   //!< Set while the node is detached.
  static constexpr std::uint32_t kReference = 2;  //!< Added for each reference.

  /// Add one reference to \p state, which the caller already refers to or reads from the document.
  static void Acquire(NodeExternalRefState* state) noexcept {
    [[maybe_unused]] const std::uint32_t before =
        state->value.fetch_add(kReference, std::memory_order_relaxed);
    assert(before >= kReference && "Reference to a node state that was destroyed");
    assert(before <= std::numeric_limits<std::uint32_t>::max() - kReference &&
           "Too many references to a node");
  }

  /// Drop one reference to \p state, and destroy it with the last one. Returns the value before.
  static std::uint32_t Release(NodeExternalRefState* state) noexcept {
    const std::uint32_t before = state->value.fetch_sub(kReference, std::memory_order_acq_rel);
    assert(before >= kReference && "Reference to a node state was dropped twice");
    if (before < 2 * kReference) {
      std::default_delete<NodeExternalRefState>()(state);
    }
    return before;
  }

  /// Drops the reference of the component.
  struct Releaser {
    /// Drop one reference to \p state.
    void operator()(NodeExternalRefState* state) const noexcept { Release(state); }
  };

  std::atomic<std::uint32_t> value = kReference | kDetached;  //!< References and detached flag.
};

/// The reference of a component to its \ref NodeExternalRefState.
using NodeExternalRefOwner = std::unique_ptr<NodeExternalRefState, NodeExternalRefState::Releaser>;

/**
 * Tracks whether an SVG DOM node is attached to the document tree or currently detached.
 *
 * This is the first step toward collecting removed subtrees without breaking public DOM handles.
 * Attached nodes are reachable from the document root. Detached nodes retain their internal
 * subtree links, but their detached root is recorded so a later collector can reclaim the whole
 * subtree once no public handles or render snapshots retain it.
 *
 * @ingroup ecs_components
 */
struct NodeLifetimeComponent {
  /// Tree reachability state for the node.
  enum class TreeState : uint8_t {
    Attached,    //!< Reachable from the document root.
    Detached,    //!< Not reachable from the document root.
    Destroying,  //!< Being reclaimed by the detached-subtree collector.
  };

  /// Create lifetime state with a fresh public-handle control block.
  NodeLifetimeComponent() = default;

  /**
   * Copy lifetime metadata while starting a fresh public-handle control block.
   *
   * Component copies are used for cloned ECS storage; public wrappers for the source entity must
   * not retain the copied entity.
   *
   * @param other Source lifetime component.
   */
  NodeLifetimeComponent(const NodeLifetimeComponent& other)
      : treeState(other.treeState),
        detachedRoot(other.detachedRoot),
        generation(other.generation) {}

  /**
   * Assign lifetime metadata while starting a fresh public-handle control block.
   *
   * @param other Source lifetime component.
   */
  NodeLifetimeComponent& operator=(const NodeLifetimeComponent& other) {
    if (this != &other) {
      treeState = other.treeState;
      detachedRoot = other.detachedRoot;
      generation = other.generation;
      externalRefs = NodeExternalRefOwner(std::make_unique<NodeExternalRefState>().release());
    }
    return *this;
  }

  /// Moving lifetime components is allowed.
  NodeLifetimeComponent(NodeLifetimeComponent&& other) noexcept = default;

  /// Moving lifetime components is allowed.
  NodeLifetimeComponent& operator=(NodeLifetimeComponent&& other) noexcept = default;

  TreeState treeState = TreeState::Detached;  //!< Current tree reachability.
  Entity detachedRoot = entt::null;           //!< Detached subtree root, or null if attached.
  std::uint32_t generation = 0;               //!< Reserved for future lifetime-aware handles.
  /// For the root of a detached tree: a node of the tree that had a public handle at the last
  /// check, or null. The next check starts there, so that releasing many handles does not walk the
  /// tree each time.
  Entity heldNode = entt::null;
  /// Count of public DOM wrappers.
  NodeExternalRefOwner externalRefs{std::make_unique<NodeExternalRefState>().release()};

  /// Mark this node as attached to the document tree.
  void markAttached() {
    treeState = TreeState::Attached;
    detachedRoot = entt::null;
    externalRefs->value.fetch_and(~NodeExternalRefState::kDetached);
  }

  /**
   * Mark this node as part of a detached subtree.
   *
   * @param root Root entity of the detached subtree.
   */
  void markDetached(Entity root) {
    treeState = TreeState::Detached;
    detachedRoot = root;
    externalRefs->value.fetch_or(NodeExternalRefState::kDetached);
  }

  /// Mark this node as being reclaimed by the detached-subtree collector.
  void markDestroying() {
    treeState = TreeState::Destroying;
    externalRefs->value.fetch_or(NodeExternalRefState::kDetached);
  }

  /// Returns true if this node is currently attached to the document tree.
  bool isAttached() const { return treeState == TreeState::Attached; }

  /// Number of public DOM wrappers currently retaining this node.
  std::uint32_t externalRefCount() const {
    return externalRefs->value.load(std::memory_order_acquire) / NodeExternalRefState::kReference -
           1;
  }
};

/**
 * Marks an element that was created through the SVG API and has never had a parent, so it is the
 * root of a tree that was never inserted into the document. Such a tree is freed when the last
 * public handle to a node in it goes away. A tree whose root was created as an \ref
 * donner::xml::XMLNode has no mark and stays until the document is destroyed.
 */
struct CreatedRootComponent {};

/**
 * Returns true when an entity is currently part of the live document tree.
 *
 * Entities without a \ref NodeLifetimeComponent are treated as attached so legacy raw-ECS tests
 * and transitional call sites keep their previous behavior until every SVG entity is lifetime
 * annotated.
 *
 * @param registry Registry that owns \p entity.
 * @param entity Entity to inspect.
 */
inline bool IsEntityAttachedToDocument(const Registry& registry, Entity entity) {
  if (entity == entt::null || !registry.valid(entity)) {
    return false;
  }

  const auto* lifetime = registry.try_get<NodeLifetimeComponent>(entity);
  return lifetime == nullptr || lifetime->isAttached();
}

}  // namespace donner::svg::components
