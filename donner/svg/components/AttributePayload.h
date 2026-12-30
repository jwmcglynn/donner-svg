#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/xml/XMLQualifiedName.h"

namespace donner::svg::components {

/**
 * Marks an element that is in the document without room for its attributes in the \ref
 * ParsedPayloadResourceBudget. As in a document that is parsed, it has neither the values of its
 * attributes nor contents. An element that is marked when the outermost \ref DocumentMutationBatch
 * ends gets both if there is room for them then, and loses both otherwise.
 */
struct NoAttributeRoomComponent {
  /// Whether the values and the contents of the element were removed. It can get new ones after
  /// that, and then it has bytes in the budget.
  bool isEmptied = false;
};

/**
 * Estimate the bytes of the parsed attributes of \p element, as it is or after an edit.
 *
 * @param element Element whose attributes are measured.
 * @param editedName Name of an attribute that is set or removed, if any.
 * @param newValue New value of \p editedName, or \c std::nullopt if it is removed.
 * @return The bytes, or \c std::nullopt if they overflow.
 */
std::optional<std::size_t> AttributePayloadBytes(
    EntityHandle element, const std::optional<xml::XMLQualifiedNameRef>& editedName = std::nullopt,
    std::optional<std::string_view> newValue = std::nullopt);

/**
 * Reserve the bytes of the attributes that \p element has now, or mark it with \ref
 * NoAttributeRoomComponent if they do not fit. The bytes stay reserved until the element is
 * destroyed, also if it is removed from the document. Does nothing for an element outside of the
 * document tree.
 *
 * @param element Element whose attributes were set, or that was inserted.
 * @return False if the attributes do not fit.
 */
bool ReserveAttributes(EntityHandle element);

}  // namespace donner::svg::components
