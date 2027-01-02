#include "donner/svg/components/animation/AnimationLoss.h"

#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/animation/AnimateMotionComponent.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationStateComponent.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/animation/AnimationTimeline.h"
#include "donner/svg/components/animation/AnimationTimingComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/graph/Reference.h"

namespace donner::svg::components {
namespace {

std::optional<RcString> AuthoredHref(const Registry& registry, Entity entity) {
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(entity);
  if (!attributes) {
    return std::nullopt;
  }
  const std::optional<RcString> href = attributes->getAttribute("href");
  return href ? href : xml::components::FindXLinkAttribute(registry, entity, *attributes, "href");
}

void MarkTarget(Registry& registry, Entity animation) {
  // INVARIANT: Read the attribute itself. Past the limit on animation attributes the parsed one is
  // that of an earlier frame.
  const std::optional<RcString> href = AuthoredHref(registry, animation);
  const Entity target =
      href ? FindAttachedEntityById(registry, Reference(*href).sameDocumentId(registry))
           : registry.get<donner::components::TreeComponent>(animation).parent();
  if (target != entt::null) {
    registry.emplace_or_replace<LostAnimationTag>(target);
  }
}

/// Whether \p animation sets a value at the time of this frame. Needs a resolved timeline.
bool IsInEffect(const Registry& registry, Entity animation) {
  const auto* state = registry.try_get<AnimationStateComponent>(animation);
  return state != nullptr &&
         (state->phase == AnimationPhase::Active ||
          (state->phase == AnimationPhase::After &&
           registry.get<AnimationTimingComponent>(animation).fill == AnimationFill::Freeze));
}

/// The ids that the `begin` and `end` of \p animation name.
std::vector<RcString> TimingSourceIds(const Registry& registry, Entity animation) {
  std::vector<RcString> ids;
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(animation);
  for (const std::string_view name : {"begin", "end"}) {
    const std::optional<RcString> value =
        attributes ? attributes->getAttribute(name) : std::nullopt;
    const auto times = value ? ParseAnimationTimeList(*value) : std::nullopt;
    if (!times) {
      continue;
    }
    for (const AnimationTimeSpecifier& time : *times) {
      if (!time.sourceId.empty()) {
        ids.emplace_back(time.sourceId);
      }
    }
  }
  return ids;
}

/// The animations of \p animations that wait for an element that lost its id, directly or through
/// other animations.
std::unordered_set<Entity> AnimationsWithLostTiming(Registry& registry,
                                                    const std::vector<Entity>& animations) {
  std::unordered_map<Entity, std::vector<Entity>> dependents;
  std::vector<Entity> pending;
  for (const Entity animation : animations) {
    for (const RcString& id : TimingSourceIds(registry, animation)) {
      if (IsIdLost(registry, id)) {
        pending.push_back(animation);
      } else {
        dependents[FindAttachedEntityById(registry, id)].push_back(animation);
      }
    }
  }
  std::unordered_set<Entity> result;
  while (!pending.empty()) {
    const Entity animation = pending.back();
    pending.pop_back();
    if (!result.insert(animation).second) {
      continue;
    }
    if (const auto it = dependents.find(animation); it != dependents.end()) {
      pending.insert(pending.end(), it->second.begin(), it->second.end());
    }
  }
  return result;
}

/// Whether the `<mpath>` of \p motion lost its attributes, or the element it names lost its id, or
/// an animation of one of them is lost.
bool LacksMotionPath(Registry& registry, Entity motion) {
  Entity child = registry.get<donner::components::TreeComponent>(motion).firstChild();
  while (child != entt::null &&
         !(registry.all_of<MPathComponent>(child) && HasSvgNamespace(registry, child))) {
    child = registry.get<donner::components::TreeComponent>(child).nextSibling();
  }
  if (child == entt::null) {
    return false;
  }
  if (registry.any_of<NoAttributeRoomComponent, LostAnimationTag>(child)) {
    return true;
  }
  const std::optional<RcString> href = AuthoredHref(registry, child);
  if (!href) {
    return false;
  }
  const Reference reference(*href);
  const Entity target = FindAttachedEntityById(registry, reference.sameDocumentId(registry));
  return target != entt::null ? HasLostAnimation(registry, target)
                              : IsReferenceLost(registry, reference);
}

/// Whether a limit refused an animation of the document of \p registry, or can have done so.
bool CanLackAnimations(Registry& registry) {
  return (registry.ctx().get<AnimationResourceBudget>().rejected() ||
          HasElementWithoutAttributes(registry)) &&
         registry.ctx().get<ResourceManagerContext>().processingMode() !=
             ProcessingMode::SecureStatic;
}

/// The animations of the document that can have an effect at some time. One that lost its
/// attributes is among them, because it is not known whether it had a condition that fails.
std::vector<Entity> AnimationsThatCanRun(Registry& registry) {
  std::vector<Entity> animations;
  SvgNamespaceResults namespaces;
  for (const Entity entity : registry.view<const AnimationTimingComponent>()) {
    if (IsEntityAttachedToDocument(registry, entity) &&
        CanAnimationRun(registry, entity, namespaces)) {
      animations.push_back(entity);
    }
  }
  return animations;
}

/// Whether the limits on animation work rejected this frame, and \p animation would have an effect
/// in it.
bool IsRejected(const Registry& registry, Entity animation) {
  const auto& budget = registry.ctx().get<AnimationResourceBudget>();
  return budget.rejected() && (budget.timelineRejected() || IsInEffect(registry, animation));
}

/// Marks the targets of the animations that were rejected, or lost their attributes or the
/// animation that they wait for.
void MarkTargetsOfRefusedAnimations(Registry& registry, const std::vector<Entity>& animations) {
  const std::unordered_set<Entity> withLostTiming =
      HasElementWithoutAttributes(registry) ? AnimationsWithLostTiming(registry, animations)
                                            : std::unordered_set<Entity>();
  for (const Entity animation : animations) {
    if (IsRejected(registry, animation) || registry.all_of<NoAttributeRoomComponent>(animation) ||
        withLostTiming.contains(animation)) {
      MarkTarget(registry, animation);
    }
  }
}

void MarkTargetsOfMotionsWithoutPath(Registry& registry, const std::vector<Entity>& animations) {
  for (const Entity animation : animations) {
    if (registry.all_of<AnimateMotionComponent>(animation) && IsInEffect(registry, animation) &&
        LacksMotionPath(registry, animation)) {
      MarkTarget(registry, animation);
    }
  }
}

}  // namespace

void MarkLostAnimations(Registry& registry) {
  registry.clear<LostAnimationTag>();
  if (!CanLackAnimations(registry)) {
    return;
  }
  const std::vector<Entity> animations = AnimationsThatCanRun(registry);
  MarkTargetsOfRefusedAnimations(registry, animations);
  // INVARIANT: Look at the motion paths last, because a path can lack an animation too.
  MarkTargetsOfMotionsWithoutPath(registry, animations);
}

}  // namespace donner::svg::components
