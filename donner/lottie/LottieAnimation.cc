#include "donner/lottie/LottieAnimation.h"

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <utility>

#include "donner/lottie/DotLottie.h"
#include "donner/lottie/LottieParser.h"
#include "donner/lottie/LottieTypes.h"

namespace donner::lottie {

Animation::Animation(std::shared_ptr<const AnimationData> data) : data_(std::move(data)) {}

bool Animation::LooksLikeDotLottie(std::span<const std::uint8_t> bytes) {
  return donner::lottie::LooksLikeDotLottie(bytes);
}

bool Animation::LooksLikeLottieJson(std::span<const std::uint8_t> bytes) {
  std::size_t index = 0;
  while (index < bytes.size()) {
    const std::uint8_t ch = bytes[index];
    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
      ++index;
      continue;
    }
    return ch == '{';
  }
  return false;
}

Animation::ParseResult Animation::FromJson(std::span<const std::uint8_t> bytes,
                                           const LottieLimits& limits) {
  auto parsed = ParseLottieJson(bytes, limits);
  if (const LottieError* error = std::get_if<LottieError>(&parsed)) {
    return *error;
  }
  return Animation(
      std::make_shared<const AnimationData>(std::get<AnimationData>(std::move(parsed))));
}

Animation::ParseResult Animation::FromJson(std::string_view jsonText, const LottieLimits& limits) {
  const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(jsonText.data()),
                                            jsonText.size());
  return FromJson(bytes, limits);
}

Animation::ParseResult Animation::FromDotLottie(std::span<const std::uint8_t> bytes,
                                                std::string_view animationId,
                                                const LottieLimits& limits) {
  if (bytes.size() > limits.maxInputBytes) {
    return LottieError{LottieError::Code::InputTooLarge, ".lottie input exceeds maximum byte size"};
  }

  DotLottieLimits zipLimits;
  zipLimits.maxArchiveBytes = limits.maxInputBytes;
  zipLimits.maxEntries = limits.maxArchiveEntries;
  zipLimits.maxEntryUncompressedBytes = limits.maxUncompressedBytes;
  zipLimits.maxTotalUncompressedBytes = limits.maxUncompressedBytes;
  zipLimits.maxCompressionRatio = limits.maxCompressionRatio;
  zipLimits.maxJsonDepth = limits.maxJsonDepth;

  auto extracted = ExtractDotLottieAnimation(bytes, animationId, zipLimits);
  if (const DotLottieError* error = std::get_if<DotLottieError>(&extracted)) {
    LottieError::Code code = LottieError::Code::InvalidArchive;
    if (error->code == DotLottieError::Code::ArchiveTooLarge ||
        error->code == DotLottieError::Code::TooManyEntries ||
        error->code == DotLottieError::Code::EntryTooLarge ||
        error->code == DotLottieError::Code::ManifestTooComplex ||
        error->code == DotLottieError::Code::CompressionRatioExceeded ||
        error->code == DotLottieError::Code::TotalSizeExceeded) {
      code = LottieError::Code::LimitExceeded;
    } else if (error->code == DotLottieError::Code::AnimationNotFound) {
      code = LottieError::Code::AnimationNotFound;
    }
    return LottieError{code, error->message};
  }

  const auto& content = std::get<DotLottieContent>(extracted);
  LottieLimits jsonLimits = limits;
  jsonLimits.maxInputBytes = std::max(limits.maxInputBytes, limits.maxUncompressedBytes);
  return FromJson(content.animationJson, jsonLimits);
}

Animation::ParseResult Animation::FromBytes(std::span<const std::uint8_t> bytes,
                                            const LottieLimits& limits) {
  if (bytes.size() > limits.maxInputBytes) {
    return LottieError{LottieError::Code::InputTooLarge, "Lottie input exceeds maximum byte size"};
  }
  if (LooksLikeDotLottie(bytes)) {
    return FromDotLottie(bytes, {}, limits);
  }
  if (LooksLikeLottieJson(bytes)) {
    return FromJson(bytes, limits);
  }
  return LottieError{LottieError::Code::InvalidJson,
                     "Input is neither a .lottie ZIP archive nor a Lottie JSON object"};
}

Vector2d Animation::size() const {
  return data_ ? Vector2d(data_->width, data_->height) : Vector2d::Zero();
}

double Animation::width() const {
  return data_ ? data_->width : 0.0;
}

double Animation::height() const {
  return data_ ? data_->height : 0.0;
}

double Animation::frameRate() const {
  return data_ ? data_->frameRate : 0.0;
}

double Animation::inPoint() const {
  return data_ ? data_->inPoint : 0.0;
}

double Animation::outPoint() const {
  return data_ ? data_->outPoint : 0.0;
}

double Animation::durationSeconds() const {
  if (!data_ || data_->frameRate <= 0.0 || data_->outPoint <= data_->inPoint) {
    return 0.0;
  }
  return (data_->outPoint - data_->inPoint) / data_->frameRate;
}

RcString Animation::name() const {
  return data_ ? data_->name : RcString();
}

RcString Animation::version() const {
  return data_ ? data_->version : RcString();
}

std::size_t Animation::layerCount() const {
  return data_ ? data_->layers.size() : 0u;
}

std::size_t Animation::assetCount() const {
  return data_ ? data_->assets.size() : 0u;
}

std::size_t Animation::retainedBytes() const {
  return data_ ? data_->retainedBytes : 0u;
}

}  // namespace donner::lottie
