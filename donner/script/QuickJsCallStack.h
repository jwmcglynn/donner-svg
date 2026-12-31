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
/// `__cyg_profile_func_enter` and `__cyg_profile_func_exit` for each of its functions. They count
/// the functions that have not returned. With this header, the engine sees each of them as
/// \ref DONNER_QUICKJS_BYTES_PER_CALL more bytes of stack.

#ifdef __cplusplus
extern "C" thread_local constinit int donner_quickjs_active_calls;
#else
extern _Thread_local int donner_quickjs_active_calls;
#endif

/// Stack that each active function of the engine counts for. With this value and the default limit,
/// every way to call without end that `script_call_stack_test` knows stops before it needs half of
/// what browsers have.
#define DONNER_QUICKJS_BYTES_PER_CALL 128

#ifndef __cplusplus
#define __builtin_frame_address(level)     \
  ((char*)__builtin_frame_address(level) - \
   donner_quickjs_active_calls * DONNER_QUICKJS_BYTES_PER_CALL)
#endif
