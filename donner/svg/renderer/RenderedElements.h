#pragma once
/// @file

#include "donner/base/EcsRegistry.h"
#include "donner/svg/components/ConditionalProcessingComponent.h"

namespace donner::svg::components {

/**
 * Return whether the type and the conditional processing attributes of an element allow it to be
 * rendered. The styles, the parent and the size of the element can still prevent it.
 *
 * @param element Element of the document tree.
 * @param context User languages and declared extensions.
 */
bool CanBeRendered(EntityHandle element, const ConditionalProcessingContext& context);

/**
 * Find the innermost element that is rendered, visible or not, among an element and its ancestors.
 *
 * An element is not rendered if `display`, conditional processing or a `<switch>` hides it or an
 * ancestor, or if it is in or is an element such as `<defs>` or `<symbol>`, even if an instance of
 * it is rendered. It is if it has no size, or is a `<textPath>` without a path.
 *
 * Only reads the current attributes and style sheets. It loads and prepares nothing, and leaves the
 * computed styles, their warnings and the changes that wait for the next draw as they are. The time
 * is linear in the number of ancestors and of the children of `<switch>` ancestors, apart from
 * matching the style sheets.
 *
 * @param element Element that is not part of a shadow tree. The caller has write access.
 * @return The element, or `entt::null` if it is not in the document or nothing is rendered.
 * @see https://www.w3.org/TR/SVG2/render.html#Rendered-vs-NonRendered
 */
Entity FindInnermostRendered(EntityHandle element);

}  // namespace donner::svg::components
