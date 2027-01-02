#pragma once
/// @file

#include "donner/base/EcsRegistry.h"

namespace donner::svg::components {

/**
 * Mark each element that lacks the value of an animation in this frame because of a limit, see
 * \ref LostAnimationTag. That is the target of an animation without room for its attributes, of an
 * animation that lost its motion path or the animation that it waits for, and of every animation in
 * effect if the limits on animation work rejected the frame. The marks of the frame before are
 * removed.
 *
 * Call this after the animated values of the frame are applied.
 *
 * @param registry Document registry.
 */
void MarkLostAnimations(Registry& registry);

}  // namespace donner::svg::components
