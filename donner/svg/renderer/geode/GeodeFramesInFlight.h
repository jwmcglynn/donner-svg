#pragma once
/// @file
/// Counts how many of a renderer's submitted frames the GPU has not finished yet.

#include <cstddef>
#include <cstdint>
#include <deque>

namespace donner::geode {

/**
 * Submitted frames of one renderer whose GPU work has not completed.
 *
 * A frame's GPU work is represented by the serial of the last submission made while it was open,
 * which completes only after everything submitted before it. The tracker only records serials; the
 * renderer passes the device's completed serial when it asks, so the policy is testable without a
 * GPU.
 *
 * Native backends bound their outstanding submissions themselves. A browser's thread may not block
 * on GPU work, since its completions only arrive once it returns to the event loop, so an embedder
 * that drives frames from `requestAnimationFrame` reads \ref count and skips a frame while it is at
 * \ref kRecommendedMaxFramesInFlight.
 *
 * Not thread-safe; owned by one renderer.
 */
class GeodeFramesInFlight {
public:
  /// Frames in flight an embedder should allow: one frame executing on the GPU while the next is
  /// recorded.
  static constexpr uint32_t kRecommendedMaxFramesInFlight = 2;

  /// Most frames tracked. A frame submitted past this forgets the oldest, which bounds memory
  /// when nobody asks for \ref count.
  static constexpr std::size_t kMaxTrackedFrames = 64;

  /**
   * Records that a frame was submitted.
   *
   * @param serial Serial of the last submission made while the frame was open; zero, or a serial
   *   not newer than the last recorded one, adds no entry.
   */
  void frameSubmitted(uint64_t serial) {
    if (serial == 0 || (!pending_.empty() && serial <= pending_.back())) {
      return;
    }
    if (pending_.size() == kMaxTrackedFrames) {
      pending_.pop_front();
    }
    pending_.push_back(serial);
  }

  /**
   * Submitted frames whose work has not completed, observed without blocking.
   *
   * @param completedSerial Highest submission serial whose work the device has completed.
   */
  [[nodiscard]] uint32_t count(uint64_t completedSerial) {
    while (!pending_.empty() && pending_.front() <= completedSerial) {
      pending_.pop_front();
    }
    return static_cast<uint32_t>(pending_.size());
  }

  /// Forgets every pending frame, for a device that will complete none of them.
  void clear() { pending_.clear(); }

private:
  std::deque<uint64_t> pending_;  //!< Submission serials of frames in flight, oldest first.
};

}  // namespace donner::geode
