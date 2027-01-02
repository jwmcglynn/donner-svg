#pragma once
/// @file
/// Lock-free fixed-capacity single-producer single-consumer ring buffer for audio commands.

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace donner::engine {

/**
 * Fixed-capacity, allocation-free SPSC ring buffer using acquire/release atomics.
 *
 * Capacity must be a power of two; at most `Capacity - 1` items may be buffered simultaneously.
 *
 * @tparam T Trivially copyable element type.
 * @tparam Capacity Power-of-two ring size.
 */
template <typename T, size_t Capacity>
class SpscQueue {
  static_assert(std::is_trivially_copyable_v<T>, "SpscQueue elements must be trivially copyable");
  static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                "SpscQueue capacity must be a power of two >= 2");

public:
  /// Constructs an empty queue.
  SpscQueue() = default;

  SpscQueue(const SpscQueue&) = delete;
  SpscQueue& operator=(const SpscQueue&) = delete;

  /**
   * Enqueues \p item from the producer thread.
   *
   * @param item Element to copy into the ring.
   * @return True if enqueued, or false if the queue is full.
   */
  bool push(const T& item) noexcept {
    const size_t write = writeIndex_.load(std::memory_order_relaxed);
    const size_t next = (write + 1u) & kMask;
    if (next == readIndex_.load(std::memory_order_acquire)) {
      return false;
    }
    storage_[write] = item;
    writeIndex_.store(next, std::memory_order_release);
    return true;
  }

  /**
   * Dequeues the oldest item from the consumer thread.
   *
   * @param out Destination receiving the popped element.
   * @return True if an item was popped, or false if empty.
   */
  bool pop(T& out) noexcept {
    const size_t read = readIndex_.load(std::memory_order_relaxed);
    if (read == writeIndex_.load(std::memory_order_acquire)) {
      return false;
    }
    out = storage_[read];
    readIndex_.store((read + 1u) & kMask, std::memory_order_release);
    return true;
  }

  /// Returns true if the queue currently appears empty.
  bool empty() const noexcept {
    return readIndex_.load(std::memory_order_acquire) ==
           writeIndex_.load(std::memory_order_acquire);
  }

private:
  static constexpr size_t kMask = Capacity - 1u;

  std::array<T, Capacity> storage_{};
  alignas(64) std::atomic<size_t> writeIndex_{0};
  alignas(64) std::atomic<size_t> readIndex_{0};
};

}  // namespace donner::engine
