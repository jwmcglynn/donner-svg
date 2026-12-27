/// @file
/// Stands in for a second copy of libwebp in the program: these are its names for the decoder entry
/// point and the allocator, and none of them works.

#include <cstddef>
#include <cstdint>

extern "C" {

std::uint8_t* WebPDecodeRGBAInto(const std::uint8_t*, std::size_t, std::uint8_t*, std::size_t,
                                 int) {
  return nullptr;
}

int WebPGetFeaturesInternal(const std::uint8_t*, std::size_t, void*, int) {
  return 1;
}

void* WebPSafeMalloc(std::uint64_t, std::size_t) {
  return nullptr;
}

void* WebPSafeCalloc(std::uint64_t, std::size_t) {
  return nullptr;
}

void WebPSafeFree(void*) {}
}
