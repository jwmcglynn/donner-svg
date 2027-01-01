#pragma once
/// @file

#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "donner/base/EcsRegistry.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationTimingComponent.h"
#include "donner/svg/components/animation/ContextualLengthRecipe.h"

namespace donner::svg::components {

/// Enables animated presentation values during the final style cascade pass.
struct AnimationStyleContext {
  bool enabled = false;  ///< Base-value sampling runs with this disabled.
};

/**
 * Component on target entities that holds animated attribute overrides.
 *
 * When an animation is active, its computed value is stored here. The style system checks this
 * map before falling back to base attribute values.
 *
 * Sampled values are stored as raw strings consumed by the style and presentation passes.
 * They remain separate from the authored XML attributes.
 */
struct AnimatedValuesComponent {
  /// Map from attribute name to its animated value (as a raw string).
  std::unordered_map<std::string, std::string> overrides;
  /// Names in \ref overrides whose top layer computes its value from an offset. They are brought
  /// into the range of the property after the last layer.
  std::unordered_set<std::string> combined;
  /// Immutable recipes for fields whose units depend on the final referencing instance.
  std::unordered_map<std::string, std::shared_ptr<const ContextualLengthRecipe>> contextualLengths;
};

/**
 * Whether the document has animation elements, or animated values that outlive a removed one until
 * the next preparation puts the authored values back.
 *
 * @param registry Document registry.
 */
inline bool HasAnimationState(const Registry& registry) {
  return !registry.view<const AnimationTimingComponent>().empty() ||
         !registry.view<const AnimatedValuesComponent>().empty();
}

/**
 * Marks an element that lacks the value of an animation in the current frame because of a limit.
 * \ref MarkLostValues sets it. A mask that shows such an element hides what it masks.
 */
struct LostAnimationTag {};

/**
 * Marks an element, or a copy of one in a shadow tree, that inherits and uses a value that
 * an element around it lost to a limit, with an animation (\ref LostAnimationTag) or with its
 * attributes (\ref NoAttributeRoomComponent). A copy can inherit from other elements than the
 * element that it copies.
 */
struct LostInheritedValueTag {};

/// Whether \ref HasLostAnimation or a \ref LostInheritedValueTag can be there for an element. The
/// work does not depend on the number of elements.
/// @param registry Document registry.
inline bool HasAnyLostAnimation(const Registry& registry) {
  const auto* budget = registry.ctx().find<AnimationResourceBudget>();
  return !registry.view<const LostAnimationTag>().empty() ||
         !registry.view<const LostInheritedValueTag>().empty() ||
         (budget != nullptr && budget->contextualWorkRefused());
}

/// Whether a limit refused the value of an animation of \p entity, when the values of the frame
/// were sampled or when a length among them was resolved.
/// @param registry Document registry.
/// @param entity Element with the animation, not an instance of it.
/// @param withInherited Whether a lost value that the element inherits counts too, also if an
/// element around it lost it with its attributes.
inline bool HasLostAnimation(const Registry& registry, Entity entity, bool withInherited = true) {
  if (registry.all_of<LostAnimationTag>(entity) ||
      (withInherited && registry.all_of<LostInheritedValueTag>(entity))) {
    return true;
  }
  const auto* values = registry.try_get<AnimatedValuesComponent>(entity);
  if (values == nullptr || values->contextualLengths.empty()) {
    return false;
  }
  const auto* budget = registry.ctx().find<AnimationResourceBudget>();
  return budget != nullptr && budget->contextualWorkRefused();
}

}  // namespace donner::svg::components
