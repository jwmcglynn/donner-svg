#pragma once
/// @file

#include <cstddef>

namespace donner::script {

/**
 * Memory of one script engine, with a limit. It can be released all at once, which does not need
 * the objects in it to be intact.
 */
class ScriptHeap {
public:
  /**
   * Create an empty heap.
   *
   * @param limit Largest number of bytes to allocate, including the bookkeeping for each block.
   */
  explicit ScriptHeap(std::size_t limit) : limit_(limit) {}

  /// Destructor. Releases all blocks.
  ~ScriptHeap() { releaseAll(); }

  ScriptHeap(const ScriptHeap&) = delete;
  ScriptHeap& operator=(const ScriptHeap&) = delete;

  /**
   * Allocate a block.
   *
   * @param size Size in bytes.
   * @return The block, or null if it does not fit within the limit.
   */
  void* allocate(std::size_t size);

  /**
   * Allocate an array of zeros.
   *
   * @param count Number of elements.
   * @param size Size of an element in bytes.
   * @return The array, or null if it does not fit within the limit.
   */
  void* allocateZeroed(std::size_t count, std::size_t size);

  /**
   * Change the size of a block.
   *
   * @param pointer Block to change, or null to allocate one.
   * @param size New size in bytes.
   * @return The block, which can have moved. Null if the new size does not fit within the limit;
   *   the old block then stays.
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

  /// Whether a request did not fit. Stays true after memory is released.
  bool limitReached() const { return limitReached_; }

private:
  /// In front of each block.
  struct alignas(std::max_align_t) Header {
    Header* previous;
    Header* next;
    std::size_t size;
  };

  static Header* HeaderOf(void* pointer) { return static_cast<Header*>(pointer) - 1; }

  /// Reserve room for \p added more bytes, or note that the limit is reached.
  bool reserve(std::size_t added);

  void* link(Header* header, std::size_t size);
  void unlink(Header* header);

  std::size_t limit_;
  std::size_t used_ = 0;
  bool limitReached_ = false;
  Header* first_ = nullptr;
};

}  // namespace donner::script
