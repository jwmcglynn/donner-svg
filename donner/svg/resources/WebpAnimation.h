#pragma once
/// @file
/// Incremental decoding of animated WebP images: \ref donner::svg::WebpAnimation indexes the frames
/// of a WebP without decoding them, and \ref donner::svg::WebpFrameDecoder composites them one at a
/// time onto a canvas. Built only when WebP decoding is on.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"
#include "donner/svg/resources/ImageAnimation.h"
#include "donner/svg/resources/UrlLoader.h"

namespace donner::svg {

/// One frame of a \ref WebpAnimation, as indexed from the file.
struct WebpFrame {
  int left = 0;    //!< Frame rectangle, which lies within the canvas.
  int top = 0;     //!< See \ref left.
  int width = 0;   //!< See \ref left.
  int height = 0;  //!< See \ref left.
  /// Display time after the clamp of \ref ClampedFrameDelayMs.
  std::uint32_t delayMs = 0;
  bool blend = false;  //!< Drawn over the canvas by its alpha; otherwise it replaces the rectangle.
  /// Whether the rectangle is cleared to transparent before the next frame is drawn.
  bool clearAfter = false;
  std::size_t dataOffset = 0;  //!< Byte offset of the frame's image data, its alpha included.
  std::size_t dataSize = 0;    //!< Bytes of image data.
};

/**
 * The frames, timing and loop count of an animated WebP, indexed by libwebp's demuxer without
 * decoding any pixels. The encoded bytes are shared, not copied, so a \ref WebpFrameDecoder can
 * decode frames when asked.
 */
class WebpAnimation final : public ImageAnimation {
public:
  /// Decode work counted for one byte of a frame's image data. See \ref frameWorkBytes.
  static constexpr std::uint64_t kWorkBytesPerEncodedByte = 128;

  /**
   * Indexes \p bytes. Frames are admitted in order until a limit is reached, but the first frame
   * always is. If the file has more frames and other chunks than the index may hold, only its first
   * frame is admitted. The background color in the file is ignored, as browsers do.
   *
   * @param bytes Encoded WebP, from untrusted input; shared with the result, never copied.
   * @param limits Limits for the whole animation.
   * @return The animation; \ref UrlLoaderError::ResourceTooLarge when the canvas is larger than
   *   \ref ImageAnimationLimits::maxDimension or the index cannot even hold what comes before the
   *   first frame; or \ref UrlLoaderError::DataCorrupt when the file is truncated, malformed or not
   *   animated.
   */
  static std::variant<WebpAnimation, UrlLoaderError> Parse(
      std::shared_ptr<const std::vector<std::uint8_t>> bytes,
      const ImageAnimationLimits& limits = {});

  /// Canvas size in pixels.
  [[nodiscard]] Vector2i size() const { return size_; }
  /// Admitted frames, in display order. Never empty.
  [[nodiscard]] const std::vector<WebpFrame>& frames() const UTILS_LIFETIME_BOUND {
    return frames_;
  }
  [[nodiscard]] std::size_t frameCount() const override { return frames_.size(); }
  [[nodiscard]] std::uint32_t frameDelayMs(std::size_t index) const override {
    return frames_[index].delayMs;
  }
  /// The bytes of the canvas or, if that is more, \ref kWorkBytesPerEncodedByte times the size of
  /// the frame's image data.
  [[nodiscard]] std::uint64_t frameWorkBytes(std::size_t index) const override;
  /// The file stores how often the animation plays, with 0 for ever; this is one less.
  [[nodiscard]] std::optional<std::uint16_t> loopCount() const override { return loopCount_; }
  [[nodiscard]] std::size_t heldBytes() const override;
  [[nodiscard]] std::unique_ptr<ImageFrameDecoder> createDecoder(
      const std::function<bool(std::size_t)>& admission) const override;
  /// Bytes a \ref WebpFrameDecoder retains: the RGBA canvas and the pixels of the largest frame
  /// after the first, which is decoded in place. Null when that does not fit in `size_t`.
  [[nodiscard]] std::optional<std::size_t> retainedBytes() const;
  /// The encoded bytes the frame offsets refer to.
  [[nodiscard]] std::span<const std::uint8_t> bytes() const UTILS_LIFETIME_BOUND { return *bytes_; }

private:
  WebpAnimation() = default;

  std::shared_ptr<const std::vector<std::uint8_t>> bytes_;
  Vector2i size_;
  std::vector<WebpFrame> frames_;
  std::optional<std::uint16_t> loopCount_;
};

/// Composites the frames of a \ref WebpAnimation. See \ref ImageFrameDecoder. Each frame decodes
/// within the working memory that \ref WebpWorkingMemory allows an image of its size.
class WebpFrameDecoder final : public ImageFrameDecoder {
public:
  /**
   * Creates a decoder after charging \ref WebpAnimation::retainedBytes to \p admission, before any
   * buffer is allocated.
   *
   * @param animation Animation to decode.
   * @param admission Called once with the retained bytes; returning false refuses the decoder.
   *   Empty admits.
   * @return The decoder, or null when refused.
   */
  static std::unique_ptr<WebpFrameDecoder> Create(
      std::shared_ptr<const WebpAnimation> animation,
      const std::function<bool(std::size_t)>& admission);

  /// Whether the last frame needed more working memory than an image of its size is allowed.
  [[nodiscard]] bool workingMemoryRefused() const { return workingMemoryRefused_; }

protected:
  bool drawFrame(std::size_t index, std::vector<std::uint8_t>& canvas) override;

private:
  explicit WebpFrameDecoder(std::shared_ptr<const WebpAnimation> animation);

  /// Decodes \p frame to straight-alpha RGBA rows \p stride bytes apart. @return False on failure.
  bool decode(const WebpFrame& frame, std::span<std::uint8_t> pixels, int stride);

  std::shared_ptr<const WebpAnimation> animation_;
  std::vector<std::uint8_t> pixels_;
  bool workingMemoryRefused_ = false;
};

}  // namespace donner::svg
