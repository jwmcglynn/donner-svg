#pragma once
/// @file

#include "donner/script/ClassBuilder.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Add `style` to elements, with the properties and functions of `CSSStyleDeclaration`.
 *
 * @param builder Creates the class.
 * @param element Prototype of the elements.
 */
void AddStyleFunctions(ClassBuilder& builder, JSValueConst element);

}  // namespace donner::script
