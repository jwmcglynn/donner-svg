#pragma once
/// @file
/// \ref donner::svg::WebpWorkingMemory, the limit on the memory libwebp uses while it decodes.

#include <cstddef>

namespace donner::svg {

/**
 * Bounds the heap memory that libwebp holds at any one time during a decode on the current thread.
 *
 * libwebp allocates through the functions at the end of this file. They count the live bytes of the
 * innermost `WebpWorkingMemory` on the thread and return null instead of passing its limit, which
 * libwebp reports as a failed decode. Without one on the thread every allocation fails.
 *
 * The pixels that the decode writes belong to the caller and are not counted. Scopes nest, and each
 * libwebp call must free within a scope what it allocated in it.
 */
class WebpWorkingMemory {
public:
  /// Largest limit \ref LimitForDimensions returns. Together with the largest decoded image, 64 MiB
  /// by default, it takes half of the browser editor's fixed heap.
  static constexpr std::size_t kMaximumBytes = 128u * 1024u * 1024u;

  /**
   * Returns the most memory that libwebp needs for a file its encoder writes at these dimensions,
   * lossless or lossy, with or without alpha, but at most \ref kMaximumBytes.
   *
   * @param width Width in pixels, positive.
   * @param height Height in pixels, positive.
   */
  static std::size_t LimitForDimensions(int width, int height);

  /// Starts counting on this thread. \p limit is the most bytes held at any one time.
  explicit WebpWorkingMemory(std::size_t limit);

  /// Returns to the enclosing scope, if there is one.
  ~WebpWorkingMemory();

  WebpWorkingMemory(const WebpWorkingMemory&) = delete;
  WebpWorkingMemory& operator=(const WebpWorkingMemory&) = delete;
  WebpWorkingMemory(WebpWorkingMemory&&) = delete;
  WebpWorkingMemory& operator=(WebpWorkingMemory&&) = delete;

  /// Bytes held now: zero before and after every decode.
  std::size_t usedBytes() const { return usedBytes_; }

  /// Most bytes held at any one time so far.
  std::size_t peakBytes() const { return peakBytes_; }

  /// True once an allocation was refused.
  bool refused() const { return refused_; }

  /// Allocates \p size bytes, zeroed if \p zeroed, or returns null.
  static void* Allocate(std::size_t size, bool zeroed);

  /// Frees \p pointer, which came from \ref Allocate or is null.
  static void Free(void* pointer);

private:
  const std::size_t limit_;
  std::size_t usedBytes_ = 0;
  std::size_t peakBytes_ = 0;
  bool refused_ = false;
  WebpWorkingMemory* const enclosing_;
};

}  // namespace donner::svg

extern "C" {
/// `malloc` as libwebp calls it.
void* DonnerWebpMalloc(std::size_t size);
/// `calloc` as libwebp calls it.
void* DonnerWebpCalloc(std::size_t count, std::size_t size);
/// `free` as libwebp calls it.
void DonnerWebpFree(void* pointer);
}
