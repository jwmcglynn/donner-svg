#pragma once
/// @file

#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Add `document` and the classes of the DOM to the global object.
 *
 * \ref DomObjects::start has to be called before.
 *
 * @param context Context of the engine.
 * @return Whether there was enough memory. If not, an exception can be pending.
 */
bool AddDomFunctions(JSContext* context);

}  // namespace donner::script
