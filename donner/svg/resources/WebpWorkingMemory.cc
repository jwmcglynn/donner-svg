#include "donner/svg/resources/WebpWorkingMemory.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <limits>

namespace donner::svg {

namespace {

thread_local WebpWorkingMemory* activeWorkingMemory = nullptr;

/// Precedes each allocation and keeps the memory after it aligned for any type.
struct alignas(std::max_align_t) AllocationHeader {
  std::size_t totalSize;
};

}  // namespace

std::size_t WebpWorkingMemory::LimitForDimensions(int width, int height) {
  const std::uint64_t w = static_cast<std::uint64_t>(width);
  const std::uint64_t h = static_cast<std::uint64_t>(height);
  // INVARIANT: The terms below must cover what libwebp allocates for a file that its encoder
  // writes, or valid images fail to decode. A higher limit gives a hostile file more memory.
  // - Blocks: the smallest block that a lossless file's transforms and code groups can cover is 4x4
  //   pixels.
  // - Pixels: a lossless image is held as ARGB, and a separate alpha plane takes one more byte per
  //   pixel.
  // - Per block: two transforms and the code group index each hold one ARGB value.
  // - Per column: lossless output rows (17 ARGB values) and the lossy decoder's macroblock rows
  //   (about 100 bytes).
  // - Fixed: decoder state, color caches and the tables of the nested images.
  // - Code groups: code tables and their headers, for as many groups as libwebp's encoder writes.
  const std::uint64_t blocks = ((w + 3) / 4) * ((h + 3) / 4);

  constexpr std::uint64_t kBytesPerPixel = 5;
  constexpr std::uint64_t kBytesPerBlock = 3 * 4;
  constexpr std::uint64_t kBytesPerColumn = 256;
  constexpr std::uint64_t kFixedBytes = 128 * 1024;
  constexpr std::uint64_t kMaximumCodeGroups = 2600;
  constexpr std::uint64_t kBytesPerCodeGroup = 5004 * 4 + 592;

  const std::uint64_t needed = kBytesPerPixel * w * h + kBytesPerBlock * blocks +
                               kBytesPerColumn * w + kFixedBytes +
                               kBytesPerCodeGroup * std::min(blocks, kMaximumCodeGroups);
  return static_cast<std::size_t>(std::min<std::uint64_t>(needed, kMaximumBytes));
}

WebpWorkingMemory::WebpWorkingMemory(std::size_t limit)
    : limit_(limit), enclosing_(activeWorkingMemory) {
  activeWorkingMemory = this;
}

WebpWorkingMemory::~WebpWorkingMemory() {
  activeWorkingMemory = enclosing_;
}

void* WebpWorkingMemory::Allocate(std::size_t size, bool zeroed) {
  WebpWorkingMemory* const active = activeWorkingMemory;
  if (active == nullptr) {
    return nullptr;
  }

  const std::size_t available = active->limit_ - active->usedBytes_;
  if (available < sizeof(AllocationHeader) || size > available - sizeof(AllocationHeader)) {
    active->refused_ = true;
    return nullptr;
  }

  const std::size_t totalSize = size + sizeof(AllocationHeader);
  void* const memory = zeroed ? std::calloc(1, totalSize) : std::malloc(totalSize);
  if (memory == nullptr) {
    active->refused_ = true;
    return nullptr;
  }

  AllocationHeader* const header = static_cast<AllocationHeader*>(memory);
  header->totalSize = totalSize;
  active->usedBytes_ += totalSize;
  active->peakBytes_ = std::max(active->peakBytes_, active->usedBytes_);
  return header + 1;
}

void WebpWorkingMemory::Free(void* pointer) {
  if (pointer == nullptr) {
    return;
  }

  AllocationHeader* const header = static_cast<AllocationHeader*>(pointer) - 1;
  if (activeWorkingMemory != nullptr) {
    assert(activeWorkingMemory->usedBytes_ >= header->totalSize &&
           "WebP allocation freed in wrong scope");
    activeWorkingMemory->usedBytes_ -= header->totalSize;
  }
  std::free(header);
}

}  // namespace donner::svg

extern "C" {

void* DonnerWebpMalloc(std::size_t size) {
  return donner::svg::WebpWorkingMemory::Allocate(size, /*zeroed=*/false);
}

void* DonnerWebpCalloc(std::size_t count, std::size_t size) {
  constexpr std::size_t kMaximum = std::numeric_limits<std::size_t>::max();
  // INVARIANT: Saturate an overflowing product. No limit admits the largest size, so it is refused
  // like any other.
  const bool overflows = size != 0 && count > kMaximum / size;
  return donner::svg::WebpWorkingMemory::Allocate(overflows ? kMaximum : count * size,
                                                  /*zeroed=*/true);
}

void DonnerWebpFree(void* pointer) {
  donner::svg::WebpWorkingMemory::Free(pointer);
}
}
