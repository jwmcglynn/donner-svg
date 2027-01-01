/// @file
/// The values here are calculated from the size of the functions in the compiled modules and from
/// the source code of browsers, so that twice the normal limit fits into the stack that a script
/// finds. They leave about 5% more room than the calculation asks for, because the functions can
/// change. `script-call-stack.spec.ts` checks in each browser that scripts can go at least twice as
/// deep as the limit allows.

#include "donner/script/QuickJsCallStack.h"

namespace {

/// What each active function of the engine counts for. A browser reserves room for the registers of
/// each call, and for each local variable. Most functions here have few variables, so one value
/// fits them. The parser of nested classes sets it: its functions need the most in proportion.
constexpr int kBytesPerCall = 1024;

/// What `JS_CallInternal` counts for in addition. It has several times as many local variables as
/// other functions, and each call of a script function needs it.
constexpr int kMoreBytesForCallInternal = 400;

/// What a call from the engine into Donner counts for. It has to be enough for all functions of
/// Donner between a function of the script and the next one. Moving the focus sets it, which takes
/// the focus from another element first and sends that element an event. That way goes through
/// `DocumentFocus`, `DomEvent`, the listeners in `DomEvents.cc` and `ScriptEngine::call()`. If a
/// change adds a function there or makes one much larger, this value needs a new calculation. Today
/// it has to be at least 13,790 by calculation.
///
/// Functions that call no script can need more, but they end before the next ones start. They use
/// the stack that the limit leaves free.
constexpr int kBytesPerDonnerCall = 14656;

int BytesOf(const void* function) {
  return function == donner_quickjs_call_internal ? kBytesPerCall + kMoreBytesForCallInternal
                                                  : kBytesPerCall;
}

}  // namespace

extern "C" {

thread_local constinit int donner_quickjs_call_bytes = 0;

void __cyg_profile_func_enter(void* function, void* /*caller*/) {
  donner_quickjs_call_bytes += BytesOf(function);
}

void __cyg_profile_func_exit(void* function, void* /*caller*/) {
  donner_quickjs_call_bytes -= BytesOf(function);
}

/// The compiler passes the caller's address to the functions above, and asks this function for it.
/// The one in Emscripten builds a stack trace in JavaScript, which makes each call many times
/// slower. Nothing in Donner needs the address.
void* emscripten_return_address(int /*level*/) {
  return nullptr;
}

}  // extern "C"

namespace donner::script {

ScopedDonnerCall::ScopedDonnerCall(JSContext* context)
    : isCounted_(donner_quickjs_check_stack(context, kBytesPerDonnerCall) == 0) {
  if (isCounted_) {
    donner_quickjs_call_bytes += kBytesPerDonnerCall;
  }
}

ScopedDonnerCall::~ScopedDonnerCall() {
  if (isCounted_) {
    donner_quickjs_call_bytes -= kBytesPerDonnerCall;
  }
}

}  // namespace donner::script
