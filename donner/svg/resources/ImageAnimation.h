#pragma once
/// @file
/// \ref donner::svg::ImageAnimation and \ref donner::svg::ImageFrameDecoder, what playback needs
/// from an animated raster image whatever its file format.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"

namespace donner::svg {

/**
 * Limits on one animated image. Frames are admitted in file order until one of them is reached; the
 * animation then ends at the last admitted frame. An animation whose first frame cannot be admitted
 * is not an animation at all.
 */
struct ImageAnimationLimits {
  /// Largest accepted width or height of the canvas, in pixels.
  int maxDimension = 16384;
  /// Most frames admitted.
  std::size_t maxFrames = 4096;
  /// Longest admitted animation, in milliseconds after the delay clamp: ten minutes.
  std::uint64_t maxTotalDurationMs = 600'000;
  /**
   * Work bound for one pass through the animation: each frame is charged
   * \ref ImageAnimation::frameWorkBytes. The budget is the encoded size times \ref
   * maxDecodedBytesPerInputByte, at least \ref minimumDecodedBytes, and never more than \ref
   * maxDecodedBytesPerPass. This bounds CPU work per pass, including a restart, not memory: a
   * decoder retains at most two canvases.
   */
  std::uint64_t maxDecodedBytesPerInputByte = 4096;
  /// Floor of the per-pass work budget, so small inputs can still animate.
  std::uint64_t minimumDecodedBytes = 1024 * 1024;
  /// Absolute cap of the per-pass work budget: 4 GiB.
  std::uint64_t maxDecodedBytesPerPass = std::uint64_t{4} << 30;
};

/// Returns how long a frame with a stored delay of \p delayMs is shown: 100 ms for a delay of 10 ms
/// or less, zero included, as browsers do for every format.
std::uint32_t ClampedFrameDelayMs(std::uint32_t delayMs);

/// Admits the frames of one animation, in file order, until one of its limits is reached.
class ImageFrameAdmission {
public:
  /**
   * Starts an animation.
   *
   * @param encodedBytes Size of the encoded file.
   * @param limits Limits for the whole animation.
   */
  ImageFrameAdmission(std::size_t encodedBytes, const ImageAnimationLimits& limits);

  /**
   * Counts one more frame.
   *
   * @param delayMs How long the frame is shown, in milliseconds.
   * @param workBytes The frame's \ref ImageAnimation::frameWorkBytes.
   * @return False, counting nothing, when the frame does not fit the limits.
   */
  bool admit(std::uint32_t delayMs, std::uint64_t workBytes);

  /// Sum of the admitted frames' delays, in milliseconds.
  [[nodiscard]] std::uint64_t totalDurationMs() const { return totalDurationMs_; }

  /// Sum of the admitted frames' work, which one pass through them takes.
  [[nodiscard]] std::uint64_t workBytesPerPass() const { return workBytesPerPass_; }

private:
  std::uint64_t workBudget_;
  std::size_t maxFrames_;
  std::uint64_t maxTotalDurationMs_;
  std::size_t frames_ = 0;
  std::uint64_t totalDurationMs_ = 0;
  std::uint64_t workBytesPerPass_ = 0;
};

/**
 * Composites the frames of an \ref ImageAnimation onto an RGBA canvas, one frame per call. Nothing
 * is decoded until \ref advance is called, and going back means \ref restart followed by advancing
 * again, so a caller can bound the work it does per call and continue later.
 *
 * Not thread-safe: use one decoder from one thread at a time.
 */
class ImageFrameDecoder {
public:
  virtual ~ImageFrameDecoder() = default;

  ImageFrameDecoder(const ImageFrameDecoder&) = delete;
  ImageFrameDecoder& operator=(const ImageFrameDecoder&) = delete;
  ImageFrameDecoder(ImageFrameDecoder&&) = delete;
  ImageFrameDecoder& operator=(ImageFrameDecoder&&) = delete;

  /**
   * Disposes of the current frame and draws the next one. Returns false, changing nothing, at the
   * end of the playable frames. A frame whose pixel data does not decode ends the animation at the
   * frame before it: it returns false and \ref playableFrameCount drops to the frames before it.
   */
  bool advance();

  /// Returns to before the first frame: the next \ref advance draws frame 0 on a clear canvas.
  void restart();

  /// Index of the frame on the canvas, or null before the first \ref advance.
  [[nodiscard]] std::optional<std::size_t> currentFrame() const { return currentFrame_; }

  /// The composited canvas, straight-alpha RGBA, `width * height * 4` bytes, or empty after
  /// \ref takeCanvas until the next \ref restart or \ref advance.
  [[nodiscard]] const std::vector<std::uint8_t>& canvas() const UTILS_LIFETIME_BOUND {
    return canvas_;
  }

  /// Moves the composited canvas out of the decoder and resets it to before the first frame.
  [[nodiscard]] std::vector<std::uint8_t> takeCanvas();

  /// Frames that can be shown: the admitted frames, fewer once one failed to decode.
  [[nodiscard]] std::size_t playableFrameCount() const { return playableFrameCount_; }

  /// Canvas bytes decoded since the last \ref restart or creation. Test accessor.
  [[nodiscard]] std::uint64_t decodedBytesForTesting() const { return decodedBytes_; }

protected:
  /**
   * Prepares to draw \p frameCount frames, allocating nothing until \ref restart.
   *
   * @param size Canvas size in pixels.
   * @param frameCount Admitted frames.
   */
  ImageFrameDecoder(Vector2i size, std::size_t frameCount)
      : size_(size), playableFrameCount_(frameCount) {}

  /**
   * Disposes of the current frame, if there is one, and draws frame \p index, the one after it.
   *
   * @param index Frame to draw.
   * @param canvas Canvas to draw on, holding the current frame.
   * @return False if the frame does not decode. The canvas must then be unchanged, unless \p index
   *   is 0.
   */
  virtual bool drawFrame(std::size_t index, std::vector<std::uint8_t>& canvas) = 0;

private:
  Vector2i size_;
  std::vector<std::uint8_t> canvas_;
  std::optional<std::size_t> currentFrame_;
  std::size_t playableFrameCount_ = 0;
  std::uint64_t decodedBytes_ = 0;
};

/**
 * The timing of an animated raster image, and the way to decode its frames. Immutable once parsed,
 * so one instance can be shared between threads and decoders.
 */
class ImageAnimation : public std::enable_shared_from_this<ImageAnimation> {
public:
  virtual ~ImageAnimation() = default;

  /// Admitted frames.
  [[nodiscard]] virtual std::size_t frameCount() const = 0;

  /// Display time of frame \p index, below \ref frameCount, in milliseconds.
  [[nodiscard]] virtual std::uint32_t frameDelayMs(std::size_t index) const = 0;

  /// What decoding frame \p index, below \ref frameCount, counts toward the limits on decode work:
  /// the bytes of its RGBA canvas, or more in a format that also counts a frame's encoded size.
  [[nodiscard]] virtual std::uint64_t frameWorkBytes(std::size_t index) const = 0;

  /// Repetitions after the first play: 0 means forever. Absent when the animation plays once.
  [[nodiscard]] virtual std::optional<std::uint16_t> loopCount() const = 0;

  /// Bytes this index holds, the encoded file included.
  [[nodiscard]] virtual std::size_t heldBytes() const = 0;

  /**
   * Creates a decoder, which shares ownership of this animation, after charging the bytes it
   * retains to \p admission and before any buffer is allocated.
   *
   * @param admission Called once with the retained bytes; returning false refuses the decoder.
   *   Empty admits.
   * @return The decoder, or null when refused or when no `shared_ptr` owns this animation.
   */
  [[nodiscard]] virtual std::unique_ptr<ImageFrameDecoder> createDecoder(
      const std::function<bool(std::size_t)>& admission) const = 0;

protected:
  ImageAnimation() = default;
  ImageAnimation(const ImageAnimation&) = default;
  ImageAnimation& operator=(const ImageAnimation&) = default;
  ImageAnimation(ImageAnimation&&) = default;
  ImageAnimation& operator=(ImageAnimation&&) = default;
};

}  // namespace donner::svg
