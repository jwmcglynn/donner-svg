#pragma once
/// @file

#include "donner/base/EcsRegistry.h"
#include "donner/svg/core/AccessibilityTree.h"

namespace donner::svg::components {

/**
 * Computes the accessibility tree of a document, following the SVG Accessibility API Mappings, the
 * Accessible Name and Description Computation, and WAI-ARIA 1.2.
 *
 * The system reads the computed styles, geometry, text and shadow trees of the current render tree
 * and does not compute them again.
 *
 * @ingroup ecs_systems
 * @see https://www.w3.org/TR/svg-aam-1.0/
 * @see https://www.w3.org/TR/accname-1.2/
 */
class AccessibilitySystem {
public:
  /**
   * Compute the accessibility tree.
   *
   * @param registry Registry of a document whose render tree is up to date.
   * @return Values that do not refer to \p registry.
   */
  AccessibilityTree createTree(Registry& registry) const;
};

}  // namespace donner::svg::components
