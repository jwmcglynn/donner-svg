#pragma once
/// @file

#include <cstddef>
#include <optional>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"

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

}  // namespace donner::svg::details
