#pragma once
/// @file
/// Incremental decoding of animated GIF images: \ref donner::svg::GifAnimation indexes the frames
/// of a GIF without decoding them, and \ref donner::svg::GifFrameDecoder composites them one at a
/// time onto a canvas.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"
#include "donner/svg/resources/ImageAnimation.h"

namespace donner::svg {

/// Limits on one animated GIF.
using GifAnimationLimits = ImageAnimationLimits;

/// What happens to a frame's rectangle before the next frame is drawn.
enum class GifDisposal : std::uint8_t {
  Unspecified,        //!< Leave the frame in place, as \ref Keep does.
  Keep,               //!< Leave the frame in place.
  RestoreBackground,  //!< Clear the frame's rectangle to transparent.
  RestorePrevious,    //!< Restore the rectangle to what it was before the frame was drawn.
};

/// Prints \p disposal for diagnostics and test failure output.
inline std::ostream& operator<<(std::ostream& os, GifDisposal disposal) {
  switch (disposal) {
    case GifDisposal::Unspecified: return os << "Unspecified";
    case GifDisposal::Keep: return os << "Keep";
    case GifDisposal::RestoreBackground: return os << "RestoreBackground";
    case GifDisposal::RestorePrevious: return os << "RestorePrevious";
  }
  return os << "GifDisposal(" << static_cast<unsigned>(disposal) << ")";
}

/// One frame of a \ref GifAnimation, as indexed from the file.
struct GifFrame {
  /// Frame rectangle in the logical screen. It may extend past the screen, which clips it, but it
  /// always overlaps the screen: a frame wholly outside ends admission.
  int left = 0;
  int top = 0;              //!< See \ref left.
  int width = 0;            //!< See \ref left.
  int height = 0;           //!< See \ref left.
  bool interlaced = false;  //!< Whether the rows are stored in the four-pass interlaced order.
  GifDisposal disposal = GifDisposal::Unspecified;  //!< Disposal after the frame.
  std::optional<std::uint8_t> transparentIndex;     //!< Color index drawn as transparent.
  /// Display time after the clamp: a stored delay of 10 ms or less, zero included, becomes 100 ms.
  std::uint32_t delayMs = 0;
  std::size_t colorTableOffset = 0;  //!< Byte offset of the RGB color table this frame uses.
  std::uint16_t colorTableSize = 0;  //!< Entries in that table.
  std::size_t imageDataOffset = 0;   //!< Byte offset of the LZW minimum code size byte.
};

/**
 * Bytes a \ref GifFrameDecoder retains for a logical screen of \p screen: the RGBA canvas, a
 * second canvas when \p restorePrevious, and \p largestFramePixels color indices. Computed in 64
 * bits.
 *
 * @param screen Logical screen size.
 * @param largestFramePixels Pixels of the largest frame's part inside the screen.
 * @param restorePrevious Whether any frame restores to the previous image.
 * @param sizeMax Largest count the caller can allocate; the platform's `size_t` range by default.
 * @return The byte count, or null when it exceeds \p sizeMax.
 */
std::optional<std::size_t> GifRetainedBytes(
    Vector2i screen, std::uint64_t largestFramePixels, bool restorePrevious,
    std::uint64_t sizeMax = std::numeric_limits<std::size_t>::max());

/**
 * The frames, timing and loop count of a GIF, indexed from its blocks without decoding any pixels.
 * The encoded bytes are shared, not copied, so a \ref GifFrameDecoder can decode frames when asked.
 *
 * Immutable once parsed, so one instance can be shared between threads and decoders.
 */
class GifAnimation final : public ImageAnimation {
public:
  /**
   * Indexes \p bytes. Frames are admitted in order until a limit is reached or a block is
   * malformed (truncated, zero-size, wholly outside the logical screen, or without a color table).
   * The trailer or a block of an unknown type ends the file.
   * Extensions other than graphic control and application blocks, plain text included, are
   * skipped; a graphic control extension applies to the next image even with such blocks between.
   *
   * @param bytes Encoded GIF, from untrusted input; shared with the result, never copied.
   * @param limits Limits for the whole animation.
   * @return The animation, or null when the file is not a GIF or its first frame is not admitted.
   */
  static std::optional<GifAnimation> Parse(std::shared_ptr<const std::vector<std::uint8_t>> bytes,
                                           const GifAnimationLimits& limits = {});

  /// Logical screen size in pixels.
  [[nodiscard]] Vector2i size() const { return size_; }
  /// Admitted frames, in display order.
  [[nodiscard]] const std::vector<GifFrame>& frames() const UTILS_LIFETIME_BOUND { return frames_; }
  /// Repetitions after the first play from the Netscape loop extension: 0 means forever. Absent
  /// when the file has no loop extension, in which case the animation plays once.
  [[nodiscard]] std::optional<std::uint16_t> loopCount() const override { return loopCount_; }
  [[nodiscard]] std::size_t frameCount() const override { return frames_.size(); }
  [[nodiscard]] std::uint32_t frameDelayMs(std::size_t index) const override {
    return frames_[index].delayMs;
  }
  /// The bytes of the canvas, for every frame.
  [[nodiscard]] std::uint64_t frameWorkBytes(std::size_t /*index*/) const override {
    return canvasBytes();
  }
  [[nodiscard]] std::unique_ptr<ImageFrameDecoder> createDecoder(
      const std::function<bool(std::size_t)>& admission) const override;
  /// Sum of the admitted frames' delays, in milliseconds.
  [[nodiscard]] std::uint64_t totalDurationMs() const { return totalDurationMs_; }
  /// Canvas bytes one pass through the admitted frames decodes, within the work budget.
  [[nodiscard]] std::uint64_t decodedBytesPerPass() const { return decodedBytesPerPass_; }
  /**
   * Bytes a \ref GifFrameDecoder retains: the RGBA canvas, a second canvas when any admitted frame
   * restores to the previous image, and the color indices of the largest frame's part inside the
   * screen (see \ref GifRetainedBytes). Null when that does not fit in `size_t`.
   */
  [[nodiscard]] std::optional<std::size_t> retainedBytes() const;
  /// Bytes this index holds: the shared encoded file and the frame entries.
  [[nodiscard]] std::size_t heldBytes() const override;
  /// The encoded bytes the frame offsets refer to.
  [[nodiscard]] std::span<const std::uint8_t> bytes() const UTILS_LIFETIME_BOUND { return *bytes_; }

private:
  [[nodiscard]] std::uint64_t canvasBytes() const {
    return std::uint64_t(size_.x) * std::uint64_t(size_.y) * 4u;
  }

  GifAnimation() = default;

  std::shared_ptr<const std::vector<std::uint8_t>> bytes_;
  Vector2i size_;
  std::vector<GifFrame> frames_;
  std::optional<std::uint16_t> loopCount_;
  std::uint64_t totalDurationMs_ = 0;
  std::uint64_t decodedBytesPerPass_ = 0;
  bool usesRestorePrevious_ = false;
  std::uint64_t largestFramePixels_ = 0;
};

/// Composites the frames of a \ref GifAnimation. See \ref ImageFrameDecoder.
class GifFrameDecoder final : public ImageFrameDecoder {
public:
  /**
   * Creates a decoder after charging \ref GifAnimation::retainedBytes to \p admission, before any
   * buffer is allocated.
   *
   * @param animation Animation to decode.
   * @param admission Called once with the retained bytes; returning false refuses the decoder.
   *   Empty admits.
   * @return The decoder, or null when refused.
   */
  static std::unique_ptr<GifFrameDecoder> Create(std::shared_ptr<const GifAnimation> animation,
                                                 const std::function<bool(std::size_t)>& admission);

  /// LZW work of the last frame decoded: table entries walked plus pixels produced. Test accessor.
  [[nodiscard]] std::uint64_t lzwStepsForTesting() const { return lzwSteps_; }

protected:
  /**
   * Draws the next frame. Fails when its pixel data is malformed or ends before all of its pixels.
   * Decoding stops at the frame's last pixel, so its LZW work is at most twice the frame's pixels
   * plus one 4096-entry chain. Pixels whose index has no entry in the frame's color table are not
   * drawn.
   */
  bool drawFrame(std::size_t index, std::vector<std::uint8_t>& canvas) override;

private:
  explicit GifFrameDecoder(std::shared_ptr<const GifAnimation> animation);

  /// Applies the disposal of \p frame, the one now on \p canvas.
  void disposeFrame(const GifFrame& frame, std::vector<std::uint8_t>& canvas);
  /// Decodes \p frame's color indices into the scratch buffer. @return False on malformed data, and
  /// on data that ends before every pixel has an index, with or without an end-of-information code.
  bool decodeIndices(const GifFrame& frame);
  /// Draws the decoded indices of \p frame onto \p canvas.
  void drawIndices(const GifFrame& frame, std::vector<std::uint8_t>& canvas);

  std::shared_ptr<const GifAnimation> animation_;
  std::vector<std::uint8_t> previous_;
  std::vector<std::uint8_t> indices_;
  std::uint64_t lzwSteps_ = 0;
};

}  // namespace donner::svg
