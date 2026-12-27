#include "donner/svg/resources/ImageAnimation.h"

#include <algorithm>
#include <utility>

namespace donner::svg {
namespace {

constexpr std::uint32_t kMinimumDelayMs = 100;
constexpr std::uint32_t kClampedDelayThresholdMs = 10;

std::uint64_t WorkBudget(std::size_t inputBytes, const ImageAnimationLimits& limits) {
  const std::uint64_t ratioBudget =
      inputBytes > limits.maxDecodedBytesPerPass /
                       std::max<std::uint64_t>(limits.maxDecodedBytesPerInputByte, 1)
          ? limits.maxDecodedBytesPerPass
          : inputBytes * limits.maxDecodedBytesPerInputByte;
  return std::min(limits.maxDecodedBytesPerPass, std::max(limits.minimumDecodedBytes, ratioBudget));
}

}  // namespace

std::uint32_t ClampedFrameDelayMs(std::uint32_t delayMs) {
  return delayMs <= kClampedDelayThresholdMs ? kMinimumDelayMs : delayMs;
}

ImageFrameAdmission::ImageFrameAdmission(Vector2i canvasSize, std::size_t encodedBytes,
                                         const ImageAnimationLimits& limits)
    : canvasBytes_(std::uint64_t(canvasSize.x) * std::uint64_t(canvasSize.y) * 4u),
      workBudget_(WorkBudget(encodedBytes, limits)),
      maxFrames_(limits.maxFrames),
      maxTotalDurationMs_(limits.maxTotalDurationMs) {}

bool ImageFrameAdmission::admit(std::uint32_t delayMs) {
  if (frames_ >= maxFrames_ || totalDurationMs_ + delayMs > maxTotalDurationMs_ ||
      decodedBytesPerPass_ + canvasBytes_ > workBudget_) {
    return false;
  }
  ++frames_;
  totalDurationMs_ += delayMs;
  decodedBytesPerPass_ += canvasBytes_;
  return true;
}

void ImageFrameDecoder::restart() {
  canvas_.assign(std::size_t(size_.x) * std::size_t(size_.y) * 4u, 0);
  currentFrame_.reset();
  decodedBytes_ = 0;
}

std::vector<std::uint8_t> ImageFrameDecoder::takeCanvas() {
  currentFrame_.reset();
  decodedBytes_ = 0;
  return std::move(canvas_);
}

bool ImageFrameDecoder::advance() {
  const std::size_t next = currentFrame_ ? *currentFrame_ + 1 : 0;
  if (next >= playableFrameCount_) {
    return false;
  }
  if (!currentFrame_ && canvas_.empty()) {
    restart();
  }
  if (!drawFrame(next, canvas_)) {
    playableFrameCount_ = next;
    return false;
  }
  decodedBytes_ += canvas_.size();
  currentFrame_ = next;
  return true;
}

}  // namespace donner::svg
