#pragma once
/// @file
/// Force-included into every libwebp source file that Donner builds, in C.

// INVARIANT: libwebp chooses its pixel functions on first use, and this guards the choice with a
// lock. Without it, first decodes on two threads race. Donner does not ask for worker threads, so
// none starts.
#define WEBP_USE_THREAD

/// Drops the pixel formats and scaling code that the decoder never calls.
#define WEBP_REDUCE_SIZE
#define WEBP_REDUCE_CSP

// INVARIANT: Only the *_sse41.c files are compiled for SSE4.1. The others select those functions at
// run time, but only with this definition.
#if defined(__x86_64__) && !defined(DONNER_WEBP_NO_SSE41)
#define WEBP_HAVE_SSE41
#endif

#include <stdint.h>
#include <stdlib.h>

#include "donner/svg/resources/WebpLibrarySymbols.h"

// INVARIANT: Rename these two in the object files. libwebp defines macros with these names itself,
// so a macro cannot rename them.
struct VP8BitReader;
#define DONNER_WEBP_STRING2(text) #text
#define DONNER_WEBP_STRING(text) DONNER_WEBP_STRING2(text)
#define DONNER_WEBP_SYMBOL(name) \
  __asm__(DONNER_WEBP_STRING(__USER_LABEL_PREFIX__) "donner_libwebp_" #name)
uint32_t VP8GetValue(struct VP8BitReader* reader, int bits) DONNER_WEBP_SYMBOL(VP8GetValue);
int32_t VP8GetSignedValue(struct VP8BitReader* reader, int bits)
    DONNER_WEBP_SYMBOL(VP8GetSignedValue);

void* DonnerWebpMalloc(size_t size);
void* DonnerWebpCalloc(size_t count, size_t size);
void DonnerWebpFree(void* pointer);

#define malloc DonnerWebpMalloc
#define calloc DonnerWebpCalloc
#define free DonnerWebpFree
