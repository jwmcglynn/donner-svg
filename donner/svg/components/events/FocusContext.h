#pragma once
/// @file

#include "donner/base/EcsRegistry.h"

namespace donner::svg::components {

/**
 * The focus of the document. Stored in the context of the registry when an element first gets the
 * focus.
 *
 * Only an element of the document can have the focus: it loses it when it is removed or moved, and
 * does not get it back when it is inserted again.
 */
struct FocusContext {
  Entity focused = entt::null;  ///< Element that has the focus, or null.
};

/// Get the element that has the focus, or null.
inline Entity FocusedElement(const Registry& registry) {
  const auto* focus = registry.ctx().find<FocusContext>();
  return focus != nullptr ? focus->focused : Entity(entt::null);
}

/// Take the focus from the element that has it, if any, without sending events.
inline void ClearFocus(Registry& registry) {
  if (auto* focus = registry.ctx().find<FocusContext>()) {
    focus->focused = entt::null;
  }
}

}  // namespace donner::svg::components
