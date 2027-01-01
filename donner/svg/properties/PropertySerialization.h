#pragma once
/// @file
/// Text of CSS values, as scripts see it. The functions for one value only write it. A caller that
/// needs a computed value, for example an absolute length or a clamped opacity, computes it first.

#include <cstdint>
#include <string>

#include "donner/base/Length.h"
#include "donner/css/Color.h"
#include "donner/css/Declaration.h"
#include "donner/svg/core/PaintOrder.h"

namespace donner::svg {

/// Get the text of a number, with up to 15 significant digits. This hides the rounding error of a
/// calculation, so 33.3 / 100 gives `0.333`.
std::string SerializeNumber(double value);

/// Get the text of a length or percentage, for example `4px`. The length must not have an
/// expression that needs a context, see \ref Length::hasMathExpr.
std::string SerializeLength(const Lengthd& length);

/// Get the text of a color, `rgb(255, 0, 0)` or `rgba(255, 0, 0, 0.5)`.
/// @see https://www.w3.org/TR/css-color-4/#serializing-sRGB-values
std::string SerializeColor(css::RGBA color);

/// Get the shortest text of a `paint-order`, for example `stroke`.
std::string SerializePaintOrder(const PaintOrder& value);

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

/// Number of component values that this thread gave a canonical text, for tests of the cost.
std::uint64_t PropertySerializationReadsForTesting();

}  // namespace donner::svg
