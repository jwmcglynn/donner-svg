#pragma once
/// @file

#include "donner/svg/core/AccessibilityTree.h"

namespace donner::svg {

class SVGDocument;

/**
 * Compute what a document exposes to assistive technology, so that a host can provide it through
 * the accessibility API of its platform.
 *
 * The tree has the outermost \ref xml_svg, text, links, and every other rendered element that the
 * author gives a meaning with a child \ref xml_title or \ref xml_desc, a `role`, a WAI-ARIA
 * attribute or `tabindex`. The content of an element without a node of its own belongs to the
 * nearest ancestor that has one.
 *
 * ```cpp
 * const AccessibilityTree tree = ComputeAccessibilityTree(document);
 * for (const AccessibilityNode& node : tree.nodes) {
 *   std::cout << node.role << ": " << node.name << "\n";
 * }
 * ```
 *
 * The result reflects the attributes and styles of the document at this time. Call this function
 * again after a change. WAI-ARIA attributes have their authored values, even if an animation
 * targets them. Content that \ref xml_use refers to in another file is not included.
 *
 * The query does not know which element has the focus, so an element with `tabindex="-1"` inside of
 * `aria-hidden` content is left out even while it has the focus.
 *
 * Names, references, and the bounds of reused content and of the parts of texts have a fixed work
 * limit, for a document that would otherwise take too long; see \ref AccessibilityTree::complete.
 *
 * @param document Document to read. Its styles and layout are computed if they are out of date.
 * @return A snapshot that does not refer to \p document.
 */
AccessibilityTree ComputeAccessibilityTree(const SVGDocument& document);

}  // namespace donner::svg
