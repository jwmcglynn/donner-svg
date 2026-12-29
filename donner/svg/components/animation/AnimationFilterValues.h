#pragma once
/// @file
/// What the animation system reads from filter elements. A build without filters links
/// implementations that find no filter element, as \ref FilterSupport.h describes.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"
#include "donner/svg/components/animation/AnimationInheritedValue.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"

namespace donner::svg::components {

/// Whether \p target is a filter primitive.
/// @param registry Document storage.
/// @param target Element to read.
bool IsFilterPrimitive(const Registry& registry, Entity target);

/** The value that an animation of a filter element's region attribute starts from.
 * @param registry Document storage with write access held.
 * @param target Animation target.
 * @param name Attribute name.
 * @param budget Budget to charge.
 * @param readReference Reads the filter that a \ref xml_filter inherits from.
 * @return The value, or nullopt if \p name is no region attribute of \p target or a filter
 *   primitive does not set it.
 */
std::optional<std::string> FilterRegionBaseValue(Registry& registry, Entity target,
                                                 std::string_view name,
                                                 AnimationResourceBudget& budget,
                                                 InheritanceReferenceReader readReference);

/** The value that an animation of another attribute of a filter element starts from.
 * @param registry Document storage with write access held.
 * @param target Animation target.
 * @param name Attribute name.
 * @param budget Budget to charge. An empty string is returned when it is exhausted.
 * @return The value, or nullopt if \p target has no such filter attribute.
 */
std::optional<std::string> FilterAttributeBaseValue(Registry& registry, Entity target,
                                                    std::string_view name,
                                                    AnimationResourceBudget& budget);

/** Whether the region of a filter element is relative to the bounding box of the filtered element.
 * @param registry Document storage with write access held.
 * @param target Animation target.
 * @param budget Budget to charge.
 * @param readReference Reads the filter that a \ref xml_filter inherits from.
 * @return nullopt if \p target is not a filter element.
 */
std::optional<bool> FilterUsesBoundingBoxUnits(Registry& registry, Entity target,
                                               AnimationResourceBudget& budget,
                                               InheritanceReferenceReader readReference);

/// Whether \p name is a numeric filter attribute of \p target.
/// @param registry Document storage with write access held.
/// @param target Animation target.
/// @param name Attribute name.
bool HasFilterNumber(Registry& registry, Entity target, std::string_view name);

/// The most numbers to keep of a value of \p name if it is a number list of the filter element
/// \p target, or zero.
/// @param registry Document storage.
/// @param target Animation target.
/// @param name Attribute name.
std::size_t FilterListCapacity(const Registry& registry, Entity target, std::string_view name);

/// The largest number of the filter attribute `order`.
int MaximumFilterOrder();

/// The `href` of a \ref xml_filter or \ref xml_feImage element, or nullopt.
/// @param registry Document storage.
/// @param target Element to read.
std::optional<RcString> FilterReferenceValue(const Registry& registry, Entity target);

}  // namespace donner::svg::components
