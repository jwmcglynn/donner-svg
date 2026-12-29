#pragma once
/// @file

#include <type_traits>
#include <utility>

#include "donner/base/EcsRegistry.h"

namespace donner::svg::details {

/// Gives \p target the \p Component of \p source, or removes it if \p source has none.
template <typename Component>
void CopyComponent(EntityHandle source, EntityHandle target) {
  if (!source.all_of<Component>()) {
    target.remove<Component>();
  } else if constexpr (std::is_empty_v<Component>) {
    target.emplace_or_replace<Component>();
  } else {
    Component copy = source.get<Component>();
    target.emplace_or_replace<Component>(std::move(copy));
  }
}

}  // namespace donner::svg::details
