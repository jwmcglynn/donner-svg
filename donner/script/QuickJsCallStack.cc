/// @file
/// The values here are provisional. They are calculated from the size of the functions in the
/// compiled module and from the source code of browsers, not measured, so that twice the normal
/// limit should fit into the stack that a script finds. `script-call-stack.spec.ts` measures the
/// real depths.

#include "donner/script/QuickJsCallStack.h"

namespace {

/// What each active function of the engine counts for. A browser reserves room for the registers of
/// each call, and for each local variable. Most functions here have few variables, so one value
/// fits them. The parser of nested classes sets it: its functions need the most in proportion.
constexpr int kBytesPerCall = 872;

/// What `JS_CallInternal` counts for in addition. It has several times as many local variables as
/// other functions, and each call of a script function needs it.
constexpr int kMoreBytesForCallInternal = 300;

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
