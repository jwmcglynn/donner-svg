#pragma once
/// @file

#include <string_view>

#include "donner/script/ClassBuilder.h"
#include "donner/script/QuickJsSymbols.h"
#include "donner/svg/DomEvent.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Add the functions of `EventTarget` and the classes of events.
 *
 * @param builder Creates the classes.
 * @param eventTarget Prototype of `EventTarget`.
 */
void AddEventFunctions(ClassBuilder& builder, JSValueConst eventTarget);

/**
 * Run the text of an event attribute. See \ref DomBindings::runEventAttribute.
 *
 * @param context Context of the engine.
 * @param event The event.
 * @param code Text of the attribute.
 * @return Whether there was no exception.
 */
bool RunEventAttribute(JSContext* context, svg::DomEvent& event, std::string_view code);

}  // namespace donner::script
