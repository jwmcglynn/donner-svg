#include "donner/svg/resources/WebpAnimation.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

#include "donner/svg/resources/WebpWorkingMemory.h"
// clang-format off: the new names have to be defined before the library's headers.
#include "donner/svg/resources/WebpLibrarySymbols.h"
#include <webp/decode.h>
#include <webp/demux.h>
// clang-format on

namespace donner::svg {
namespace {

/// Memory for libwebp's own index of a file, whatever its size. It has room for every frame that
/// the default limits admit.
constexpr std::size_t kIndexWorkingMemory = 512u * 1024u;

using Demuxer = std::unique_ptr<WebPDemuxer, decltype(&WebPDemuxDelete)>;

/// Size of the start of \p bytes that ends with the first frame, or null when there is no whole
/// frame.
/// The chunks follow a RIFF header of 12 bytes.
std::optional<std::size_t> FirstFrameEnd(std::span<const std::uint8_t> bytes) {
  constexpr std::size_t kChunkHeader = 8;
  std::size_t offset = 12;
  while (offset <= bytes.size() && bytes.size() - offset >= kChunkHeader) {
    const std::span<const std::uint8_t> header = bytes.subspan(offset, kChunkHeader);
    const std::uint64_t size = std::uint64_t{header[4]} | std::uint64_t{header[5]} << 8 |
                               std::uint64_t{header[6]} << 16 | std::uint64_t{header[7]} << 24;
    const std::uint64_t paddedSize = size + (size & 1);
    if (paddedSize > bytes.size() - offset - kChunkHeader) {
      return std::nullopt;
    }
    offset += kChunkHeader + static_cast<std::size_t>(paddedSize);
    if (std::memcmp(header.data(), "ANMF", 4) == 0) {
      return offset;
    }
  }
  return std::nullopt;
}

/// Lets libwebp index the whole file or, if that takes too much memory, up to its first frame.
Demuxer Index(std::span<const std::uint8_t> bytes, const WebpWorkingMemory& memory) {
  WebPData data{bytes.data(), bytes.size()};
  Demuxer demuxer(WebPDemux(&data), &WebPDemuxDelete);
  if (demuxer == nullptr && memory.refused()) {
    if (const std::optional<std::size_t> end = FirstFrameEnd(bytes)) {
      data.size = *end;
      demuxer.reset(WebPDemuxPartial(&data, nullptr));
    }
  }
  return demuxer;
}

/// See \ref WebpAnimation::frameWorkBytes.
std::uint64_t FrameWorkBytes(Vector2i canvasSize, std::size_t encodedBytes) {
  return std::max(std::uint64_t(canvasSize.x) * std::uint64_t(canvasSize.y) * 4u,
                  std::uint64_t{encodedBytes} * WebpAnimation::kWorkBytesPerEncodedByte);
}

/// Lists the frames that \p limits admit, and the first frame whatever the limits.
std::vector<WebpFrame> IndexFrames(const WebPDemuxer* demuxer, std::span<const std::uint8_t> bytes,
                                   Vector2i canvasSize, const ImageAnimationLimits& limits) {
  std::vector<WebpFrame> frames;
  ImageFrameAdmission admission(bytes.size(), limits);
  WebPIterator iterator{};
  for (int more = WebPDemuxGetFrame(demuxer, 1, &iterator); more != 0;
       more = WebPDemuxNextFrame(&iterator)) {
    const std::uint32_t delayMs =
        ClampedFrameDelayMs(static_cast<std::uint32_t>(iterator.duration));
    const bool admitted =
        admission.admit(delayMs, FrameWorkBytes(canvasSize, iterator.fragment.size));
    if (!admitted && !frames.empty()) {
      break;
    }
    frames.push_back(
        WebpFrame{.left = iterator.x_offset,
                  .top = iterator.y_offset,
                  .width = iterator.width,
                  .height = iterator.height,
                  .delayMs = delayMs,
                  .blend = iterator.blend_method == WEBP_MUX_BLEND,
                  .clearAfter = iterator.dispose_method == WEBP_MUX_DISPOSE_BACKGROUND,
                  .dataOffset = static_cast<std::size_t>(iterator.fragment.bytes - bytes.data()),
                  .dataSize = iterator.fragment.size});
    if (!admitted) {
      break;
    }
  }
  WebPDemuxReleaseIterator(&iterator);
  return frames;
}

/// Source-over of straight-alpha RGBA pixels, rounded once.
void BlendPixel(const std::uint8_t* source, std::uint8_t* destination) {
  const std::uint32_t sourceWeight = source[3] * 255u;
  const std::uint32_t destinationWeight = destination[3] * (255u - source[3]);
  const std::uint32_t weight = sourceWeight + destinationWeight;
  if (weight == 0) {
    return;
  }
  for (int channel = 0; channel < 3; ++channel) {
    destination[channel] = static_cast<std::uint8_t>(
        (source[channel] * sourceWeight + destination[channel] * destinationWeight + weight / 2u) /
        weight);
  }
  destination[3] = static_cast<std::uint8_t>((weight + 127u) / 255u);
}

/// Byte offset of a frame's first pixel on row \p row of a canvas \p canvasWidth pixels wide.
std::size_t RowOffset(const WebpFrame& frame, int row, int canvasWidth) {
  return (std::size_t(frame.top + row) * std::size_t(canvasWidth) + std::size_t(frame.left)) * 4u;
}

/// Canvas size from \p demuxer, or an error when it is non-positive or exceeds \p maxDimension.
std::variant<Vector2i, UrlLoaderError> ValidCanvasSize(const WebPDemuxer* demuxer,
                                                       int maxDimension) {
  const Vector2i size(static_cast<int>(WebPDemuxGetI(demuxer, WEBP_FF_CANVAS_WIDTH)),
                      static_cast<int>(WebPDemuxGetI(demuxer, WEBP_FF_CANVAS_HEIGHT)));
  if (size.x <= 0 || size.y <= 0) {
    return UrlLoaderError::DataCorrupt;
  }
  if (std::max(size.x, size.y) > maxDimension) {
    return UrlLoaderError::ResourceTooLarge;
  }
  return size;
}

/// Loop count from \p demuxer, or nullopt for a single play.
std::optional<std::uint16_t> LoopCount(const WebPDemuxer* demuxer) {
  const std::uint32_t plays = WebPDemuxGetI(demuxer, WEBP_FF_LOOP_COUNT);
  if (plays == 1) {
    return std::nullopt;
  }
  return static_cast<std::uint16_t>(plays == 0 ? 0 : plays - 1);
}

}  // namespace

std::variant<WebpAnimation, UrlLoaderError> WebpAnimation::Parse(
    std::shared_ptr<const std::vector<std::uint8_t>> bytes, const ImageAnimationLimits& limits) {
  if (bytes == nullptr) {
    return UrlLoaderError::DataCorrupt;
  }
  WebpWorkingMemory memory(kIndexWorkingMemory);
  const Demuxer demuxer = Index(*bytes, memory);
  if (demuxer == nullptr && memory.refused()) {
    return UrlLoaderError::ResourceTooLarge;
  }
  if (demuxer == nullptr ||
      (WebPDemuxGetI(demuxer.get(), WEBP_FF_FORMAT_FLAGS) & ANIMATION_FLAG) == 0) {
    return UrlLoaderError::DataCorrupt;
  }

  const std::variant<Vector2i, UrlLoaderError> canvasSize =
      ValidCanvasSize(demuxer.get(), limits.maxDimension);
  if (const auto* error = std::get_if<UrlLoaderError>(&canvasSize)) {
    return *error;
  }

  WebpAnimation animation;
  animation.size_ = std::get<Vector2i>(canvasSize);
  animation.loopCount_ = LoopCount(demuxer.get());
  animation.frames_ = IndexFrames(demuxer.get(), *bytes, animation.size_, limits);
  if (animation.frames_.empty()) {
    return UrlLoaderError::DataCorrupt;
  }
  animation.bytes_ = std::move(bytes);
  return animation;
}

std::uint64_t WebpAnimation::frameWorkBytes(std::size_t index) const {
  return FrameWorkBytes(size_, frames_[index].dataSize);
}

std::size_t WebpAnimation::heldBytes() const {
  return bytes_->size() + frames_.size() * sizeof(WebpFrame);
}

std::optional<std::size_t> WebpAnimation::retainedBytes() const {
  std::uint64_t largestFrame = 0;
  for (std::size_t i = 1; i < frames_.size(); ++i) {
    largestFrame =
        std::max(largestFrame, std::uint64_t(frames_[i].width) * std::uint64_t(frames_[i].height));
  }
  const std::uint64_t total = (std::uint64_t(size_.x) * std::uint64_t(size_.y) + largestFrame) * 4u;
  if (total > std::numeric_limits<std::size_t>::max()) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(total);
}

std::unique_ptr<ImageFrameDecoder> WebpAnimation::createDecoder(
    const std::function<bool(std::size_t)>& admission) const {
  return WebpFrameDecoder::Create(
      std::static_pointer_cast<const WebpAnimation>(weak_from_this().lock()), admission);
}

WebpFrameDecoder::WebpFrameDecoder(std::shared_ptr<const WebpAnimation> animation)
    : ImageFrameDecoder(animation->size(), animation->frames().size()),
      animation_(std::move(animation)) {}

std::unique_ptr<WebpFrameDecoder> WebpFrameDecoder::Create(
    std::shared_ptr<const WebpAnimation> animation,
    const std::function<bool(std::size_t)>& admission) {
  const std::optional<std::size_t> retained =
      animation != nullptr ? animation->retainedBytes() : std::nullopt;
  if (!retained || (admission && !admission(*retained))) {
    return nullptr;
  }
  auto decoder = std::unique_ptr<WebpFrameDecoder>(new WebpFrameDecoder(std::move(animation)));
  decoder->restart();
  return decoder;
}

bool WebpFrameDecoder::decode(const WebpFrame& frame, std::span<std::uint8_t> pixels, int stride) {
  const std::span<const std::uint8_t> data =
      animation_->bytes().subspan(frame.dataOffset, frame.dataSize);
  WebpWorkingMemory memory(WebpWorkingMemory::LimitForDimensions(frame.width, frame.height));
  const bool decoded =
      WebPDecodeRGBAInto(data.data(), data.size(), pixels.data(), pixels.size(), stride) != nullptr;
  workingMemoryRefused_ = memory.refused();
  return decoded;
}

bool WebpFrameDecoder::drawFrame(std::size_t index, std::vector<std::uint8_t>& canvas) {
  const std::vector<WebpFrame>& frames = animation_->frames();
  const WebpFrame& frame = frames[index];
  const int canvasWidth = animation_->size().x;
  if (index == 0) {
    // INVARIANT: The canvas is clear for the first frame, so blending and replacing give the same
    // pixels, and the frame can be decoded directly into the canvas.
    return decode(frame, std::span(canvas).subspan(RowOffset(frame, 0, canvasWidth)),
                  canvasWidth * 4);
  }

  if (pixels_.empty()) {
    // INVARIANT: Reserve what was charged, so that a larger frame later does not grow past it.
    pixels_.reserve(*animation_->retainedBytes() - canvas.size());
  }
  const std::size_t rowBytes = std::size_t(frame.width) * 4u;
  pixels_.resize(rowBytes * std::size_t(frame.height));
  if (!decode(frame, pixels_, frame.width * 4)) {
    return false;
  }

  const WebpFrame& previous = frames[index - 1];
  if (previous.clearAfter) {
    for (int row = 0; row < previous.height; ++row) {
      std::fill_n(canvas.data() + RowOffset(previous, row, canvasWidth),
                  std::size_t(previous.width) * 4u, std::uint8_t{0});
    }
  }
  for (int row = 0; row < frame.height; ++row) {
    const std::uint8_t* const source = pixels_.data() + std::size_t(row) * rowBytes;
    std::uint8_t* const destination = canvas.data() + RowOffset(frame, row, canvasWidth);
    if (!frame.blend) {
      std::copy_n(source, rowBytes, destination);
      continue;
    }
    for (std::size_t offset = 0; offset < rowBytes; offset += 4) {
      BlendPixel(source + offset, destination + offset);
    }
  }
  return true;
}

}  // namespace donner::svg
