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
/// as more bytes of its own stack.

#ifdef __cplusplus
/// Bytes that the active functions of the engine count for, on this thread.
extern "C" thread_local constinit int donner_quickjs_call_bytes;

/// The address of the engine's `JS_CallInternal`.
extern "C" const void* const donner_quickjs_call_internal;
#else
extern _Thread_local int donner_quickjs_call_bytes;

#define __builtin_frame_address(level) \
  ((char*)__builtin_frame_address(level) - donner_quickjs_call_bytes)
#endif
