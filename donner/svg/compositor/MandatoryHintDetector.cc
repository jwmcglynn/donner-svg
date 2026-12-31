#include "donner/svg/compositor/MandatoryHintDetector.h"

#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/compositor/CompositorControllerInternal.h"
#include "donner/svg/compositor/DrawnContent.h"

namespace donner::svg::compositor {

bool MandatoryHintDetector::qualifies(const components::RenderingInstanceComponent& instance,
                                      MandatoryHintScope scope) {
  // Three signals force isolated compositing:
  //   - isolatedLayer: subsumes opacity < 1, mix-blend-mode != normal, isolation: isolate
  //   - resolvedFilter.has_value(): `filter` applied
  //   - mask.has_value(): `mask` applied
  // FilterOnly narrows to the filter signal; the others render through the
  // driver's inline isolation path instead of a retained layer.
  if (scope == MandatoryHintScope::FilterOnly) {
    return instance.resolvedFilter.has_value();
  }
  return instance.isolatedLayer || instance.resolvedFilter.has_value() || instance.mask.has_value();
}

namespace {

/// Returns true if any ancestor of @p entity establishes a compositing group
/// (`clip-path`, `mask`, `filter`, or `isolatedLayer` covering `opacity < 1`,
/// non-normal `mix-blend-mode`, and `isolation: isolate`).
///
/// Under `MandatoryHintScope::All`, an isolated ancestor is itself promoted and
/// `RendererDriver::drawEntityRange` rasterizes its entire subtree inside that
/// group's context, so promoting a descendant into a second layer would
/// composite the descendant twice and escape the ancestor's opacity or blend
/// mode. Under `MandatoryHintScope::FilterOnly`, unpromoted isolation ancestors
/// render inline, so extracting a descendant filter would split the group.
bool HasCompositingGroupAncestor(Registry& registry, Entity entity) {
  const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
  if (tree == nullptr) {
    return false;
  }
  Entity cursor = tree->parent();
  while (cursor != entt::null && registry.valid(cursor)) {
    if (const auto* ancestorInstance =
            registry.try_get<components::RenderingInstanceComponent>(cursor)) {
      if (ancestorInstance->hasClipPath() || ancestorInstance->mask.has_value() ||
          ancestorInstance->resolvedFilter.has_value() || ancestorInstance->isolatedLayer) {
        return true;
      }
    }
    const auto* ancestorTree = registry.try_get<donner::components::TreeComponent>(cursor);
    if (ancestorTree == nullptr) {
      break;
    }
    cursor = ancestorTree->parent();
  }
  return false;
}

}  // namespace

bool MandatoryHintDetector::needsLayer(Registry& registry, Entity entity,
                                       const components::RenderingInstanceComponent& instance,
                                       const std::vector<std::pair<int, int>>& drawnContent) const {
  // INVARIANT: Mask, marker and pattern content reaches the frame only through the element that
  // draws it. A layer of its own would be composed onto the frame as document content.
  // INVARIANT: A layer inside a compositing group would split the group or draw content twice.
  return qualifies(instance, scope_) && !InDrawOrderRanges(drawnContent, instance.drawOrder) &&
         !HasCompositingGroupAncestor(registry, entity);
}

void MandatoryHintDetector::reconcile(Registry& registry) {
  stats_ = {};
  lastBackdropBlendDrawOrder_ = scope_ == MandatoryHintScope::FilterOnly
                                    ? LastBackdropBlendDrawOrder(registry)
                                    : std::nullopt;

  auto view = registry.view<components::RenderingInstanceComponent>();
  const std::vector<std::pair<int, int>> drawnContent = DrawnContentDrawOrders(registry);

  std::unordered_set<Entity> qualifying;
  for (auto entity : view) {
    ++stats_.candidatesEvaluated;
    const auto& instance = view.get<components::RenderingInstanceComponent>(entity);
    if (needsLayer(registry, entity, instance, drawnContent)) {
      qualifying.insert(entity);
    }
  }

  // INVARIANT: Also drop the hints of entities that were destroyed since the last call.
  std::vector<Entity> stale;
  stale.reserve(hints_.size());
  for (const auto& [entity, hint] : hints_) {
    if (!registry.valid(entity) || qualifying.count(entity) == 0) {
      stale.push_back(entity);
    }
  }
  for (Entity entity : stale) {
    hints_.erase(entity);
    ++stats_.hintsDropped;
  }

  for (Entity entity : qualifying) {
    if (hints_.count(entity) == 0) {
      hints_.emplace(entity, ScopedCompositorHint::Mandatory(registry, entity));
      ++stats_.hintsPublished;
    }
  }

  stats_.hintsActive = static_cast<uint32_t>(hints_.size());
}

}  // namespace donner::svg::compositor
