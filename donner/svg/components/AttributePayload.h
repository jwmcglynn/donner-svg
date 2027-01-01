#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/graph/Reference.h"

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
 * Marks each element in the document that has a \ref NoAttributeRoomComponent. A removed element
 * keeps that component but not this one, so that the elements with this tag can be counted without
 * a look at the removed ones. \ref UpdateAttributeRoomTag keeps it correct.
 */
struct AttachedWithoutAttributesTag {};

/// Add or remove the \ref AttachedWithoutAttributesTag of \p element. Call this whenever the
/// element gets or loses its \ref NoAttributeRoomComponent, and whenever it is attached or
/// detached.
/// @param element Element that changed.
void UpdateAttributeRoomTag(EntityHandle element);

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

/// Whether an element in the document has no room for its attributes, see \ref
/// NoAttributeRoomComponent. The work does not depend on the number of such elements, so this can
/// be called for each reference.
/// @param registry Document registry.
bool HasElementWithoutAttributes(Registry& registry);

/**
 * Whether an element in the document can have lost the id \p id, because it has no room for its
 * attributes. No element knows which id it lost, so this is true for each id that no element has.
 *
 * @param registry Document registry.
 * @param id Id that a reference names.
 */
bool IsIdLost(Registry& registry, const RcString& id);

/// Whether the document lost rules of a style sheet to a limit. Either there was no room for the
/// contents or the attributes of a `<style>`, or a style sheet lost rules as of the last style
/// pass, see \ref RenderTreeState::lacksStylesheetRules. The rules can have been for any element.
/// This looks at each element that lost its attributes or its contents, so call it once for a pass
/// and not for each element.
/// @param registry Document registry.
bool HasLostStylesheet(Registry& registry);

/// Whether \p reference names an element of the same document and finds none, and \ref IsIdLost.
/// @param registry Document registry.
/// @param reference Reference to resolve.
bool IsReferenceLost(Registry& registry, const Reference& reference);

}  // namespace donner::svg::components
