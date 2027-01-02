#include "donner/svg/components/animation/AnimationLoss.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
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
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/properties/PropertyRegistry.h"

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

/// Whether \p entity takes its value of the property \p name from its parent.
bool InheritsProperty(const Registry& registry, Entity entity, std::string_view name) {
  const auto* style = registry.try_get<ComputedStyleComponent>(entity);
  if (style == nullptr || style->properties() == nullptr) {
    return false;
  }
  bool result = false;
  const auto properties = style->properties()->allProperties();
  PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto i) {
    const auto& property = std::get<i.value>(properties);
    result |= property.name == name && (property.inherited || !property.isSpecified());
  });
  return result;
}

/// Whether \p entity uses the inherited property \p name itself, and does not only pass it on to
/// its children. \p entity has a computed style.
bool UsesInheritedProperty(const Registry& registry, Entity entity, std::string_view name) {
  constexpr std::array kTypesWithoutPaint = {
      ElementType::A,    ElementType::ClipPath,       ElementType::Defs,
      ElementType::G,    ElementType::LinearGradient, ElementType::Marker,
      ElementType::Mask, ElementType::Pattern,        ElementType::RadialGradient,
      ElementType::SVG,  ElementType::Symbol,
  };
  // INVARIANT: Each element uses these for its lengths, or to blend its colors.
  if (name == "font-size" || name == "color-interpolation" ||
      name == "color-interpolation-filters") {
    return true;
  }
  const ElementType type = registry.get<ElementTypeComponent>(entity).type();
  // INVARIANT: The colors of a stop or a filter primitive can be `currentColor`.
  if (type == ElementType::Stop || IsFilterElementFamily(type)) {
    return name == "color";
  }
  // INVARIANT: The filter of a group can read the paint of the group. Its colors, and those of a
  // gradient in `mask-image`, can be `currentColor`.
  const PropertyRegistry& style = *registry.get<ComputedStyleComponent>(entity).properties();
  const auto* filter = style.filter.getStoredValue();
  return (filter != nullptr && !filter->empty()) || (name == "color" && style.hasMaskLayers()) ||
         std::ranges::find(kTypesWithoutPaint, type) == kTypesWithoutPaint.end();
}

/// Marks the elements that lack the value of an animation, and the elements that inherit it.
class LossMarker {
public:
  explicit LossMarker(Registry& registry) : registry_(registry) {}

  /// Marks the target of \p animation.
  void markTarget(Entity animation) {
    // INVARIANT: Read the attributes themselves. Past the limit on animation attributes the parsed
    // ones are those of an earlier frame.
    const std::optional<RcString> href = AuthoredHref(registry_, animation);
    const Entity target =
        href ? FindAttachedEntityById(registry_, Reference(*href).sameDocumentId(registry_))
             : registry_.get<donner::components::TreeComponent>(animation).parent();
    if (target == entt::null) {
      return;
    }
    registry_.emplace_or_replace<LostAnimationTag>(target);
    const auto* attributes = registry_.try_get<donner::components::AttributesComponent>(animation);
    const std::optional<RcString> property =
        attributes ? attributes->getAttribute("attributeName") : std::nullopt;
    if (property && PropertyRegistry::isPresentationAttributeInherited(*property)) {
      markInheritingElements(target, *property);
    }
  }

private:
  void markInheritingElements(Entity target, const RcString& property) {
    // INVARIANT: Enter each element once for each property, or many animations of nested elements
    // take quadratic time.
    std::unordered_set<Entity>& visited = visited_[std::string(property)];
    std::vector<Entity> pending = {target};
    while (!pending.empty()) {
      const Entity parent = pending.back();
      pending.pop_back();
      if (!visited.insert(parent).second) {
        continue;
      }
      Entity child = registry_.get<donner::components::TreeComponent>(parent).firstChild();
      for (; child != entt::null;
           child = registry_.get<donner::components::TreeComponent>(child).nextSibling()) {
        if (!registry_.all_of<ShadowEntityComponent>(child) &&
            InheritsProperty(registry_, child, property)) {
          if (UsesInheritedProperty(registry_, child, property)) {
            registry_.emplace_or_replace<LostInheritedAnimationTag>(child);
          }
          pending.push_back(child);
        }
      }
    }
  }

  Registry& registry_;
  /// For each property, the elements whose children are marked.
  std::unordered_map<std::string, std::unordered_set<Entity>> visited_;
};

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
  return target != entt::null ? HasLostAnimation(registry, target, /*withInherited=*/false)
                              : IsReferenceLost(registry, reference);
}

/// Whether a limit refused an animation of the document of \p registry, or can have done so.
bool CanLackAnimations(Registry& registry) {
  const auto& budget = registry.ctx().get<AnimationResourceBudget>();
  return (budget.rejected() || budget.refusedValues() > 0 ||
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

/// Whether a limit refused the value of \p animation in this frame.
bool LacksValue(const Registry& registry, Entity animation) {
  // INVARIANT: Ask whether it is in effect. A rejected frame does not sample every animation, so
  // the mark can be that of an earlier frame.
  return IsInEffect(registry, animation) &&
         registry.get<AnimationStateComponent>(animation).lacksValue;
}

/// Marks the targets of the animations that were rejected, or lost their value, their attributes or
/// the animation that they wait for.
void MarkTargetsOfRefusedAnimations(Registry& registry, const std::vector<Entity>& animations,
                                    LossMarker& marker) {
  const std::unordered_set<Entity> withLostTiming =
      HasElementWithoutAttributes(registry) ? AnimationsWithLostTiming(registry, animations)
                                            : std::unordered_set<Entity>();
  for (const Entity animation : animations) {
    if (IsRejected(registry, animation) || LacksValue(registry, animation) ||
        registry.all_of<NoAttributeRoomComponent>(animation) ||
        withLostTiming.contains(animation)) {
      marker.markTarget(animation);
    }
  }
}

void MarkTargetsOfMotionsWithoutPath(Registry& registry, const std::vector<Entity>& animations,
                                     LossMarker& marker) {
  for (const Entity animation : animations) {
    if (registry.all_of<AnimateMotionComponent>(animation) && IsInEffect(registry, animation) &&
        LacksMotionPath(registry, animation)) {
      marker.markTarget(animation);
    }
  }
}

}  // namespace

void MarkLostAnimations(Registry& registry) {
  registry.clear<LostAnimationTag, LostInheritedAnimationTag>();
  if (!CanLackAnimations(registry)) {
    return;
  }
  const std::vector<Entity> animations = AnimationsThatCanRun(registry);
  LossMarker marker(registry);
  MarkTargetsOfRefusedAnimations(registry, animations, marker);
  // INVARIANT: Look at the motion paths last, because a path can lack an animation too.
  MarkTargetsOfMotionsWithoutPath(registry, animations, marker);
}

}  // namespace donner::svg::components
