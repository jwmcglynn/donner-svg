#include "donner/svg/components/NodeLifetimeCollector.h"

#include <algorithm>
#include <cstdint>
#include <ranges>
#include <utility>
#include <vector>

#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/GeometryPreparationResourceBudget.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/SVGDocumentContext.h"

namespace donner::svg::components {
namespace {

SVGDocumentContext* FindDocumentContext(Registry& registry) {
  return registry.ctx().find<SVGDocumentContext>();
}

/// The node after \p node in document order within the tree of \p root, or \p root after the last.
Entity NextNodeInTree(const Registry& registry, Entity node, Entity root) {
  const auto* tree = &registry.get<donner::components::TreeComponent>(node);
  if (tree->firstChild() != entt::null) {
    return tree->firstChild();
  }
  while (node != root) {
    if (tree->nextSibling() != entt::null) {
      return tree->nextSibling();
    }
    node = tree->parent();
    tree = &registry.get<donner::components::TreeComponent>(node);
  }
  return root;
}

/// The node before \p node in document order within the tree of \p root, or the last node of the
/// tree before \p root.
Entity PreviousNodeInTree(const Registry& registry, Entity node, Entity root) {
  if (node != root) {
    const auto& tree = registry.get<donner::components::TreeComponent>(node);
    if (tree.previousSibling() == entt::null) {
      return tree.parent();
    }
    node = tree.previousSibling();
  }
  for (Entity child = registry.get<donner::components::TreeComponent>(node).lastChild();
       child != entt::null;
       child = registry.get<donner::components::TreeComponent>(child).lastChild()) {
    node = child;
  }
  return node;
}

bool HasPublicHandle(const Registry& registry, Entity node) {
  const auto* lifetime = registry.try_get<NodeLifetimeComponent>(node);
  return lifetime != nullptr && lifetime->externalRefCount() > 0;
}

/// Find a node with a public handle in the tree of \p root, or null if there is none. The search
/// goes in both directions from \p start, a node of the tree.
Entity FindHeldNode(const Registry& registry, Entity root, Entity start) {
  if (HasPublicHandle(registry, start)) {
    return start;
  }
  Entity forward = start;
  Entity backward = start;
  while (true) {
    backward = PreviousNodeInTree(registry, backward, root);
    if (backward == forward) {
      return entt::null;
    }
    if (HasPublicHandle(registry, backward)) {
      return backward;
    }
    forward = NextNodeInTree(registry, forward, root);
    if (forward == backward) {
      return entt::null;
    }
    if (HasPublicHandle(registry, forward)) {
      return forward;
    }
  }
}

std::uint32_t MaxPublicHandlesInSubtree(Registry& registry, Entity root) {
  if (!registry.valid(root)) {
    return 0;
  }

  std::uint32_t maxPublicHandles = 0;
  donner::components::ForAllChildrenRecursive(EntityHandle(registry, root), [&](EntityHandle node) {
    if (const auto* lifetime = node.try_get<NodeLifetimeComponent>()) {
      maxPublicHandles = std::max(maxPublicHandles, lifetime->externalRefCount());
    }
  });
  return maxPublicHandles;
}

/// True if \p root is still a live entity whose lifetime is detached.
bool IsStillDetachedRoot(Registry& registry, Entity root) {
  if (root == entt::null || !registry.valid(root)) {
    return false;
  }

  const auto* lifetime = registry.try_get<NodeLifetimeComponent>(root);
  return lifetime != nullptr && !lifetime->isAttached();
}

/// True if \p detachedRoot is \p documentRoot or one of its ancestors.
bool SubtreeContains(Registry& registry, Entity detachedRoot, Entity documentRoot) {
  for (Entity current = documentRoot; current != entt::null && registry.valid(current);) {
    if (current == detachedRoot) {
      return true;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    current = tree != nullptr ? tree->parent() : Entity(entt::null);
  }
  return false;
}

bool IsCollectibleDetachedRoot(Registry& registry, Entity root) {
  if (!registry.valid(root)) {
    return false;
  }

  const auto* lifetime = registry.try_get<NodeLifetimeComponent>(root);
  return lifetime != nullptr && !lifetime->isAttached() &&
         FindHeldNode(registry, root, root) == entt::null;
}

void ReleaseEntityResourceReservations(Registry& registry, Entity entity) {
  if (auto* budget = registry.ctx().find<ParsedPayloadResourceBudget>()) {
    budget->release(entity);
  }
  if (auto* budget = registry.ctx().find<GeometryPreparationResourceBudget>()) {
    budget->release(entity);
  }
}

/// Destroy \p root and its descendants, children before parents.
void DestroySubtree(Registry& registry, Entity root) {
  std::vector<Entity> nodes = {root};
  for (Entity node = NextNodeInTree(registry, root, root); node != root;
       node = NextNodeInTree(registry, node, root)) {
    nodes.push_back(node);
  }
  for (const Entity entity : nodes | std::views::reverse) {
    if (!registry.valid(entity)) {
      continue;
    }

    if (auto* nodeLifetime = registry.try_get<NodeLifetimeComponent>(entity)) {
      nodeLifetime->markDestroying();
    }
    ReleaseEntityResourceReservations(registry, entity);
    registry.destroy(entity);
  }
}

/// The root of the detached tree that contains \p node.
Entity DetachedRootOf(EntityHandle node) {
  const auto* lifetime = node.try_get<NodeLifetimeComponent>();
  return lifetime != nullptr && lifetime->detachedRoot != entt::null ? lifetime->detachedRoot
                                                                     : node.entity();
}

/// Whether \p start is a node in the detached tree of \p root.
bool IsInDetachedTree(const Registry& registry, Entity start, Entity root) {
  if (start == entt::null || !registry.valid(start)) {
    return false;
  }
  const auto* lifetime = registry.try_get<NodeLifetimeComponent>(start);
  return lifetime != nullptr && !lifetime->isAttached() && lifetime->detachedRoot == root;
}

/// Whether the node that held the tree of \p root at the last check still holds it.
bool IsStillHeld(const Registry& registry, Entity root) {
  const auto* lifetime = registry.try_get<NodeLifetimeComponent>(root);
  if (lifetime == nullptr || lifetime->heldNode == entt::null ||
      !registry.valid(lifetime->heldNode)) {
    return false;
  }
  const auto* held = registry.try_get<NodeLifetimeComponent>(lifetime->heldNode);
  return held != nullptr && !held->isAttached() && held->detachedRoot == root &&
         held->externalRefCount() > 0;
}

/// Free the tree of \p root unless something holds it. The root is in
/// \ref DetachedNodeState::detachedRoots or has a \ref CreatedRootComponent.
void CollectRoot(Registry& registry, SVGDocumentContext& context, Entity root) {
  ++context.detachedNodeState().checkedRoots;
  if (!IsStillDetachedRoot(registry, root) ||
      !registry.all_of<donner::components::TreeComponent>(root) ||
      SubtreeContains(registry, root, context.rootEntity)) {
    return;
  }
  Entity& heldNode = registry.get<NodeLifetimeComponent>(root).heldNode;
  const Entity start = IsInDetachedTree(registry, heldNode, root) ? heldNode : root;
  heldNode = FindHeldNode(registry, root, start);
  DetachedNodeState& detachedNodeState = context.detachedNodeState();
  const bool isQueued = detachedNodeState.detachedRoots.contains(root);
  if (heldNode != entt::null) {
    if (isQueued) {
      detachedNodeState.lastRetainedByPublicHandles.push_back(root);
    }
    return;
  }
  detachedNodeState.lastCollectedRoots.push_back(root);
  detachedNodeState.removeDetachedRoot(root);
  DestroySubtree(registry, root);
}

/// Free the tree of \p root unless something holds it, if it was never inserted.
void CollectCreatedRoot(Registry& registry, SVGDocumentContext& context, Entity root) {
  if (registry.valid(root) && registry.all_of<CreatedRootComponent>(root)) {
    CollectRoot(registry, context, root);
  }
}

/// Free the trees that were never inserted and that nothing holds any more.
void CollectCreatedRoots(Registry& registry, SVGDocumentContext& context) {
  const auto view = registry.view<const CreatedRootComponent>();
  std::vector<Entity> roots;
  for (const Entity root : view) {
    if (!IsStillHeld(registry, root)) {
      roots.push_back(root);
    }
  }
  for (const Entity root : roots) {
    CollectCreatedRoot(registry, context, root);
  }
}

/// Free the trees of \ref DetachedNodeState::putOffRoots that nothing holds any more.
void CollectPutOffRoots(Registry& registry, SVGDocumentContext& context) {
  DetachedNodeState& detachedNodeState = context.detachedNodeState();
  // INVARIANT: Take the roots first. Freeing a tree can release handles, which adds roots.
  const DetachedRootSet roots = std::exchange(detachedNodeState.putOffRoots, DetachedRootSet());
  detachedNodeState.isCollecting = true;
  for (const Entity root : roots.entities()) {
    // INVARIANT: A tree whose root was created as an XML node is in neither set and stays.
    if (registry.valid(root) && (registry.all_of<CreatedRootComponent>(root) ||
                                 detachedNodeState.detachedRoots.contains(root))) {
      CollectRoot(registry, context, root);
    }
  }
  detachedNodeState.isCollecting = false;
}

/// Whether trees that nothing holds any more may be left from a time when none could be freed.
bool HasPutOffCollection(const SVGDocumentContext& context) {
  const DetachedNodeState& detachedNodeState = context.detachedNodeState();
  return detachedNodeState.collectionPutOff || detachedNodeState.putOffRoots.size() > 0 ||
         context.hasCreatedNodeSearchRequest();
}

/// Forget the numbers of the last pass.
void ClearLastPass(DetachedNodeState& detachedNodeState) {
  detachedNodeState.lastCollectedRoots.clear();
  detachedNodeState.lastRetainedByPublicHandles.clear();
  detachedNodeState.lastRetainedBySnapshotOrObserverEpochs.clear();
  detachedNodeState.maxRetainedSnapshotOrObserverEpoch = 0;
}

/// Free the detached tree of \p root unless something holds it, and all trees whose collection was
/// put off. If nothing can be freed now, put the collection off. Every path on which a tree can
/// lose its last handle ends here.
void FreeOrPutOff(Registry& registry, SVGDocumentContext& context, Entity root) {
  context.detachedNodeState().putOffRoots.insert(root);
  NodeLifetimeCollector::CollectPutOff(registry);
}

}  // namespace

void NodeLifetimeCollector::EnqueueDetachedRoot(Registry& registry, Entity detachedRoot) {
  if (detachedRoot == entt::null || !registry.valid(detachedRoot)) {
    return;
  }

  auto* context = FindDocumentContext(registry);
  if (context == nullptr) {
    return;
  }

  context->detachedNodeState().queueDetachedRoot(detachedRoot);
}

bool NodeLifetimeCollector::IsRetained(EntityHandle node) {
  const auto* context = FindDocumentContext(*node.registry());
  const auto* lifetime = node.try_get<NodeLifetimeComponent>();
  return context == nullptr || node.entity() == context->rootEntity ||
         (lifetime != nullptr && lifetime->externalRefCount() > 0);
}

DetachedNodeDiagnostics NodeLifetimeCollector::Diagnostics(Registry& registry) {
  auto* context = FindDocumentContext(registry);
  if (context == nullptr) {
    return DetachedNodeDiagnostics();
  }

  const DetachedNodeState& detachedNodeState = context->detachedNodeState();
  DetachedNodeDiagnostics result;
  result.queuedDetachedRoots = detachedNodeState.detachedRoots.size();
  for (Entity detachedRoot : detachedNodeState.detachedRoots.entities()) {
    const std::uint32_t publicHandles = MaxPublicHandlesInSubtree(registry, detachedRoot);
    if (publicHandles > 0) {
      ++result.retainedByPublicHandles;
      result.maxPublicHandlesOnRetainedRoot =
          std::max(result.maxPublicHandlesOnRetainedRoot, publicHandles);
    }
  }
  result.retainedByPublicHandlesInLastPass = detachedNodeState.lastRetainedByPublicHandles.size();
  result.retainedBySnapshotOrObserverEpochs =
      detachedNodeState.lastRetainedBySnapshotOrObserverEpochs.size();
  result.maxRetainedSnapshotOrObserverEpoch = detachedNodeState.maxRetainedSnapshotOrObserverEpoch;
  result.collectedInLastPass = detachedNodeState.lastCollectedRoots.size();
  result.isCollecting = detachedNodeState.isCollecting;
  result.checkedDetachedRoots = detachedNodeState.checkedRoots;
  return result;
}

void NodeLifetimeCollector::Collect(Registry& registry) {
  auto* context = FindDocumentContext(registry);
  if (context == nullptr) {
    return;
  }

  DetachedNodeState& detachedNodeState = context->detachedNodeState();
  if (detachedNodeState.isCollecting || context->hasActiveDetachedNodeCollectionDeferral()) {
    detachedNodeState.collectionPutOff = true;
    return;
  }

  detachedNodeState.isCollecting = true;
  detachedNodeState.collectionPutOff = false;
  ClearLastPass(detachedNodeState);

  // INVARIANT: Take the roots before anything is freed. That can release handles, which adds roots.
  const DetachedRootSet putOffRoots =
      std::exchange(detachedNodeState.putOffRoots, DetachedRootSet());
  std::vector<Entity> remainingRoots;
  remainingRoots.reserve(detachedNodeState.detachedRoots.size());

  for (Entity root : detachedNodeState.detachedRoots.entities()) {
    ++detachedNodeState.checkedRoots;
    if (!IsStillDetachedRoot(registry, root)) {
      continue;
    }

    // The document always keeps its root element: layout, rendering and hit testing read it
    // unconditionally. A detached subtree that holds it stays alive.
    if (SubtreeContains(registry, root, context->rootEntity)) {
      remainingRoots.push_back(root);
      continue;
    }

    if (!IsCollectibleDetachedRoot(registry, root)) {
      detachedNodeState.lastRetainedByPublicHandles.push_back(root);
      remainingRoots.push_back(root);
      continue;
    }

    detachedNodeState.lastCollectedRoots.push_back(root);
    DestroySubtree(registry, root);
  }

  detachedNodeState.detachedRoots = DetachedRootSet(std::move(remainingRoots));
  // The request is taken before the search, so that one made during the search stays.
  if (context->takeCreatedNodeSearchRequest()) {
    CollectCreatedRoots(registry, *context);
  }
  for (const Entity root : putOffRoots.entities()) {
    CollectCreatedRoot(registry, *context, root);
  }
  detachedNodeState.isCollecting = false;
}

void NodeLifetimeCollector::CollectPutOff(Registry& registry) {
  auto* context = FindDocumentContext(registry);
  if (context == nullptr || !HasPutOffCollection(*context) ||
      context->detachedNodeState().isCollecting ||
      context->hasActiveDetachedNodeCollectionDeferral()) {
    return;
  }
  // INVARIANT: Look at all removed trees only if it is not known which of them changed. Otherwise
  // the time of many removals would be quadratic.
  if (context->detachedNodeState().collectionPutOff || context->hasCreatedNodeSearchRequest()) {
    Collect(registry);
    return;
  }
  ClearLastPass(context->detachedNodeState());
  CollectPutOffRoots(registry, *context);
}

void NodeLifetimeCollector::CollectRemoved(EntityHandle root) {
  Registry& registry = *root.registry();
  auto* context = FindDocumentContext(registry);
  if (context == nullptr) {
    return;
  }
  if (context->hasActiveDetachedNodeCollectionDeferral()) {
    DetachedNodeState& detachedNodeState = context->detachedNodeState();
    detachedNodeState.lastRetainedBySnapshotOrObserverEpochs = {root.entity()};
    detachedNodeState.maxRetainedSnapshotOrObserverEpoch =
        context->activeDetachedNodeCollectionEpoch();
  }
  FreeOrPutOff(registry, *context, root.entity());
}

void NodeLifetimeCollector::CollectReleased(EntityHandle node) {
  Registry& registry = *node.registry();
  auto* context = FindDocumentContext(registry);
  if (context == nullptr) {
    return;
  }

  const Entity root = DetachedRootOf(node);
  if (registry.valid(root) && registry.all_of<CreatedRootComponent>(root) &&
      IsStillHeld(registry, root) && !HasPutOffCollection(*context)) {
    return;
  }
  FreeOrPutOff(registry, *context, root);
}

NodeLifetimeCollector::DetachedNeighbor NodeLifetimeCollector::NeighborInDetachedTree(
    EntityHandle node) {
  const auto* lifetime = node.try_get<NodeLifetimeComponent>();
  if (lifetime == nullptr || lifetime->isAttached()) {
    return DetachedNeighbor();
  }
  const auto& tree = node.get<donner::components::TreeComponent>();
  if (tree.parent() == entt::null) {
    return DetachedNeighbor();
  }
  const Entity root = lifetime->detachedRoot;
  // The next sibling can be the instance of a `use`, which is not a node of the document.
  return DetachedNeighbor{.node = IsInDetachedTree(*node.registry(), tree.nextSibling(), root)
                                      ? tree.nextSibling()
                                      : tree.parent(),
                          .root = root};
}

void NodeLifetimeCollector::CollectLeft(Registry& registry, const DetachedNeighbor& neighbor) {
  const Entity root = neighbor.root;
  if (!IsInDetachedTree(registry, neighbor.node, root) || !registry.valid(root) ||
      IsStillHeld(registry, root)) {
    return;
  }
  auto* context = FindDocumentContext(registry);
  if (context == nullptr) {
    return;
  }
  // A tree whose root was created as an XML node is in neither set and stays.
  if (!registry.all_of<CreatedRootComponent>(root) &&
      !context->detachedNodeState().detachedRoots.contains(root)) {
    return;
  }

  Entity& heldNode = registry.get<NodeLifetimeComponent>(root).heldNode;
  heldNode = FindHeldNode(registry, root, neighbor.node);
  if (heldNode == entt::null) {
    FreeOrPutOff(registry, *context, root);
  }
}

}  // namespace donner::svg::components
