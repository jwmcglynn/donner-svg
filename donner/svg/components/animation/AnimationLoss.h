#pragma once
/// @file

#include "donner/base/EcsRegistry.h"

namespace donner::svg::components {

/**
 * Mark each element that lacks the value of an animation in this frame because of a limit, see
 * \ref LostAnimationTag. That is the target of an animation without room for its attributes, of an
 * animation that lost its value, its motion path or the animation that it waits for, and of every
 * animation in effect if the limits on animation work rejected the frame. The elements that inherit
 * such a value, or one that an element without room for its attributes lost, and the copies of
 * elements that do, get a \ref LostInheritedValueTag. The marks of the frame before are removed.
 *
 * Call this after all shadow trees of the frame have their styles.
 *
 * @param registry Document registry.
 */
void MarkLostValues(Registry& registry);

}  // namespace donner::svg::components
