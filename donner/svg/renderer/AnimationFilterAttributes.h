#pragma once
/// @file
/// Animation of the attributes of filter elements. A build without filters compiles
/// NoAnimationFilterAttributes.cc in place of AnimationFilterAttributes.cc; it has no filter
/// elements, so its functions do nothing.

#include <optional>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Length.h"
#include "donner/base/RcString.h"

namespace donner::svg::components {

/// Apply an animated `x`, `y`, `width` or `height` to a \ref xml_filter element.
/// @param registry Document storage.
/// @param entity Animation target.
/// @param name Attribute name.
/// @param value Sampled value.
/// @return Whether \p entity is a \ref xml_filter element and \p name one of its lengths.
bool ApplyFilterRegionLength(Registry& registry, Entity entity, std::string_view name,
                             Lengthd value);

/// Apply an animated `filterUnits` or `primitiveUnits` to a \ref xml_filter element.
/// @param registry Document storage.
/// @param entity Animation target.
/// @param name Attribute name.
/// @param userSpace Whether the value is `userSpaceOnUse` instead of `objectBoundingBox`.
/// @return Whether \p entity is a \ref xml_filter element and \p name one of these attributes.
bool ApplyFilterUnits(Registry& registry, Entity entity, std::string_view name, bool userSpace);

/// Apply an animated attribute of a filter primitive or one of its children.
/// @param registry Document storage.
/// @param entity Animation target.
/// @param name Attribute name.
/// @param value Sampled value. An invalid one changes nothing.
/// @return Whether no other kind of element has the attribute, or \p entity has it.
bool ApplyFilterPrimitiveAttribute(Registry& registry, Entity entity, std::string_view name,
                                   std::string_view value);

/// Apply an animated `href` to a \ref xml_filter or \ref xml_feImage element.
/// @param registry Document storage.
/// @param entity Animation target.
/// @param value Sampled reference, or nullopt to remove the reference.
void ApplyFilterReference(Registry& registry, Entity entity, const std::optional<RcString>& value);

/// Remove the animated attributes of all filter elements.
/// @param registry Document storage.
void ClearFilterAnimation(Registry& registry);

/// Remove the animated attributes of a filter element.
/// @param registry Document storage.
/// @param entity Element to restore.
/// @return Whether there were any.
bool RemoveFilterAnimation(Registry& registry, Entity entity);

}  // namespace donner::svg::components
