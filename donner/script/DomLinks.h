#pragma once
/// @file

#include "donner/script/ClassBuilder.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Add the properties of a link to `SVGAElement`. Call \ref AddTokenListFunctions and
 * \ref AddElementClasses before.
 *
 * @param builder Adds the properties.
 */
void AddLinkFunctions(ClassBuilder& builder);

}  // namespace donner::script
