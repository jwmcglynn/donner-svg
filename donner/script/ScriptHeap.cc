#include "donner/script/ScriptHeap.h"

#include <cstdlib>
#include <cstring>
#include <limits>

namespace donner::script {

bool ScriptHeap::reserve(std::size_t added) {
  if (added > limit_ - used_) {
    limitReached_ = true;
    return false;
  }
  used_ += added;
  return true;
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
  if (size > std::numeric_limits<std::size_t>::max() - sizeof(Header)) {
    limitReached_ = true;
    return nullptr;
  }
  const std::size_t total = sizeof(Header) + size;
  if (!reserve(total)) {
    return nullptr;
  }
  void* memory = std::malloc(total);
  if (memory == nullptr) {
    used_ -= total;
    limitReached_ = true;
    return nullptr;
  }
  return link(static_cast<Header*>(memory), size);
}

void* ScriptHeap::allocateZeroed(std::size_t count, std::size_t size) {
  if (size != 0 && count > std::numeric_limits<std::size_t>::max() / size) {
    limitReached_ = true;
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
  if (size > oldSize && !reserve(size - oldSize)) {
    return nullptr;
  }
  unlink(header);
  void* memory = std::realloc(header, sizeof(Header) + size);
  if (memory == nullptr) {
    used_ -= size > oldSize ? size - oldSize : 0;
    limitReached_ = true;
    link(header, oldSize);
    return nullptr;
  }
  used_ -= size < oldSize ? oldSize - size : 0;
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
