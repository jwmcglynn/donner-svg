#pragma once
/// @file
/// Lets the script engine limit how deep it calls in WebAssembly.
///
/// The engine measures the stack by the address of a local variable. In WebAssembly, that is only
/// the stack in linear memory. The browser keeps another one for the calls themselves, which no
/// program can measure, and stops the module if it overflows. Some functions of the engine that
/// call themselves, such as the parser, need much more of it than of the stack in linear memory.
///
/// So the engine is compiled with `-finstrument-functions-after-inlining`, which calls
/// `__cyg_profile_func_enter` and `__cyg_profile_func_exit` for each of its functions. They add up
/// what the functions that have not returned count for. With this header, the engine sees the sum
/// as more bytes of its own stack. Donner's functions are not compiled that way. \ref
/// donner::script::ScopedDonnerCall counts a call from the engine into Donner as a whole.

#ifdef __cplusplus
#include <cstddef>

struct JSContext;

/// Bytes that the active functions of the engine count for, on this thread.
extern "C" thread_local constinit int donner_quickjs_call_bytes;

/// The address of the engine's `JS_CallInternal`.
extern "C" const void* const donner_quickjs_call_internal;

/// Check that \p bytes of the engine's stack are left. If not, throws the same error as the engine
/// does for calls that go too deep, and returns -1. Otherwise returns 0.
extern "C" int donner_quickjs_check_stack(JSContext* context, std::size_t bytes);

namespace donner::script {

/**
 * Counts a call from the engine into Donner, for as long as this object exists.
 *
 * Scripts can call a function of Donner that calls a function of the script, for example by sending
 * an event to a listener. If they do that without end, the engine has to see what the functions of
 * Donner need.
 */
class ScopedDonnerCall {
public:
  /// Count the call if the engine has enough stack left for it. If not, throws a `RangeError`.
  explicit ScopedDonnerCall(JSContext* context);

  /// Stop counting it.
  ~ScopedDonnerCall();

  ScopedDonnerCall(const ScopedDonnerCall&) = delete;
  ScopedDonnerCall& operator=(const ScopedDonnerCall&) = delete;

  /// Whether the call can start. If not, it must return the exception.
  explicit operator bool() const { return isCounted_; }

private:
  bool isCounted_;
};

}  // namespace donner::script
#else
extern _Thread_local int donner_quickjs_call_bytes;

#define __builtin_frame_address(level) \
  ((char*)__builtin_frame_address(level) - donner_quickjs_call_bytes)
#endif
