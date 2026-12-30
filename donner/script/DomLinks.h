#pragma once
/// @file

#include "donner/script/ClassBuilder.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Create the class `SVGAElement` for `a` elements. Call \ref AddTokenListFunctions before.
 *
 * @param builder Creates the class.
 * @param svgElement Prototype of the other SVG elements.
 */
void AddLinkFunctions(ClassBuilder& builder, JSValueConst svgElement);

}  // namespace donner::script
