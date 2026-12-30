#include "donner/script/ScriptHeap.h"

#include <cstdlib>
#include <cstring>
#include <limits>

#include "donner/base/Utils.h"

namespace donner::script {

namespace {

/// Largest size of a block, so that the sizes of a few blocks can be added.
constexpr std::size_t kMaximumSize = std::numeric_limits<std::size_t>::max() / 16;

}  // namespace

void ScriptHeap::reachLimit() {
  if (!limitReached_) {
    limitReached_ = true;
    if (onLimit_) {
      onLimit_();
    }
  }
}

void ScriptHeap::count(std::size_t added) {
  used_ += added;
  if (used_ > limit_) {
    reachLimit();
  }
}

void* ScriptHeap::link(Header* header, std::size_t size) {
  header->previous = nullptr;
  header->next = first_;
  header->size = size;
  if (first_ != nullptr) {
    first_->previous = header;
  }
  first_ = header;
  return header + 1;
}

void ScriptHeap::unlink(Header* header) {
  (header->previous != nullptr ? header->previous->next : first_) = header->next;
  if (header->next != nullptr) {
    header->next->previous = header->previous;
  }
}

void* ScriptHeap::allocate(std::size_t size) {
  if (size > limit_ || size > kMaximumSize) {
    reachLimit();
    return nullptr;
  }
  void* memory = std::malloc(sizeof(Header) + size);
  // INVARIANT: The engine does not survive a small request that fails, so end the program, as `new`
  // does.
  UTILS_RELEASE_ASSERT_MSG(memory != nullptr, "Out of memory");
  count(sizeof(Header) + size);
  return link(static_cast<Header*>(memory), size);
}

void* ScriptHeap::allocateZeroed(std::size_t count, std::size_t size) {
  if (size != 0 && count > kMaximumSize / size) {
    reachLimit();
    return nullptr;
  }
  void* result = allocate(count * size);
  if (result != nullptr) {
    std::memset(result, 0, count * size);
  }
  return result;
}

void* ScriptHeap::reallocate(void* pointer, std::size_t size) {
  if (pointer == nullptr) {
    return allocate(size);
  }
  Header* header = HeaderOf(pointer);
  const std::size_t oldSize = header->size;
  // INVARIANT: A list that grows by a few elements at a time gets its memory, however large it is,
  // because the engine does not always check the result.
  if (size > kMaximumSize || (size > limit_ && size / 2 > oldSize)) {
    reachLimit();
    return nullptr;
  }
  unlink(header);
  void* memory = std::realloc(header, sizeof(Header) + size);
  UTILS_RELEASE_ASSERT_MSG(memory != nullptr, "Out of memory");
  used_ -= oldSize;
  count(size);
  return link(static_cast<Header*>(memory), size);
}

void ScriptHeap::release(void* pointer) {
  if (pointer == nullptr) {
    return;
  }
  Header* header = HeaderOf(pointer);
  unlink(header);
  used_ -= sizeof(Header) + header->size;
  std::free(header);
}

void ScriptHeap::releaseAll() {
  while (first_ != nullptr) {
    Header* next = first_->next;
    std::free(first_);
    first_ = next;
  }
  used_ = 0;
}

std::size_t ScriptHeap::SizeOf(const void* pointer) {
  return pointer != nullptr ? (static_cast<const Header*>(pointer) - 1)->size : 0;
}

}  // namespace donner::script
