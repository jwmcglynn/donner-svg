#include "donner/script/QuickJsCallStack.h"

extern "C" {

thread_local constinit int donner_quickjs_active_calls = 0;

void __cyg_profile_func_enter(void* /*function*/, void* /*caller*/) {
  ++donner_quickjs_active_calls;
}

void __cyg_profile_func_exit(void* /*function*/, void* /*caller*/) {
  --donner_quickjs_active_calls;
}

/// The compiler passes the caller's address to the functions above, and asks this function for it.
/// The one in Emscripten builds a stack trace in JavaScript, which makes each call many times
/// slower. Nothing in Donner needs the address.
void* emscripten_return_address(int /*level*/) {
  return nullptr;
}

}  // extern "C"
