#pragma once
/// @file
/// Internal bridge letting the editor apply transient per-frame transform previews without
/// touching document source text or including ECS component headers.

#include <cstdint>
#include <string_view>

#include "donner/base/Transform.h"
#include "donner/svg/SVGElement.h"

namespace donner::svg::internal {

/// Where the winning declaration of a property of an element comes from.
enum class CssCascade : std::uint8_t {
  None,       ///< A presentation attribute, or the property is not set.
  Normal,     ///< A CSS rule or the inline style, without `!important`.
  Important,  ///< A CSS rule or the inline style, with `!important`.
};

/// Apply a transient parent-space transform override to \p element without mutating document
/// source text, and invalidate layout and render-tree caches.
void SetTransientElementTransform(const SVGElement& element, const Transform2d& parentFromEntity);

/// Clear any transient override-specificity transform on \p element, restore its authored
/// `transform` presentation attribute at presentation specificity if present, and invalidate
/// layout and render-tree caches.
void ClearTransientElementTransform(const SVGElement& element);

/// Put back the transform that \p element has without animation if the last render presented an
/// animated one, as every edit of the element does. Call this before reading a transform that an
/// edit builds on. The next render that prepares the document presents the animation again.
void RestoreUnanimatedTransform(const SVGElement& element);

/// Classify \p element's winning declaration of \p name, a property with a presentation attribute
/// that only some elements use, such as `transform` or `width`.
[[nodiscard]] CssCascade ClassifyCssCascadedProperty(const SVGElement& element,
                                                     std::string_view name);

/// Classify \p element's winning `transform` declaration in one style computation.
[[nodiscard]] CssCascade ClassifyCssCascadedTransform(const SVGElement& element);

/// Return true when \p element's computed style contains a `transform` declaration from a CSS
/// rule or inline `style` attribute (rather than the `transform` presentation attribute).
[[nodiscard]] bool HasCssCascadedTransform(const SVGElement& element);

}  // namespace donner::svg::internal
