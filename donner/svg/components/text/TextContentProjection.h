#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <string>

#include "donner/base/EcsRegistry.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/text/TextComponent.h"

namespace donner::svg::components {

/**
 * Replace the direct text of \p text with the text and CDATA children of \p element, split into
 * chunks at its child elements.
 *
 * @param text Component to update.
 * @param element Element whose children are read. It can be one without an XML node.
 * @param contentBytes Total size of the text and CDATA children, reserved up front.
 */
void ProjectDirectText(TextComponent& text, EntityHandle element, std::size_t contentBytes);

/**
 * Returns true if \p child separates the direct text around it into two chunks. Elements do,
 * including those created without an XML node; text, CDATA and comment nodes do not.
 *
 * @param child Child of a text content element.
 */
bool SplitsDirectText(EntityHandle child);

/**
 * Set the \ref TextPartsOverLimitComponent of \p element if its text has too many parts. This reads
 * all children, so do it only if the element does not have the component.
 *
 * @param element Element with a \ref TextComponent.
 * @param maximumParts The most parts that the text can have.
 */
void CountPartsOverLimit(EntityHandle element, std::size_t maximumParts);

/**
 * Calls \p func for each child of \p element that separates its direct text, in order.
 *
 * @param element Text content element.
 * @param func Function that takes the child's \ref EntityHandle.
 */
template <typename Func>
void ForAllChildrenSplittingText(EntityHandle element, const Func& func) {
  donner::components::ForAllChildren(element, [&func](EntityHandle child) {
    if (SplitsDirectText(child)) {
      func(child);
    }
  });
}

/**
 * Get the next child of an element that separates its direct text, for walks that keep their own
 * stack. The order is that of \ref ForAllChildrenSplittingText.
 *
 * @param registry Registry of the element.
 * @param node The element if \p fromParent is set, or else the child to continue after.
 * @param fromParent Whether to start at the first child of \p node.
 * @return The child, or \c entt::null if there are no more.
 */
Entity NextChildSplittingText(Registry& registry, Entity node, bool fromParent);

/**
 * Get the value of \p node if it is a text or CDATA node.
 *
 * @param node Child of an element.
 */
std::optional<RcString> TextNodeValue(EntityHandle node);

/**
 * Get the text of an element and its descendants in document order.
 *
 * @param element Element to read.
 * @param remainingWork If set, what the call can spend: 16 for each node and 1 for each byte of
 *   text. When that is not enough, it becomes zero and the text ends early.
 */
std::string ReadTextContent(EntityHandle element, std::size_t* remainingWork = nullptr);

/**
 * Put all direct text of \p element before its child elements, so that text added next follows
 * them.
 *
 * @param element Element with a \ref TextComponent.
 */
void PlaceTextBeforeChildren(EntityHandle element);

/**
 * Set where \p child, which has just been inserted, splits the direct text of its parent. Takes
 * constant time for a child element inserted next to another one or at the end. Does nothing if the
 * parent has no text, has too many parts to use it, or \p child does not split it.
 *
 * Removing a child needs no counterpart: the text on both sides then lies between the same
 * children.
 *
 * @param child Inserted node.
 * @return true if the chunk position was updated in place, or false when \p child was inserted
 *   between direct text/CDATA siblings in the same chunk and the caller must re-project the parent.
 */
bool SplitDirectTextAtInsertedChild(EntityHandle child);

/**
 * Let \p newChild split the text of its parent where \p oldChild did.
 *
 * @param newChild Node that has just replaced \p oldChild.
 * @param oldChild Replaced node.
 * @return true if the chunk position was updated in place, or false when the caller must
 *   re-project the parent.
 */
bool SplitDirectTextAtReplacedChild(EntityHandle newChild, EntityHandle oldChild);

/**
 * Get the direct text of an element between two child elements.
 *
 * @param text Text of the element.
 * @param begin First chunk.
 * @param end Chunk after the last one.
 */
RcString JoinTextChunks(const TextComponent& text, std::size_t begin, std::size_t end);

/**
 * Get the index of the first chunk after \p child.
 *
 * @param text Text of the parent.
 * @param child Child element that splits the text.
 * @param previous Result for the child element before \p child, or 0 for the first one.
 */
std::size_t FirstChunkAfterChild(const TextComponent& text, EntityHandle child,
                                 std::size_t previous);

}  // namespace donner::svg::components
