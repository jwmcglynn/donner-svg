#pragma once
/// @file

#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/graph/Reference.h"

namespace donner::svg::components {

/// Reads the `href` through which a gradient, pattern or filter inherits, with its animation
/// applied. Returns nullopt if there is none or the budget is exhausted.
using InheritanceReferenceReader = std::optional<RcString> (*)(Registry& registry, Entity target,
                                                               AnimationResourceBudget& budget);

/// The coordinate system that an animation gives the units attribute \p attribute of \p target.
/// @return True for `objectBoundingBox`, false for `userSpaceOnUse`, or nullopt if the attribute is
/// not animated.
inline std::optional<bool> SampledBoundingBoxUnits(const Registry& registry, Entity target,
                                                   std::string_view attribute) {
  const auto* values = registry.try_get<AnimatedValuesComponent>(target);
  if (!values) {
    return std::nullopt;
  }
  const auto it = values->overrides.find(std::string(attribute));
  if (it == values->overrides.end()) {
    return std::nullopt;
  }
  if (it->second == "userSpaceOnUse") {
    return false;
  }
  if (it->second == "objectBoundingBox") {
    return true;
  }
  return std::nullopt;
}

/** Read a value from an element, or from the first element it inherits from that has the value.
 * @tparam Component Component that holds the value. The chain ends at an element without it.
 * @param registry Document storage with write access held.
 * @param target Element to start from.
 * @param budget Budget to charge for each element.
 * @param readReference Reads the element that the next one inherits from.
 * @param read Called with a component and its entity; returns the value, or nullopt to go on.
 */
template <typename Component, typename Value, typename Reader>
std::optional<Value> InheritedResourceValue(Registry& registry, Entity target,
                                            AnimationResourceBudget& budget,
                                            InheritanceReferenceReader readReference, Reader read) {
  std::unordered_set<Entity> visited;
  while (budget.reserveGeometryWork(1) && visited.insert(target).second) {
    const auto* component = registry.try_get<Component>(target);
    if (!component || !IsAnimationInSvgNamespace(registry, target)) {
      return std::nullopt;
    }
    if (auto value = read(*component, target)) {
      return value;
    }
    const auto href = readReference(registry, target, budget);
    if (!href) {
      return std::nullopt;
    }
    const auto reference = Reference(*href).resolve(registry);
    if (!reference) {
      return std::nullopt;
    }
    target = reference->handle.entity();
  }
  return std::nullopt;
}

/** \ref InheritedResourceValue for a member of the component.
 * @param registry Document storage with write access held.
 * @param target Element to start from.
 * @param field Member to read.
 * @param budget Budget to charge for each element.
 * @param readReference Reads the element that the next one inherits from.
 * @param unitAttribute For a member that selects a coordinate system, the attribute whose animation
 *   replaces it.
 */
template <typename Component, typename Value>
std::optional<Value> InheritedResourceField(Registry& registry, Entity target,
                                            std::optional<Value> Component::* field,
                                            AnimationResourceBudget& budget,
                                            InheritanceReferenceReader readReference,
                                            std::string_view unitAttribute = {}) {
  return InheritedResourceValue<Component, Value>(
      registry, target, budget, readReference,
      [&](const Component& component, Entity entity) -> std::optional<Value> {
        if constexpr (requires {
                        Value::ObjectBoundingBox;
                        Value::UserSpaceOnUse;
                      }) {
          if (const auto boxUnits = SampledBoundingBoxUnits(registry, entity, unitAttribute)) {
            return *boxUnits ? Value::ObjectBoundingBox : Value::UserSpaceOnUse;
          }
        }
        return component.*field;
      });
}

}  // namespace donner::svg::components
