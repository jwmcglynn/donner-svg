#pragma once
/// @file

#include <cstddef>
#include <functional>
#include <utility>

namespace donner::script {

/**
 * Memory of one script engine, with a limit. It can be released all at once, which does not need
 * the objects in it to be intact.
 *
 * Reaching the limit does not make requests fail, because many functions of the engine read or
 * write outside of a buffer if they do not get the memory for it. The heap calls a function
 * instead, which has to end the script soon. Only a block that is larger than the entire limit can
 * be refused.
 */
class ScriptHeap {
public:
  /**
   * Create an empty heap.
   *
   * @param limit Number of bytes that can be in use, including the bookkeeping for each block.
   * @param onLimit Called when a request needs more than that for the first time. The heap must not
   *   be used in the call.
   */
  explicit ScriptHeap(std::size_t limit, std::function<void()> onLimit = {})
      : limit_(limit), onLimit_(std::move(onLimit)) {}

  /// Destructor. Releases all blocks.
  ~ScriptHeap() { releaseAll(); }

  ScriptHeap(const ScriptHeap&) = delete;
  ScriptHeap& operator=(const ScriptHeap&) = delete;

  /**
   * Allocate a block.
   *
   * @param size Size in bytes.
   * @return The block, or null if \p size alone is larger than the limit.
   */
  void* allocate(std::size_t size);

  /**
   * Allocate an array of zeros.
   *
   * @param count Number of elements.
   * @param size Size of an element in bytes.
   * @return The array, or null if its size alone is larger than the limit.
   */
  void* allocateZeroed(std::size_t count, std::size_t size);

  /**
   * Change the size of a block.
   *
   * @param pointer Block to change, or null to allocate one.
   * @param size New size in bytes.
   * @return The block, which can have moved. Null if the new size alone is larger than the limit
   * and more than twice the old size; the old block then stays.
   */
  void* reallocate(void* pointer, std::size_t size);

  /// Release a block. Does nothing for null.
  void release(void* pointer);

  /// Release all blocks. Pointers to them become invalid.
  void releaseAll();

  /// Get the size of a block that was asked for, or zero for null.
  static std::size_t SizeOf(const void* pointer);

  /// Number of bytes in use, including the bookkeeping for each block.
  std::size_t used() const { return used_; }

  /// Whether a request needed more than the limit. Stays true after memory is released.
  bool limitReached() const { return limitReached_; }

private:
  /// In front of each block.
  struct alignas(std::max_align_t) Header {
    Header* previous;
    Header* next;
    std::size_t size;
  };

  static Header* HeaderOf(void* pointer) { return static_cast<Header*>(pointer) - 1; }

  /// Count \p added more bytes, and note whether the limit is reached.
  void count(std::size_t added);

  void reachLimit();

  void* link(Header* header, std::size_t size);
  void unlink(Header* header);

  std::size_t limit_;
  std::function<void()> onLimit_;
  std::size_t used_ = 0;
  bool limitReached_ = false;
  Header* first_ = nullptr;
};

}  // namespace donner::script
