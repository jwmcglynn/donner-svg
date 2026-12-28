#pragma once
/// @file
/// Animated attribute values are kept in a component of their own next to the authored one. These
/// templates write and remove them for AnimationAttributes.cc and AnimationFilterAttributes.cc.

#include <cstddef>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Length.h"
#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/filter/FilterGraph.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/text/TextInvalidation.h"
#include "donner/svg/parser/CssAttributeValue.h"

namespace donner::svg::components {

/// The memory that an animated value takes, including what it points to.
template <typename Value>
std::size_t RetainedValueBytes(const Value& value) {
  if constexpr (std::is_same_v<Value, RcString>) {
    return sizeof(Value) + value.size();
  } else if constexpr (std::is_same_v<Value, FilterInput>) {
    const auto* named = std::get_if<FilterInput::Named>(&value.value);
    return sizeof(Value) + (named ? named->name.size() : 0);
  } else if constexpr (requires { value.retainedBytes(); }) {
    return value.retainedBytes().value_or(AnimationResourceBudget::kMaximumOutputBytes + 1);
  } else if constexpr (requires {
                         value.has_value();
                         *value;
                       }) {
    return sizeof(Value) + (value ? RetainedValueBytes(*value) : 0);
  } else if constexpr (requires {
                         value.capacity();
                         typename Value::value_type;
                       }) {
    return sizeof(Value) + value.capacity() * sizeof(typename Value::value_type);
  } else {
    return sizeof(Value);
  }
}

/// Charge an animated value to the output budget. @return False if it does not fit.
UTILS_NOINLINE inline bool ReserveAttributeBackupBudget(Registry& registry,
                                                        std::size_t retainedBytes) {
  return registry.ctx().get<AnimationResourceBudget>().reserveOutput(retainedBytes);
}

/// Set \p field of the animated component to \p applied if \p entity has a \p BaseComponent. A
/// value over the budget is dropped, and the budget then ends the frame.
/// @return Whether \p entity has a \p BaseComponent.
template <typename BaseComponent, typename AnimatedComponent, typename Field>
UTILS_NOINLINE bool SetSeparatedField(Registry& registry, Entity entity,
                                      Field AnimatedComponent::* field,
                                      std::type_identity_t<Field> applied) {
  if (!registry.all_of<BaseComponent>(entity)) {
    return false;
  }
  if (!ReserveAttributeBackupBudget(registry, RetainedValueBytes(applied))) {
    return true;
  }
  registry.get_or_emplace<AnimatedComponent>(entity).*field = std::move(applied);
  return true;
}

/// \ref SetSeparatedField for an attribute that needs no base component. @return True.
template <typename AnimatedComponent, typename Field>
UTILS_NOINLINE bool EmplaceSeparatedField(Registry& registry, Entity entity,
                                          Field AnimatedComponent::* field,
                                          std::type_identity_t<Field> applied) {
  if (!ReserveAttributeBackupBudget(registry, RetainedValueBytes(applied))) {
    return true;
  }
  registry.get_or_emplace<AnimatedComponent>(entity).*field = std::move(applied);
  return true;
}

/// Reads an attribute that selects a coordinate system.
/// @return True for `userSpaceOnUse`, false for `objectBoundingBox`, `std::nullopt` otherwise.
inline std::optional<bool> ParseUserSpaceUnits(std::string_view value) {
  const RcString keyword = parser::KeywordText(value);
  if (keyword == "userSpaceOnUse" || keyword == "objectBoundingBox") {
    return keyword == "userSpaceOnUse";
  }
  return std::nullopt;
}

/// Set the `x`, `y`, `width` or `height` that \p name names, if \p entity has a \p BaseComponent.
/// @return Whether it was set.
template <typename BaseComponent, typename AnimatedComponent>
bool ApplyRegionLength(Registry& registry, Entity entity, std::string_view name, Lengthd value) {
  using Field = std::optional<Lengthd> AnimatedComponent::*;
  static constexpr std::pair<std::string_view, Field> fields[] = {
      {"x", &AnimatedComponent::x},
      {"y", &AnimatedComponent::y},
      {"width", &AnimatedComponent::width},
      {"height", &AnimatedComponent::height},
  };
  for (const auto& [fieldName, field] : fields) {
    if (fieldName == name) {
      return SetSeparatedField<BaseComponent, AnimatedComponent>(registry, entity, field, value);
    }
  }
  return false;
}

/// Remove \p AnimatedComponent from all elements, and invalidate their layout and text.
/// @param registry Document storage.
/// @param viewportChanged Whether the component changes the viewport of its element.
template <typename AnimatedComponent>
void ClearAnimatedComponentPool(Registry& registry, bool viewportChanged = false) {
  for (const Entity entity : registry.view<AnimatedComponent>()) {
    LayoutSystem().invalidate(EntityHandle(registry, entity), viewportChanged);
    InvalidateAnimatedText(registry, entity);
  }
  registry.clear<AnimatedComponent>();
}

/// Remove each listed component from \p entity. @return Whether any was present.
template <typename... AnimatedComponents>
bool RemoveAnimatedComponents(Registry& registry, Entity entity,
                              entt::type_list<AnimatedComponents...>) {
  return registry.remove<AnimatedComponents...>(entity) > 0;
}

}  // namespace donner::svg::components
