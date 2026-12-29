#pragma once
/// @file

#include <string>

#include "donner/css/Declaration.h"

namespace donner::svg {

/**
 * Get the text of a value as browsers show it to scripts, for example in `element.style`. The text
 * parses as the same value again.
 *
 * @param declaration A declaration that \ref PropertyRegistry::supportsStyleAttributeDeclaration
 *   accepts, or one of a property that Donner does not know.
 * @return The value without `!important`. Parts that have no canonical text here stay as written.
 * @see https://www.w3.org/TR/cssom-1/#serialize-a-css-value
 */
std::string SerializePropertyValue(const css::Declaration& declaration);

}  // namespace donner::svg
