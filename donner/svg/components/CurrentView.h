#pragma once
/// @file

#include <optional>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"
#include "donner/base/Transform.h"
#include "donner/svg/core/SvgViewSpec.h"

namespace donner::svg::components {

/**
 * Finds the \ref xml_view element with the given ID.
 *
 * Costs one map lookup.
 *
 * @param registry Document registry.
 * @param id ID to resolve.
 * @return The attached `<view>` entity, or `entt::null` when \p id is empty, matches no element, or
 *   first matches another kind of element.
 */
Entity FindViewById(const Registry& registry, const RcString& id);

/**
 * Returns the active `#svgView(...)` specification overriding \p entity, or null.
 *
 * @param registry Document registry.
 * @param entity Entity to check.
 * @return Pointer to \ref SVGDocumentContext::currentViewSpec when \p entity is the root `<svg>`
 *   and a view specification is active, otherwise null.
 */
const SvgViewSpec* ViewSpecOverridingRoot(const Registry& registry, Entity entity);

/**
 * Returns the `transform(...)` override replacing the root `<svg>`'s `unzoomedCanvasFromRoot`
 * transform from the active `#svgView(...)` specification for \p entity, if any.
 *
 * @param registry Document registry.
 * @param entity Entity to check.
 * @return Override `unzoomedCanvasFromRoot` transform when \p entity is the root `<svg>` and the
 *   active view specification includes `transform(...)`, otherwise `std::nullopt`.
 */
std::optional<Transform2d> UnzoomedCanvasFromRootOverridingRoot(const Registry& registry,
                                                                Entity entity);

/**
 * Finds the `<view>` whose attributes replace those of \p entity.
 *
 * @param registry Document registry.
 * @param entity Entity to check.
 * @return The view selected by \ref SVGDocumentContext::currentViewId when \p entity is the root
 *   `<svg>` and no `#svgView(...)` specification is active, or `entt::null` otherwise.
 */
Entity ViewOverridingRoot(const Registry& registry, Entity entity);

/**
 * Resolve the ID of the document's current view again, after an element with \p changedId was
 * attached, detached or renamed, or the ID was selected. The ID map does not move to another
 * element by itself then. Searches the document if \p changedId is the ID of the current view, and
 * does nothing for other IDs.
 *
 * @param registry Document registry.
 * @param changedId ID that may name another element now.
 */
void UpdateCurrentView(Registry& registry, const RcString& changedId);

}  // namespace donner::svg::components
