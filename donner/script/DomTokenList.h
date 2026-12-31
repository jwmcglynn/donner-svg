#pragma once
/// @file

#include "donner/script/ClassBuilder.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Create the class `DOMTokenList`, and add `classList` to elements.
 *
 * @param builder Creates the class.
 * @param element Prototype of the elements.
 */
void AddTokenListFunctions(ClassBuilder& builder, JSValueConst element);

/// Get the functions that give the objects of the class `DOMTokenList` a read-only property for
/// each index.
JSClassExoticMethods& TokenListIndexes();

}  // namespace donner::script
