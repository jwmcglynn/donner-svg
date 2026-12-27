#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/RcString.h"
#include "donner/svg/core/AccessibilityRole.h"

namespace donner::svg {

/// A WAI-ARIA state or property that the role of an \ref AccessibilityNode supports.
struct AccessibilityAttribute {
  /// Attribute name, such as "aria-checked".
  RcString name;
  /// Value as authored. It is not checked against the values that WAI-ARIA defines.
  RcString value;
  /// For an attribute that refers to other elements, such as `aria-controls`, the indices in
  /// \ref AccessibilityTree::nodes of those that have a node, in the order of the attribute.
  std::vector<std::size_t> targets;

  /// Equality operator.
  bool operator==(const AccessibilityAttribute& other) const = default;
};

/// One object that a host exposes to a platform accessibility API.
struct AccessibilityNode {
  /// What the object is.
  AccessibilityRole role = AccessibilityRole::Generic;
  /// Computed accessible name, or the text of a \ref AccessibilityRole::StaticText node.
  std::string name;
  /// Computed accessible description.
  std::string description;
  /// States and properties in alphabetical order. `aria-label`, `aria-description` and
  /// `aria-hidden` are not listed: \ref name, \ref description and the tree itself reflect them.
  std::vector<AccessibilityAttribute> attributes;
  /// The `id` attribute of the element. Each instance of an element that is reused by \ref xml_use
  /// has the same ID. Empty for text.
  RcString elementId;
  /// Whether the element can take focus: it is a link or has a valid `tabindex` attribute.
  bool focusable = false;
  /// Bounds in document coordinates, without strokes, as for \ref SVGGeometryElement::worldBounds.
  /// Those of a container enclose its rendered content. Text has the bounds of the element that
  /// contains it. Not set for an element without geometry, such as an empty \ref xml_g, for text in
  /// a vertical writing mode, for a part of a text that is reused by \ref xml_use, or for text in a
  /// build without text support. The bounds of a container leave out content without bounds.
  std::optional<Box2d> worldBounds;
  /// Index of the parent in \ref AccessibilityTree::nodes, or \c std::nullopt at the top level.
  std::optional<std::size_t> parent;
  /// Indices of the children in \ref AccessibilityTree::nodes, in document order.
  std::vector<std::size_t> children;

  /// Equality operator.
  bool operator==(const AccessibilityNode& other) const = default;
};

/// Snapshot of the accessible content of a document. It does not follow later changes.
struct AccessibilityTree {
  /// All nodes in document order, so that a parent comes before its children. Empty if the document
  /// has no accessible content. The first node is usually the outermost \ref xml_svg, but one that
  /// is hidden with `aria-hidden` leaves its focusable content at the top level.
  std::vector<AccessibilityNode> nodes;
  /// False if the document exceeded a processing limit. Names, descriptions, references and
  /// bounds that were not computed are then missing, and so are elements that need them to have a
  /// node, and text in further instances of an element. Text that is not drawn because it exceeded
  /// a limit of the parser, which reports a warning, has no bounds and does not change this value.
  bool complete = true;

  /// Equality operator.
  bool operator==(const AccessibilityTree& other) const = default;
};

/**
 * Ostream output operator for \ref AccessibilityTree, outputs one line per node, indented by depth.
 *
 * @param os Output stream.
 * @param tree Tree to output.
 */
std::ostream& operator<<(std::ostream& os, const AccessibilityTree& tree);

}  // namespace donner::svg
