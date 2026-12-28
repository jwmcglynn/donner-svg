#pragma once
/// @file

#include "donner/script/ClassBuilder.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Add the functions of `EventTarget` and the classes of events.
 *
 * @param builder Creates the classes.
 * @param eventTarget Prototype of `EventTarget`.
 */
void AddEventFunctions(ClassBuilder& builder, JSValueConst eventTarget);

}  // namespace donner::script
