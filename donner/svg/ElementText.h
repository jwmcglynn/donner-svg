#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/Expected.h"
#include "donner/base/RcString.h"
#include "donner/base/xml/components/TreeObserver.h"

namespace donner::svg::details {

/**
 * Check whether \p element can store \p bytes of text as its only content.
 *
 * @param element Element that would get the text.
 * @param bytes Size of the text.
 * @return Why it cannot, or std::nullopt if it can.
 */
std::optional<RcString> WhyTextCannotBeStored(EntityHandle element, std::size_t bytes);

/**
 * Remove all child nodes of \p element from the tree and store \p text as its only content. Does
 * not change the source text.
 *
 * @param element Element for which \ref WhyTextCannotBeStored has no objection.
 * @param text New text. An element that cannot store text accepts only an empty one.
 */
void ReplaceContentWithText(EntityHandle element, const RcString& text);

/**
 * Make \p changes and then add a node with \p text at the end of \p element, as one change of a
 * document with an observer.
 *
 * @param element Element that gets the text.
 * @param changes Changes to make before.
 * @param text New text. An empty text adds no node.
 * @return The error if the observer refuses the change. Then nothing has changed.
 */
Expected<void, DomError> ExecuteChangesAndAppendText(
    EntityHandle element, std::vector<donner::components::TreeChange> changes,
    const RcString& text);

}  // namespace donner::svg::details
