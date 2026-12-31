#include "donner/svg/components/resources/ImageComponent.h"

#include <utility>

#include "donner/svg/resources/ImageAnimation.h"

namespace donner::svg::components {

GifPlaybackState::GifPlaybackState() = default;

GifPlaybackState::~GifPlaybackState() {
  resetDecoder();
}

GifPlaybackState::GifPlaybackState(GifPlaybackState&&) noexcept = default;

GifPlaybackState& GifPlaybackState::operator=(GifPlaybackState&& other) noexcept {
  if (this != &other) {
    resetDecoder();
    familyBudget = std::move(other.familyBudget);
    decoderReservation = std::move(other.decoderReservation);
    decoder = std::move(other.decoder);
    playableFrameCount = other.playableFrameCount;
    displayedFrame = other.displayedFrame;
    caughtUp = other.caughtUp;
    decoderRefused = other.decoderRefused;
  }
  return *this;
}

void GifPlaybackState::resetDecoder() {
  decoder.reset();
  decoderReservation.reset();
}

LoadedImageComponent::LoadedImageComponent() : revision_(NextRevision()) {}

LoadedImageComponent::LoadedImageComponent(
    ImageResource loadedImage, std::shared_ptr<DecodedImageReservation> reservation,
    std::shared_ptr<DecodedImageReservation> animationReservation,
    std::shared_ptr<DocumentResourceFamilyBudget> familyBudget)
    : image(std::move(loadedImage)),
      revision_(NextRevision()),
      reservation_(std::move(reservation)),
      animationReservation_(std::move(animationReservation)) {
  playback_.familyBudget = std::move(familyBudget);
  if (!playback_.familyBudget && reservation_) {
    playback_.familyBudget = reservation_->family();
  }
  if (image && image->animation) {
    playback_.playableFrameCount = image->animation->frameCount();
  }
}

LoadedImageComponent::~LoadedImageComponent() {
  playback_.resetDecoder();
  image.reset();
  animationReservation_.reset();
  reservation_.reset();
}

LoadedImageComponent::LoadedImageComponent(const LoadedImageComponent& other)
    : refusedByLimit(other.refusedByLimit), revision_(other.revision_) {
  if (other.reservation_) {
    reservation_ = other.reservation_->duplicate();
    if (!reservation_) {
      refusedByLimit = true;
      return;
    }
  }
  image = other.image;
  playback_.familyBudget = other.playback_.familyBudget;
  playback_.displayedFrame = other.playback_.displayedFrame;
  if (other.animationReservation_) {
    animationReservation_ = other.animationReservation_->duplicateNonLatching();
    if (!animationReservation_ && image) {
      image->animation.reset();
    }
  }
  if (image && image->animation) {
    playback_.playableFrameCount = other.playback_.playableFrameCount > 0
                                       ? other.playback_.playableFrameCount
                                       : image->animation->frameCount();
  }
}

LoadedImageComponent& LoadedImageComponent::operator=(const LoadedImageComponent& other) {
  if (this != &other) {
    LoadedImageComponent copy(other);
    *this = std::move(copy);
  }
  return *this;
}

LoadedImageComponent::LoadedImageComponent(LoadedImageComponent&& other) noexcept = default;

LoadedImageComponent& LoadedImageComponent::operator=(LoadedImageComponent&& other) noexcept {
  if (this != &other) {
    playback_.resetDecoder();
    image.reset();
    animationReservation_.reset();
    reservation_.reset();

    revision_ = other.revision_;
    reservation_ = std::move(other.reservation_);
    animationReservation_ = std::move(other.animationReservation_);
    image = std::move(other.image);
    refusedByLimit = other.refusedByLimit;
    playback_ = std::move(other.playback_);
  }
  return *this;
}

LoadedLottieImageComponent::LoadedLottieImageComponent() : revision_(NextRevision()) {}

LoadedLottieImageComponent::LoadedLottieImageComponent(
    std::shared_ptr<const LottieImageInstance> loadedAnimation,
    std::shared_ptr<DecodedImageReservation> reservation)
    : animation(std::move(loadedAnimation)),
      displayedFrame(animation ? animation->inPoint() : 0.0),
      revision_(NextRevision()),
      reservation_(std::move(reservation)) {}

LoadedLottieImageComponent::~LoadedLottieImageComponent() {
  animation.reset();
  reservation_.reset();
}

LoadedLottieImageComponent::LoadedLottieImageComponent(const LoadedLottieImageComponent& other)
    : displayedFrame(other.displayedFrame),
      targetTimeSeconds(other.targetTimeSeconds),
      revision_(other.revision_) {
  if (other.reservation_) {
    reservation_ = other.reservation_->duplicate();
    if (!reservation_) {
      return;
    }
  }
  animation = other.animation;
}

LoadedLottieImageComponent& LoadedLottieImageComponent::operator=(
    const LoadedLottieImageComponent& other) {
  if (this != &other) {
    LoadedLottieImageComponent copy(other);
    *this = std::move(copy);
  }
  return *this;
}

LoadedLottieImageComponent::LoadedLottieImageComponent(
    LoadedLottieImageComponent&& other) noexcept = default;

LoadedLottieImageComponent& LoadedLottieImageComponent::operator=(
    LoadedLottieImageComponent&& other) noexcept {
  if (this != &other) {
    animation.reset();
    reservation_.reset();
    animation = std::move(other.animation);
    displayedFrame = other.displayedFrame;
    targetTimeSeconds = other.targetTimeSeconds;
    revision_ = other.revision_;
    reservation_ = std::move(other.reservation_);
  }
  return *this;
}

}  // namespace donner::svg::components
