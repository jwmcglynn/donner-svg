#include "donner/svg/components/ReferenceInvalidation.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/ReferenceQueries.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/filter/FilterEffect.h"
#include "donner/svg/components/filter/FilterSupport.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/paint/ClipPathComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/MarkerComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/shadow/ComputedShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/components/text/TextInvalidation.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/components/text/TextRootComponent.h"
#include "donner/svg/graph/Reference.h"

namespace donner::svg::components {
namespace {

/// The flags that mark an element as redrawn for content it draws through a reference.
constexpr uint16_t kReferencedContentFlags =
    DirtyFlagsComponent::ReferencedContent | DirtyFlagsComponent::RenderInstance;

/**
 * Whether \p flags may change a path's geometry or its own transform: a shape, layout or transform
 * write, or any restyle other than a compositing one. A restyle of an ancestor also counts: it can
 * change the font size that `em` geometry resolves against, or make a selector rule set the path's
 * own `transform` or `d`.
 */
bool PathGeometryMayHaveChanged(uint16_t flags) {
  constexpr uint16_t kGeometryWrites =
      DirtyFlagsComponent::Shape | DirtyFlagsComponent::Layout | DirtyFlagsComponent::Transform;
  return (flags & kGeometryWrites) != 0 || ((flags & DirtyFlagsComponent::Style) != 0 &&
                                            (flags & DirtyFlagsComponent::Compositing) == 0);
}

/// Whether a text path's referenced \p path requires re-laying out the text.
bool ReferencedPathInvalidatesTextPath(Registry& registry, Entity path,
                                       bool fullStylesheetRebuild) {
  if (path == entt::null) {
    return false;
  }
  if (fullStylesheetRebuild) {
    return true;
  }
  const auto* dirty = registry.try_get<DirtyFlagsComponent>(path);
  return dirty != nullptr && PathGeometryMayHaveChanged(dirty->flags);
}

/// A text path follows its path's geometry and the path's own transform. Its ancestors'
/// transforms do not apply. It also follows its `href` to whichever element that names now: an
/// `id` that is set, moved or removed can retarget it to another element or to none.
void InvalidateTextPathLayouts(Registry& registry, bool fullStylesheetRebuild) {
  for (const auto& [entity, textPath] : registry.view<const TextPathComponent>().each()) {
    if (textPath.inlinePath.has_value() && !textPath.inlinePath->empty()) {
      continue;
    }
    const Entity path =
        textPath.href.empty() ? Entity(entt::null) : ResolveFragment(registry, textPath.href);
    // INVARIANT: Store the new target now. The next layout records nothing for a text path whose
    // glyphs it does not place, and that text would be laid out again on every update.
    if (auto* laidOut = registry.try_get<TextPathLaidOutTargetComponent>(entity);
        laidOut != nullptr && laidOut->target != path) {
      laidOut->target = path;
      (void)InvalidateTextLayout(EntityHandle(registry, entity));
      continue;
    }
    if (ReferencedPathInvalidatesTextPath(registry, path, fullStylesheetRebuild)) {
      (void)InvalidateTextLayout(EntityHandle(registry, entity));
    }
  }
}

/// Whether \p flags may change what an element adds to the bounds of the elements around it. Only
/// a restyle that changes nothing but compositing cannot.
bool OwnBoundsMayHaveChanged(uint16_t flags) {
  constexpr uint16_t kBoundsWrites = DirtyFlagsComponent::Paint | DirtyFlagsComponent::ShadowTree |
                                     DirtyFlagsComponent::TextGeometry |
                                     DirtyFlagsComponent::NarrowedStyle;
  return (flags & kBoundsWrites) != 0 || PathGeometryMayHaveChanged(flags);
}

/// Add to \p found the ancestors of \p entity whose transform depends on the bounds of their
/// content. \p visited has the ancestors of earlier calls, which are not added again.
void CollectBoxDependentAncestors(const Registry& registry, Entity entity,
                                  std::unordered_set<Entity>& visited, std::vector<Entity>& found) {
  for (Entity ancestor = ParentOf(registry, entity);
       ancestor != entt::null && visited.insert(ancestor).second;
       ancestor = ParentOf(registry, ancestor)) {
    if (registry.all_of<BoxDependentTransformTag>(ancestor)) {
      found.push_back(ancestor);
    }
  }
}

/// Mark the elements whose transform follows the bounds of their content, if an element in them or
/// the source of a `<use>` copy in them changed, and drop the cached transforms below them.
void InvalidateBoxDependentTransforms(Registry& registry) {
  if (registry.view<const BoxDependentTransformTag>().empty()) {
    return;
  }
  std::unordered_set<Entity> changed;
  for (const auto& [entity, dirty] : registry.view<const DirtyFlagsComponent>().each()) {
    if (OwnBoundsMayHaveChanged(dirty.flags)) {
      changed.insert(entity);
    }
  }
  std::unordered_set<Entity> visited;
  std::vector<Entity> moved;
  for (const Entity entity : changed) {
    CollectBoxDependentAncestors(registry, entity, visited, moved);
  }
  for (const auto& [entity, shadow] : registry.view<const ShadowEntityComponent>().each()) {
    if (changed.contains(shadow.lightEntity)) {
      CollectBoxDependentAncestors(registry, entity, visited, moved);
    }
  }
  for (const Entity entity : moved) {
    LayoutSystem().invalidateAbsoluteTransforms(EntityHandle(registry, entity));
    // INVARIANT: Mark the content as changed too. The compositor draws an element that only moved
    // from its old pixels, which do not show the change inside it.
    registry.get_or_emplace<DirtyFlagsComponent>(entity).mark(DirtyFlagsComponent::Transform |
                                                              DirtyFlagsComponent::WorldTransform |
                                                              kReferencedContentFlags);
  }
}

/// Whether \p flags only carry a transform inherited from a moved ancestor. A `<use>` copy of the
/// element is placed by the `<use>`, not by the element's ancestors, so it does not move.
bool OnlyAncestorTransform(uint16_t flags) {
  constexpr uint16_t kInheritedTransform =
      DirtyFlagsComponent::WorldTransform | DirtyFlagsComponent::RenderInstance;
  return (flags & DirtyFlagsComponent::WorldTransform) != 0 && (flags & ~kInheritedTransform) == 0;
}

/// Whether a `<use>` lies inside a `<clipPath>`, `<mask>`, `<pattern>`, or `<marker>`, so
/// referenced content may draw a copy.
bool ReferencedContentHoldsUse(Registry& registry) {
  bool found = false;
  const auto searchContent = [&](Entity resource) {
    donner::components::ForAllChildrenRecursivePruned(
        EntityHandle(registry, resource), [&](EntityHandle descendant) {
          found = found || IsElementType(registry, descendant.entity(), ElementType::Use);
          return !found;
        });
  };
  for (const Entity clipPath : registry.view<const ClipPathComponent>()) {
    searchContent(clipPath);
    if (found) {
      return true;
    }
  }
  for (const Entity mask : registry.view<const MaskComponent>()) {
    searchContent(mask);
    if (found) {
      return true;
    }
  }
  for (const Entity pattern : registry.view<const PatternComponent>()) {
    searchContent(pattern);
    if (found) {
      return true;
    }
  }
  for (const Entity marker : registry.view<const MarkerComponent>()) {
    searchContent(marker);
    if (found) {
      return true;
    }
  }
  return false;
}

/**
 * The `<use>` copies a clip path, mask, pattern, or marker can draw: for each element, the `<use>`
 * elements that copy it, or nothing when no `<use>` lies inside a `<clipPath>`, `<mask>`,
 * `<pattern>`, or `<marker>`. Kept in the registry context and reused until the document is rebuilt
 * as a whole. Every edit that can change it (a tree mutation, an `id` change, an in-document `href`
 * retarget) takes that rebuild.
 */
struct UseCopyRelation {
  /// \ref RenderTreeState::Counters::fullRebuilds when built. Not a sufficient key alone: a scoped
  /// restore of the render-tree state (such as the font preflight) rolls the counter back.
  uint64_t fullRebuilds = 0;
  std::unordered_map<Entity, std::vector<Entity>> copies;  //!< Target to its `<use>` copies.
};

/// Build \ref UseCopyRelation::copies for the current document.
std::unordered_map<Entity, std::vector<Entity>> UseCopies(Registry& registry) {
  std::unordered_map<Entity, std::vector<Entity>> copies;
  if (!ReferencedContentHoldsUse(registry)) {
    return copies;
  }
  for (const auto& [entity, shadowTree] : registry.view<const ShadowTreeComponent>().each()) {
    if (!IsElementType(registry, entity, ElementType::Use)) {
      continue;
    }
    const std::optional<RcString> href = shadowTree.mainHref();
    const Entity target = href.has_value() ? ResolveFragment(registry, *href) : entt::null;
    if (target != entt::null) {
      copies[target].push_back(entity);
    }
  }
  return copies;
}

/**
 * The \ref UseCopyRelation for this frame. It is rebuilt when the document was rebuilt as a whole
 * since it was cached, or when this frame's edits can change it: a pending whole-document rebuild
 * or restyle, or a `<use>` whose shadow tree is dirty. Those frames recompute the whole document
 * anyway, so the frames that reuse it are the ones that keep the retained update.
 */
const std::unordered_map<Entity, std::vector<Entity>>& CurrentUseCopies(Registry& registry,
                                                                        bool structureChanged) {
  auto* state = registry.ctx().find<RenderTreeState>();
  const uint64_t fullRebuilds = state != nullptr ? state->counters.fullRebuilds : 0;
  auto* cached = registry.ctx().find<UseCopyRelation>();
  // INVARIANT: Check for pending rebuilds too, because a scoped restore of the render-tree state
  // can set `fullRebuilds` back to the value of this cache.
  if (cached != nullptr && state != nullptr && !structureChanged && !state->needsFullRebuild &&
      !state->needsFullStyleRecompute && cached->fullRebuilds == fullRebuilds) {
    return cached->copies;
  }
  if (state != nullptr) {
    ++state->counters.useCopyRelationBuilds;
  }
  return registry.ctx().insert_or_assign(UseCopyRelation{fullRebuilds, UseCopies(registry)}).copies;
}

struct ClipAndMaskUsersResult {
  std::unordered_map<Entity, std::vector<Entity>> users;
  bool budgetExceeded = false;
};

bool ResolveUniqueTargetRef(Registry& registry, const Reference& reference,
                            std::unordered_set<RcString>& seenHrefs, std::size_t limit,
                            std::size_t& work, std::size_t& resolutions,
                            std::vector<Entity>& outTargets) {
  if (!seenHrefs.insert(reference.href).second) {
    return true;
  }
  if (work >= limit) {
    return false;
  }
  ++work;
  ++resolutions;
  if (const std::optional<ResolvedReference> resolved = reference.resolve(registry)) {
    const Entity target = resolved->handle.entity();
    if (std::find(outTargets.begin(), outTargets.end(), target) == outTargets.end()) {
      outTargets.push_back(target);
    }
  }
  return true;
}

bool ResolveUniqueClipAndMaskTargets(Registry& registry, const PropertyRegistry& properties,
                                     std::size_t limit, std::size_t& work, std::size_t& resolutions,
                                     std::vector<Entity>& outTargets) {
  std::unordered_set<RcString> seenHrefs;
  if (const ClipPath* clip = properties.clipPath.getStoredValue()) {
    if (const auto* reference = std::get_if<Reference>(&clip->value)) {
      if (!ResolveUniqueTargetRef(registry, *reference, seenHrefs, limit, work, resolutions,
                                  outTargets)) {
        return false;
      }
    }
  }
  if (const auto* maskImages = properties.maskImage.getStoredValue()) {
    for (const MaskImageSource& source : *maskImages) {
      if (const auto* reference = std::get_if<Reference>(&source.value)) {
        if (!ResolveUniqueTargetRef(registry, *reference, seenHrefs, limit, work, resolutions,
                                    outTargets)) {
          return false;
        }
      }
    }
  }
  return true;
}

void RecordClipAndMaskBudgetStats(ReferenceInvalidationBudget* budget, std::size_t resolutions,
                                  std::size_t hostRecords, bool fallbackTriggered) {
  if (budget != nullptr) {
    budget->lastResolutions = resolutions;
    budget->lastHostRecords = hostRecords;
    budget->lastFallbackTriggered = fallbackTriggered;
  }
}

/// For each `<clipPath>` and `<mask>`, the elements whose `clip-path` or `mask` property uses it.
/// Deduplicates repeated references per computed style and enforces an aggregate work budget so a
/// shared multi-layer `mask-image` rule cannot stall invalidation; on exhaustion returns
/// `budgetExceeded = true` so the caller performs a fail-safe broad invalidation.
ClipAndMaskUsersResult ClipAndMaskUsers(Registry& registry) {
  auto* budget = registry.ctx().find<ReferenceInvalidationBudget>();
  const std::size_t limit = budget != nullptr
                                ? budget->maximumClipAndMaskWork
                                : ReferenceInvalidationBudget::kDefaultMaximumClipAndMaskWork;
  std::size_t work = 0;
  std::size_t resolutions = 0;
  std::size_t hostRecords = 0;

  ClipAndMaskUsersResult result;
  std::unordered_map<const PropertyRegistry*, std::vector<Entity>> styleTargetCache;
  for (const auto& [entity, style] : registry.view<const ComputedStyleComponent>().each()) {
    const PropertyRegistry* props = style.properties();
    if (props == nullptr ||
        (props->clipPath.getStoredValue() == nullptr && !props->hasMaskLayers())) {
      continue;
    }
    auto [it, inserted] = styleTargetCache.try_emplace(props);
    if (inserted &&
        !ResolveUniqueClipAndMaskTargets(registry, *props, limit, work, resolutions, it->second)) {
      result.users.clear();
      result.budgetExceeded = true;
      RecordClipAndMaskBudgetStats(budget, resolutions, hostRecords, true);
      return result;
    }
    for (const Entity target : it->second) {
      if (work >= limit) {
        result.users.clear();
        result.budgetExceeded = true;
        RecordClipAndMaskBudgetStats(budget, resolutions, hostRecords, true);
        return result;
      }
      ++work;
      ++hostRecords;
      result.users[target].push_back(entity);
    }
  }
  RecordClipAndMaskBudgetStats(budget, resolutions, hostRecords, false);
  return result;
}

/**
 * The elements whose drawing changed this frame, closed over the references that draw one element
 * as part of another: an element's ancestors draw it, a `<use>` draws a copy of its target, and an
 * element clipped or masked by a `<clipPath>` or `<mask>` draws its content. Each drawn element
 * clipped or masked by a changed clip path or mask is marked \ref
 * DirtyFlagsComponent::ReferencedContent.
 *
 * Every element enters the closure once, so building it is linear in the elements it reaches and
 * the references that reach them, and reference cycles terminate.
 */
class ChangedContent {
public:
  /**
   * Seed the closure with every element a DOM edit left dirty.
   *
   * @param registry Document registry.
   * @param hasClipOrMask Whether the document has a `<clipPath>` or `<mask>`.
   * @param tracksAncestorMoves Whether to remember the elements moved only by an ancestor, for
   *   \ref drawnWithAncestorsChanged.
   */
  ChangedContent(Registry& registry, bool hasClipOrMask, bool tracksUseCopies,
                 bool tracksAncestorMoves)
      : registry_(registry), hasClipOrMask_(hasClipOrMask), tracksUseCopies_(tracksUseCopies) {
    for (const auto& [entity, dirty] : registry.view<const DirtyFlagsComponent>().each()) {
      structureChanged_ = structureChanged_ || dirty.test(DirtyFlagsComponent::ShadowTree);
    }
    for (const auto& [entity, dirty] : registry.view<const DirtyFlagsComponent>().each()) {
      if (!OnlyAncestorTransform(dirty.flags)) {
        pending_.push_back(entity);
      } else if (tracksAncestorMoves) {
        movedByAncestor_.insert(entity);
      }
    }
    drain();
  }

  /// Whether \p entity or any of its descendants changed in the current closure.
  bool contains(Entity entity) const { return changed_.contains(entity); }

  /// Whether a reference that draws \p entity with its ancestors' transforms sees a change: the
  /// element, an element inside it, or one of its ancestors changed.
  bool drawnWithAncestorsChanged(Entity entity) const {
    return changed_.contains(entity) || movedByAncestor_.contains(entity);
  }

  /// Mark \p host redrawn for content it draws through a reference, and close over it.
  void markHost(Entity host) {
    registry_.get_or_emplace<DirtyFlagsComponent>(host).mark(kReferencedContentFlags);
    pending_.push_back(host);
    if (const auto* shadow = registry_.try_get<ShadowEntityComponent>(host)) {
      if (registry_.valid(shadow->lightEntity)) {
        // INVARIANT: An offscreen shadow root is not attached to its resource in the light tree.
        // Add the light entity too, or enclosing patterns, masks and clip paths are missed.
        pending_.push_back(shadow->lightEntity);
      }
      markShadowHostOwner(host);
    }
    drain();
  }

private:
  /// Walks out of nested shadow trees (both attached `<use>` trees and detached offscreen trees
  /// such as `<marker>`, `<pattern>`, or `<mask>`) to mark the owning host instance.
  void markShadowHostOwner(Entity current) {
    while (current != entt::null && registry_.all_of<ShadowEntityComponent>(current)) {
      const Entity parent = ParentOf(registry_, current);
      if (parent != entt::null) {
        current = parent;
        continue;
      }
      const auto* root = registry_.try_get<ShadowTreeRootComponent>(current);
      if (root == nullptr || !registry_.valid(root->sourceEntity)) {
        return;
      }
      current = root->sourceEntity;
    }
    if (current != entt::null && registry_.all_of<RenderingInstanceComponent>(current)) {
      registry_.get_or_emplace<DirtyFlagsComponent>(current).mark(kReferencedContentFlags);
      pending_.push_back(current);
    }
  }
  /// Add each pending element with its ancestors, then everything that draws them.
  void drain() {
    while (!pending_.empty()) {
      Entity entity = pending_.back();
      pending_.pop_back();
      for (; entity != entt::null && changed_.insert(entity).second;
           entity = ParentOf(registry_, entity)) {
        addReferrers(entity);
      }
    }
  }

  /// Queue the `<use>` copies of \p entity and, for a clip path or mask, the elements that use it.
  void addReferrers(Entity entity) {
    if (tracksUseCopies_ && registry_.all_of<IdComponent>(entity)) {
      if (useCopies_ == nullptr) {
        useCopies_ = &CurrentUseCopies(registry_, structureChanged_);
      }
      appendAll(*useCopies_, entity, /*markHosts=*/false);
    }
    if (hasClipOrMask_ && (IsElementType(registry_, entity, ElementType::ClipPath) ||
                           IsElementType(registry_, entity, ElementType::Mask))) {
      if (!clipAndMaskUsers_.has_value()) {
        clipAndMaskUsers_ = ClipAndMaskUsers(registry_);
      }
      if (clipAndMaskUsers_->budgetExceeded) {
        markAllClipAndMaskHosts();
      } else {
        appendAll(clipAndMaskUsers_->users, entity, /*markHosts=*/true);
      }
    }
  }

  /// Fail-safe fallback when clip/mask reverse-index construction exceeds its work budget: mark
  /// every drawn clipped or masked element dirty and request a full render-tree rebuild so no
  /// invalidation is missed.
  void markAllClipAndMaskHosts() {
    if (broadClipAndMaskFallbackDone_) {
      return;
    }
    broadClipAndMaskFallbackDone_ = true;
    for (const auto& [entity, instance, style] :
         registry_.view<const RenderingInstanceComponent, const ComputedStyleComponent>().each()) {
      (void)instance;
      const PropertyRegistry* props = style.properties();
      if (props != nullptr &&
          (props->clipPath.getStoredValue() != nullptr || props->hasMaskLayers())) {
        registry_.get_or_emplace<DirtyFlagsComponent>(entity).mark(kReferencedContentFlags);
      }
    }
    if (auto* state = registry_.ctx().find<RenderTreeState>()) {
      state->needsFullRebuild = true;
    }
  }

  /// Queue the elements \p referrers lists for \p entity; when \p markHosts is set, the drawn ones
  /// among them are marked.
  void appendAll(const std::unordered_map<Entity, std::vector<Entity>>& referrers, Entity entity,
                 bool markHosts) {
    const auto it = referrers.find(entity);
    if (it == referrers.end()) {
      return;
    }
    for (const Entity referrer : it->second) {
      // INVARIANT: Also mark a host that already has a change, such as an ancestor of the changed
      // element. Redrawing only its own content keeps the old clip or mask.
      if (markHosts && registry_.all_of<RenderingInstanceComponent>(referrer)) {
        registry_.get_or_emplace<DirtyFlagsComponent>(referrer).mark(kReferencedContentFlags);
      }
      if (!changed_.contains(referrer)) {
        pending_.push_back(referrer);
      }
    }
  }

  Registry& registry_;
  /// Whether the document has a `<clipPath>` or `<mask>`.
  const bool hasClipOrMask_;
  /// Whether the document has a `<clipPath>`, `<mask>`, `<pattern>`, or `<marker>` that may
  /// contain a `<use>` copy.
  const bool tracksUseCopies_;
  /// Whether an edit this frame retargets a `<use>`, so a cached \ref UseCopyRelation is stale.
  bool structureChanged_ = false;
  /// Elements whose drawing changed, with their ancestors.
  std::unordered_set<Entity> changed_;
  /// Elements dirty only for a transform inherited from a moved ancestor.
  std::unordered_set<Entity> movedByAncestor_;
  /// Elements waiting to enter \ref changed_.
  std::vector<Entity> pending_;
  /// The `<use>` copies, looked up on first use.
  const std::unordered_map<Entity, std::vector<Entity>>* useCopies_ = nullptr;
  /// Built on first use.
  std::optional<ClipAndMaskUsersResult> clipAndMaskUsers_;
  /// Ensures the fail-safe broad fallback runs at most once per invalidation pass.
  bool broadClipAndMaskFallbackDone_ = false;
};

/// The entities marked with \ref DirtyFlagsComponent::ContentFrame.
std::unordered_set<Entity> ContentFrameMarked(Registry& registry) {
  std::unordered_set<Entity> marked;
  for (const auto& [entity, dirty] : registry.view<const DirtyFlagsComponent>().each()) {
    if (dirty.test(DirtyFlagsComponent::ContentFrame)) {
      marked.insert(entity);
    }
  }
  return marked;
}

/// Mark each copy in \p branch of an element in \p marked, adding it to \p marked.
/// @return Whether any copy was newly marked.
bool MarkCopies(Registry& registry, const ComputedShadowTreeComponent::BranchStorage& branch,
                std::unordered_set<Entity>& marked) {
  bool added = false;
  for (const Entity copy : branch.shadowEntities) {
    const auto* shadow = registry.try_get<ShadowEntityComponent>(copy);
    if (shadow != nullptr && marked.contains(shadow->lightEntity) && marked.insert(copy).second) {
      registry.get_or_emplace<DirtyFlagsComponent>(copy).mark(DirtyFlagsComponent::ContentFrame);
      added = true;
    }
  }
  return added;
}

/// Whether \p branch copies an element in \p marked.
bool CopiesAnyOf(const Registry& registry, const ComputedShadowTreeComponent::BranchStorage& branch,
                 const std::unordered_set<Entity>& marked) {
  return std::any_of(branch.shadowEntities.begin(), branch.shadowEntities.end(), [&](Entity copy) {
    const auto* shadow = registry.try_get<ShadowEntityComponent>(copy);
    return shadow != nullptr && marked.contains(shadow->lightEntity);
  });
}

/**
 * Carry \ref DirtyFlagsComponent::ContentFrame from each marked element to the instances that
 * draw it in the document's own paint order: the copies a `<use>` instantiates, through any chain
 * of `<use>` elements. An element that draws a marked element through an offscreen copy (the
 * content of its mask, clip path, pattern or marker) is marked as redrawing referenced content
 * instead. `feImage` hosts are marked by the reference closure.
 *
 * @param registry Document registry.
 * @param marked The marked elements; copies that get marked are added.
 */
void SpreadContentFrameMarks(Registry& registry, std::unordered_set<Entity>& marked) {
  const auto trees = registry.view<const ComputedShadowTreeComponent>();
  for (bool added = true; added;) {
    added = false;
    for (const auto& [host, tree] : trees.each()) {
      if (tree.mainBranch.has_value()) {
        added = MarkCopies(registry, *tree.mainBranch, marked) || added;
      }
    }
  }
  std::vector<Entity> hosts;
  for (const auto& [host, tree] : trees.each()) {
    if (std::any_of(tree.branches.begin(), tree.branches.end(),
                    [&](const auto& branch) { return CopiesAnyOf(registry, branch, marked); })) {
      hosts.push_back(host);
    }
  }
  for (const Entity host : hosts) {
    registry.get_or_emplace<DirtyFlagsComponent>(host).mark(kReferencedContentFlags);
  }
}

/**
 * Drop \ref DirtyFlagsComponent::ContentFrame from entities that have no render instance, such
 * as an element inside `<defs>`. Nothing draws them in paint order, so a compositor could place
 * them in no segment or layer and would redraw the whole canvas. The instances and hosts that do
 * draw them carry the change.
 *
 * @param registry Document registry.
 */
void DropUndrawnContentFrameMarks(Registry& registry) {
  std::vector<Entity> clean;
  for (const auto& [entity, dirty] : registry.view<DirtyFlagsComponent>().each()) {
    if (dirty.test(DirtyFlagsComponent::ContentFrame) &&
        !registry.all_of<RenderingInstanceComponent>(entity)) {
      dirty.clear(DirtyFlagsComponent::ContentFrame);
      if (dirty.flags == DirtyFlagsComponent::None) {
        clean.push_back(entity);
      }
    }
  }
  registry.remove<DirtyFlagsComponent>(clean.begin(), clean.end());
}

/// For each `<pattern>`, `<linearGradient>`, and `<radialGradient>`, the paint servers that
/// inherit from it through `href`.
std::unordered_map<Entity, std::vector<Entity>> PaintServerInheritors(Registry& registry) {
  std::unordered_map<Entity, std::vector<Entity>> inheritors;
  const auto recordHref = [&](Entity entity, const std::optional<Reference>& href) {
    if (!href.has_value()) {
      return;
    }
    if (const std::optional<ResolvedReference> resolved = href->resolve(registry)) {
      inheritors[resolved->handle.entity()].push_back(entity);
    }
  };
  for (const auto& [entity, pattern] : registry.view<const PatternComponent>().each()) {
    recordHref(entity, pattern.href);
  }
  for (const auto& [entity, gradient] : registry.view<const GradientComponent>().each()) {
    recordHref(entity, gradient.href);
  }
  return inheritors;
}

/// Paint servers in \p registry whose own attributes or content changed in \p changes and have not
/// yet been visited in \p visited.
std::vector<Entity> ChangedPaintServers(Registry& registry, const ChangedContent& changes,
                                        std::unordered_set<Entity>& visited) {
  std::vector<Entity> reached;
  const auto collect = [&](Entity entity) {
    if (changes.contains(entity) && visited.insert(entity).second) {
      reached.push_back(entity);
    }
  };
  for (const Entity entity : registry.view<const PatternComponent>()) {
    collect(entity);
  }
  for (const Entity entity : registry.view<const GradientComponent>()) {
    collect(entity);
  }
  return reached;
}

/// Whether \p matches accepts the fill or stroke of the `::first-line` or `::first-letter` style of
/// a text element in the document. These paints are not in the \ref ComputedStyleComponent of any
/// element.
template <typename Matches>
bool AnyPseudoElementPaint(const ComputedTextPseudoStylesComponent& styles,
                           const Matches& matches) {
  const auto layerMatches = [&](const std::shared_ptr<const PropertyRegistry>& layer) {
    return layer && (matches(layer->fill.get()) || matches(layer->stroke.get()));
  };
  return layerMatches(styles.firstLine) || layerMatches(styles.firstLetter);
}

/// Whether a `::first-line` or `::first-letter` rule sets the fill or stroke with `var()`. Each
/// `<use>` copy of the text can then have another paint, which is not stored.
bool HasVariablePseudoElementPaint(const ComputedTextPseudoStylesComponent& styles) {
  const auto isPending = [](const std::shared_ptr<const PropertyRegistry>& layer) {
    return layer && (layer->fill.state == PropertyState::PendingSubstitution ||
                     layer->stroke.state == PropertyState::PendingSubstitution);
  };
  return isPending(styles.firstLineRaw) || isPending(styles.firstLetterRaw);
}

bool ResolvedPaintUsesAny(const ResolvedPaintServer& paint,
                          const std::unordered_set<Entity>& paintServers) {
  const auto* reference = std::get_if<PaintResolvedReference>(&paint);
  return reference != nullptr && paintServers.contains(reference->reference.handle.entity());
}

bool PaintServerPropertyUsesAny(Registry& registry, const std::optional<PaintServer>& paint,
                                const std::unordered_set<Entity>& paintServers) {
  if (!paint.has_value() || !paint->is<PaintServer::ElementReference>()) {
    return false;
  }
  const auto resolved = paint->get<PaintServer::ElementReference>().reference.resolve(registry);
  return resolved.has_value() && paintServers.contains(resolved->handle.entity());
}

bool TextSpansUseAnyPaintServer(Registry& registry, Entity root,
                                const std::unordered_set<Entity>& paintServers) {
  bool found = false;
  donner::components::ForAllChildrenRecursivePruned(
      EntityHandle(registry, root), [&](EntityHandle descendant) {
        if (descendant.entity() == root) {
          return true;
        }
        const auto* style = descendant.try_get<ComputedStyleComponent>();
        if (style != nullptr && style->properties()) {
          if (PaintServerPropertyUsesAny(registry, style->properties()->fill.get(), paintServers) ||
              PaintServerPropertyUsesAny(registry, style->properties()->stroke.get(),
                                         paintServers)) {
            found = true;
            return false;
          }
        }
        return true;
      });
  return found;
}

/// Whether the `::first-line` or `::first-letter` style of \p textRoot, a text element or a `<use>`
/// copy of one, may paint with one of \p paintServers.
bool PseudoElementsMayUseAnyPaintServer(Registry& registry, Entity textRoot,
                                        const std::unordered_set<Entity>& paintServers) {
  const auto* shadow = registry.try_get<ShadowEntityComponent>(textRoot);
  const auto* styles = registry.try_get<ComputedTextPseudoStylesComponent>(
      shadow != nullptr ? shadow->lightEntity : textRoot);
  if (styles == nullptr) {
    return false;
  }
  return (shadow != nullptr && HasVariablePseudoElementPaint(*styles)) ||
         AnyPseudoElementPaint(*styles, [&](const std::optional<PaintServer>& paint) {
           return PaintServerPropertyUsesAny(registry, paint, paintServers);
         });
}

/// Whether \p entity draws text of which a span or a pseudo-element may paint with one of
/// \p paintServers.
bool TextInstanceUsesAnyPaintServer(Registry& registry, Entity entity,
                                    const RenderingInstanceComponent& instance,
                                    const std::unordered_set<Entity>& paintServers) {
  const Entity dataEntity = instance.dataHandle(registry).entity();
  if (instance.textSpanRoot == entt::null && !registry.all_of<TextRootComponent>(entity) &&
      !registry.all_of<ComputedTextComponent>(dataEntity)) {
    return false;
  }
  const Entity walkRoot = registry.all_of<ShadowEntityComponent>(entity) ? entity : dataEntity;
  const Entity textRoot = instance.textSpanRoot != entt::null ? instance.textSpanRoot : walkRoot;
  return TextSpansUseAnyPaintServer(registry, walkRoot, paintServers) ||
         PseudoElementsMayUseAnyPaintServer(registry, textRoot, paintServers);
}

bool InstanceUsesAnyPaintServer(Registry& registry, Entity entity,
                                const RenderingInstanceComponent& instance,
                                const std::unordered_set<Entity>& paintServers) {
  if (ResolvedPaintUsesAny(instance.resolvedFill, paintServers) ||
      ResolvedPaintUsesAny(instance.resolvedStroke, paintServers) ||
      ResolvedPaintUsesAny(instance.spanContextFill, paintServers) ||
      ResolvedPaintUsesAny(instance.spanContextStroke, paintServers)) {
    return true;
  }
  for (const SpanPatternPaint& span : instance.spanPatternPaints) {
    if (paintServers.contains(span.reference.reference.handle.entity())) {
      return true;
    }
  }
  return TextInstanceUsesAnyPaintServer(registry, entity, instance, paintServers);
}

std::vector<Entity> PaintServerHosts(Registry& registry,
                                     const std::unordered_set<Entity>& paintServers) {
  std::vector<Entity> hosts;
  for (const auto& [entity, instance] : registry.view<const RenderingInstanceComponent>().each()) {
    if (InstanceUsesAnyPaintServer(registry, entity, instance, paintServers)) {
      hosts.push_back(entity);
    }
  }
  return hosts;
}

/**
 * An element painting with a `<pattern>`, `<linearGradient>`, or `<radialGradient>` whose content,
 * stops, or `href` base changed redraws its referenced paint. A redrawn host can itself sit inside
 * another paint server, clip path, mask, or `feImage`, so this repeats until no new paint server is
 * reached.
 */
bool InvalidatePaintServerHosts(
    Registry& registry, ChangedContent& changes,
    std::optional<std::unordered_map<Entity, std::vector<Entity>>>& inheritors,
    std::unordered_set<Entity>& visited) {
  bool progressed = false;
  for (std::vector<Entity> reached = ChangedPaintServers(registry, changes, visited);
       !reached.empty(); reached = ChangedPaintServers(registry, changes, visited)) {
    progressed = true;
    if (!inheritors.has_value()) {
      inheritors = PaintServerInheritors(registry);
    }
    AddInheritingResources(*inheritors, visited, reached);
    const std::unordered_set<Entity> paintServers(reached.begin(), reached.end());
    for (const Entity host : PaintServerHosts(registry, paintServers)) {
      changes.markHost(host);
    }
  }
  return progressed;
}

/// Markers in \p registry whose own attributes or content changed in \p changes and have not yet
/// been visited in \p visited.
std::vector<Entity> ChangedMarkers(Registry& registry, const ChangedContent& changes,
                                   std::unordered_set<Entity>& visited) {
  std::vector<Entity> reached;
  for (const Entity entity : registry.view<const MarkerComponent>()) {
    if (changes.contains(entity) && visited.insert(entity).second) {
      reached.push_back(entity);
    }
  }
  return reached;
}

bool InstanceUsesAnyMarker(const RenderingInstanceComponent& instance,
                           const std::unordered_set<Entity>& markers) {
  for (const auto* marker : {&instance.markerStart, &instance.markerMid, &instance.markerEnd}) {
    if (marker->has_value() && (*marker)->valid() &&
        markers.contains((*marker)->reference.handle.entity())) {
      return true;
    }
  }
  return false;
}

std::vector<Entity> MarkerHosts(Registry& registry, const std::unordered_set<Entity>& markers) {
  std::vector<Entity> hosts;
  for (const auto& [entity, instance] : registry.view<const RenderingInstanceComponent>().each()) {
    if (InstanceUsesAnyMarker(instance, markers)) {
      hosts.push_back(entity);
    }
  }
  return hosts;
}

/**
 * An element painting with a `<marker>` whose content changed redraws its referenced markers. A
 * redrawn host can itself sit inside another marker, paint server, clip path, mask, or `feImage`,
 * so this repeats until no new marker is reached.
 */
bool InvalidateMarkerHosts(Registry& registry, ChangedContent& changes,
                           std::unordered_set<Entity>& visited) {
  bool progressed = false;
  for (std::vector<Entity> reached = ChangedMarkers(registry, changes, visited); !reached.empty();
       reached = ChangedMarkers(registry, changes, visited)) {
    progressed = true;
    const std::unordered_set<Entity> markers(reached.begin(), reached.end());
    for (const Entity host : MarkerHosts(registry, markers)) {
      changes.markHost(host);
    }
  }
  return progressed;
}

/// Propagates referenced paint-server, marker, and `feImage` host invalidations to a fixed point.
void InvalidateReferencedResourcesLoop(Registry& registry, bool hasClipOrMask, bool hasFeImage,
                                       bool hasPaintServers, bool hasMarkers) {
  ChangedContent changes(registry, hasClipOrMask, hasClipOrMask || hasPaintServers || hasMarkers,
                         hasFeImage);
  const std::function<bool()> invalidateFeImageHosts = FilterImageInvalidator(
      registry, [&](Entity entity) { return changes.drawnWithAncestorsChanged(entity); },
      [&](Entity host) { changes.markHost(host); });
  std::optional<std::unordered_map<Entity, std::vector<Entity>>> paintInheritors;
  std::unordered_set<Entity> visitedPaintServers;
  std::unordered_set<Entity> visitedMarkers;
  for (bool progressed = true; progressed;) {
    progressed = false;
    if (hasPaintServers) {
      progressed =
          InvalidatePaintServerHosts(registry, changes, paintInheritors, visitedPaintServers) ||
          progressed;
    }
    if (hasMarkers) {
      progressed = InvalidateMarkerHosts(registry, changes, visitedMarkers) || progressed;
    }
    if (invalidateFeImageHosts) {
      progressed = invalidateFeImageHosts() || progressed;
    }
  }
}

/// Invalidates hosts of `<clipPath>`, `<mask>`, `<marker>`, `<feImage>`, and paint-server
/// references.
void InvalidateReferencedResources(Registry& registry) {
  const bool hasFeImage = HasFilterImages(registry);
  const bool hasClipOrMask = !registry.view<const ClipPathComponent>().empty() ||
                             !registry.view<const MaskComponent>().empty();
  const bool hasPaintServers = !registry.view<const PatternComponent>().empty() ||
                               !registry.view<const GradientComponent>().empty();
  const bool hasMarkers = !registry.view<const MarkerComponent>().empty();
  if (hasFeImage || hasClipOrMask || hasPaintServers || hasMarkers) {
    InvalidateReferencedResourcesLoop(registry, hasClipOrMask, hasFeImage, hasPaintServers,
                                      hasMarkers);
  }
}

bool PaintServerReferencesChangedId(const Registry& registry,
                                    const std::optional<PaintServer>& paint,
                                    const std::unordered_set<RcString>& changedIds) {
  return paint.has_value() && paint->is<PaintServer::ElementReference>() &&
         ReferencesChangedId(registry, paint->get<PaintServer::ElementReference>().reference,
                             changedIds);
}

bool FilterListReferencesChangedId(const Registry& registry,
                                   const std::optional<std::vector<FilterEffect>>& filters,
                                   const std::unordered_set<RcString>& changedIds) {
  if (!filters.has_value()) {
    return false;
  }
  return std::any_of(filters->begin(), filters->end(), [&](const FilterEffect& effect) {
    return effect.is<FilterEffect::ElementReference>() &&
           ReferencesChangedId(registry, effect.get<FilterEffect::ElementReference>().reference,
                               changedIds);
  });
}

bool MaskImageReferencesChangedId(const Registry& registry, const PropertyRegistry& properties,
                                  const std::unordered_set<RcString>& changedIds) {
  const auto* maskImages = properties.maskImage.getStoredValue();
  if (!maskImages) {
    return false;
  }
  for (const MaskImageSource& source : *maskImages) {
    if (const auto* reference = std::get_if<Reference>(&source.value);
        reference != nullptr && ReferencesChangedId(registry, *reference, changedIds)) {
      return true;
    }
  }
  return false;
}

bool StyleReferencesChangedId(const Registry& registry, const PropertyRegistry& properties,
                              const std::unordered_set<RcString>& changedIds) {
  if (PaintServerReferencesChangedId(registry, properties.fill.get(), changedIds) ||
      PaintServerReferencesChangedId(registry, properties.stroke.get(), changedIds)) {
    return true;
  }
  if (const ClipPath* clip = properties.clipPath.getStoredValue()) {
    if (const auto* reference = std::get_if<Reference>(&clip->value);
        reference != nullptr && ReferencesChangedId(registry, *reference, changedIds)) {
      return true;
    }
  }
  return MaskImageReferencesChangedId(registry, properties, changedIds) ||
         FilterListReferencesChangedId(registry, properties.filter.get(), changedIds) ||
         OptionalReferencesChangedId(registry, properties.markerStart.get(), changedIds) ||
         OptionalReferencesChangedId(registry, properties.markerMid.get(), changedIds) ||
         OptionalReferencesChangedId(registry, properties.markerEnd.get(), changedIds);
}

bool IsInsideResourceContainer(const Registry& registry, Entity entity) {
  for (Entity current = entity; current != entt::null; current = ParentOf(registry, current)) {
    const auto* type = registry.try_get<ElementTypeComponent>(current);
    if (type == nullptr) {
      continue;
    }
    const ElementType elementType = type->type();
    if (elementType == ElementType::Defs || elementType == ElementType::ClipPath ||
        elementType == ElementType::Mask || elementType == ElementType::Pattern ||
        elementType == ElementType::Marker || elementType == ElementType::Filter ||
        elementType == ElementType::Symbol) {
      return true;
    }
  }
  return false;
}

Entity EnclosingTextRoot(const Registry& registry, Entity entity) {
  for (Entity current = entity; current != entt::null; current = ParentOf(registry, current)) {
    if (registry.all_of<TextRootComponent>(current)) {
      return current;
    }
  }
  return entt::null;
}

/// Mark \p entity for redraw after an `id` edit retargeted one of its references. Resource-subtree
/// and shadow-copy entities receive \ref DirtyFlagsComponent::ContentFrame so
/// \ref InvalidateReferenceDependents carries the change to drawn hosts and drops undrawn marks;
/// main-tree elements receive \ref kReferencedContentFlags so previously-unresolved targets (which
/// lack a \ref RenderingInstanceComponent before prepare) survive into the compositor's dirty set.
void MarkRetargetedEntity(Registry& registry, Entity entity) {
  if (const auto* shadow = registry.try_get<ShadowEntityComponent>(entity)) {
    if (registry.valid(shadow->lightEntity)) {
      registry.get_or_emplace<DirtyFlagsComponent>(shadow->lightEntity)
          .mark(DirtyFlagsComponent::ContentFrame);
    }
    return;
  }
  if (IsInsideResourceContainer(registry, entity)) {
    registry.get_or_emplace<DirtyFlagsComponent>(entity).mark(DirtyFlagsComponent::ContentFrame);
    return;
  }
  if (!registry.all_of<RenderingInstanceComponent>(entity)) {
    if (const Entity textRoot = EnclosingTextRoot(registry, entity); textRoot != entt::null) {
      registry.get_or_emplace<DirtyFlagsComponent>(textRoot).mark(kReferencedContentFlags);
      return;
    }
  }
  registry.get_or_emplace<DirtyFlagsComponent>(entity).mark(kReferencedContentFlags);
}

void MarkRetargetedPaintServerInheritors(Registry& registry,
                                         const std::unordered_set<RcString>& changedIds) {
  for (const auto& [entity, pattern] : registry.view<const PatternComponent>().each()) {
    if (OptionalReferencesChangedId(registry, pattern.href, changedIds)) {
      registry.get_or_emplace<DirtyFlagsComponent>(entity).mark(DirtyFlagsComponent::ContentFrame);
    }
  }
  for (const auto& [entity, gradient] : registry.view<const GradientComponent>().each()) {
    if (OptionalReferencesChangedId(registry, gradient.href, changedIds)) {
      registry.get_or_emplace<DirtyFlagsComponent>(entity).mark(DirtyFlagsComponent::ContentFrame);
    }
  }
}

void MarkRetargetedStyleHolders(Registry& registry,
                                const std::unordered_set<RcString>& changedIds) {
  std::unordered_map<const PropertyRegistry*, bool> styleMatchesCache;
  for (const auto& [entity, style] : registry.view<const ComputedStyleComponent>().each()) {
    const PropertyRegistry* props = style.properties();
    if (props == nullptr) {
      continue;
    }
    auto [it, inserted] = styleMatchesCache.emplace(props, false);
    if (inserted) {
      it->second = StyleReferencesChangedId(registry, *props, changedIds);
    }
    if (it->second) {
      MarkRetargetedEntity(registry, entity);
    }
  }
}

/// Mark the instances of the spans that paint apart from their text, because they have a
/// `clip-path`, `mask` or `filter` of their own, for each text in \p texts.
void MarkSpanInstancesOfTexts(Registry& registry, const std::unordered_set<Entity>& texts) {
  if (texts.empty()) {
    return;
  }
  for (const auto& [entity, instance] : registry.view<const RenderingInstanceComponent>().each()) {
    if (texts.contains(instance.textSpanRoot)) {
      MarkRetargetedEntity(registry, entity);
    }
  }
}

/// Mark the texts whose `::first-line` or `::first-letter` style names one of \p changedIds, with
/// their spans that have an instance of their own, and their `<use>` copies. The copies of a text
/// with `var()` in such a paint are marked for any id, because each copy resolves the variable for
/// itself and the result is not stored.
void MarkRetargetedPseudoElementHolders(Registry& registry,
                                        const std::unordered_set<RcString>& changedIds) {
  std::unordered_set<Entity> matchedTexts;
  std::unordered_set<Entity> copiedTexts;
  for (const auto& [entity, styles] :
       registry.view<const ComputedTextPseudoStylesComponent>().each()) {
    if (AnyPseudoElementPaint(styles, [&](const std::optional<PaintServer>& paint) {
          return PaintServerReferencesChangedId(registry, paint, changedIds);
        })) {
      MarkRetargetedEntity(registry, entity);
      matchedTexts.insert(entity);
      copiedTexts.insert(entity);
    } else if (HasVariablePseudoElementPaint(styles)) {
      copiedTexts.insert(entity);
    }
  }
  if (copiedTexts.empty()) {
    return;
  }
  MarkSpanInstancesOfTexts(registry, matchedTexts);
  for (const auto& [entity, shadow] : registry.view<const ShadowEntityComponent>().each()) {
    if (copiedTexts.contains(shadow.lightEntity)) {
      MarkRetargetedEntity(registry, entity);
    }
  }
}

void MarkRetargetedUseAndTextPathHolders(Registry& registry,
                                         const std::unordered_set<RcString>& changedIds) {
  for (const auto& [entity, shadowTree] : registry.view<const ShadowTreeComponent>().each()) {
    const std::optional<RcString> href = shadowTree.mainHref();
    if (href.has_value() && HrefReferencesChangedId(registry, *href, changedIds)) {
      MarkRetargetedEntity(registry, entity);
    }
  }
  for (const auto& [entity, textPath] : registry.view<const TextPathComponent>().each()) {
    if ((!textPath.inlinePath.has_value() || textPath.inlinePath->empty()) &&
        HrefReferencesChangedId(registry, textPath.href, changedIds)) {
      (void)InvalidateTextLayout(EntityHandle(registry, entity));
    }
  }
}

}  // namespace

void InvalidateIdRetargetedReferences(Registry& registry,
                                      const std::unordered_set<RcString>& changedIds) {
  if (changedIds.empty()) {
    return;
  }
  MarkRetargetedStyleHolders(registry, changedIds);
  MarkRetargetedPseudoElementHolders(registry, changedIds);
  MarkRetargetedUseAndTextPathHolders(registry, changedIds);
  MarkRetargetedPaintServerInheritors(registry, changedIds);
  for (const Entity host : FilterHostsReferencingIds(registry, changedIds)) {
    MarkRetargetedEntity(registry, host);
  }
}

void InvalidateReferenceDependents(Registry& registry) {
  // INVARIANT: Continue for a document-wide restyle even if no element is dirty. An `id` edit can
  // change the target of a text path, and a stylesheet edit can change the geometry of its path.
  const auto* state = registry.ctx().find<RenderTreeState>();
  const bool restyle = state != nullptr && state->needsFullStyleRecompute;
  const bool fullStylesheetRebuild = restyle && state->needsFullRebuild;
  if (registry.view<const DirtyFlagsComponent>().empty() && !restyle) {
    return;
  }
  InvalidateTextPathLayouts(registry, fullStylesheetRebuild);
  // INVARIANT: After the text paths, whose new layout changes bounds, and before the references,
  // which can draw a group that moves here.
  InvalidateBoxDependentTransforms(registry);
  std::unordered_set<Entity> contentFrames = ContentFrameMarked(registry);
  if (!contentFrames.empty()) {
    SpreadContentFrameMarks(registry, contentFrames);
  }
  InvalidateReferencedResources(registry);
  if (!contentFrames.empty()) {
    DropUndrawnContentFrameMarks(registry);
  }
}

bool HasContentFrameMarks(const Registry& registry) {
  const auto view = registry.view<const DirtyFlagsComponent>();
  return std::any_of(view.begin(), view.end(), [&](Entity entity) {
    return view.get<const DirtyFlagsComponent>(entity).test(DirtyFlagsComponent::ContentFrame);
  });
}

}  // namespace donner::svg::components
