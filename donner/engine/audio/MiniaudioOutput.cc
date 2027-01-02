#include "donner/engine/audio/MiniaudioOutput.h"

#include <cstddef>
#include <span>

#include "donner/engine/audio/AudioMixer.h"

#if !defined(__EMSCRIPTEN__)
#include <miniaudio.h>
#endif

namespace donner::engine {

#if !defined(__EMSCRIPTEN__)

struct MiniaudioOutput::Impl {
  ma_device device{};
  AudioMixer* mixer = nullptr;
  bool initialized = false;

  static void DataCallback(ma_device* device, void* output, const void* input,
                           ma_uint32 frameCount) noexcept {
    (void)input;
    if (device == nullptr || output == nullptr || frameCount == 0) {
      return;
    }
    auto* self = static_cast<Impl*>(device->pUserData);
    if (self == nullptr || self->mixer == nullptr) {
      return;
    }
    // INVARIANT: Real-time audio thread callback must never allocate or block.
    const std::span<float> buffer(static_cast<float*>(output),
                                  static_cast<size_t>(frameCount) * 2u);
    self->mixer->renderFrames(buffer);
  }
};

MiniaudioOutput::MiniaudioOutput(const AudioOutputConfig& config)
    : sampleRateHz_(config.sampleRateHz > 0 ? config.sampleRateHz : 48000),
      bufferFrames_(config.bufferFrames > 0 ? config.bufferFrames : 512),
      impl_(std::make_unique<Impl>()) {}

MiniaudioOutput::~MiniaudioOutput() {
  stop();
}

Expected<void, AudioError> MiniaudioOutput::start(AudioMixer& mixer) {
  if (running_) {
    return {};
  }

  ma_device_config deviceConfig = ma_device_config_init(ma_device_type_playback);
  deviceConfig.playback.format = ma_format_f32;
  deviceConfig.playback.channels = 2;
  deviceConfig.sampleRate = sampleRateHz_;
  deviceConfig.periodSizeInFrames = bufferFrames_;
  deviceConfig.dataCallback = &Impl::DataCallback;
  deviceConfig.pUserData = impl_.get();

  impl_->mixer = &mixer;
  if (ma_device_init(nullptr, &deviceConfig, &impl_->device) != MA_SUCCESS) {
    impl_->mixer = nullptr;
    return Unexpected(
        AudioError{AudioErrorCode::DeviceInitFailed, "Failed to initialize miniaudio device"});
  }
  impl_->initialized = true;
  sampleRateHz_ = impl_->device.sampleRate;

  if (ma_device_start(&impl_->device) != MA_SUCCESS) {
    ma_device_uninit(&impl_->device);
    impl_->initialized = false;
    impl_->mixer = nullptr;
    return Unexpected(
        AudioError{AudioErrorCode::DeviceInitFailed, "Failed to start miniaudio playback device"});
  }

  running_ = true;
  return {};
}

void MiniaudioOutput::stop() {
  if (impl_ && impl_->initialized) {
    ma_device_uninit(&impl_->device);
    impl_->initialized = false;
    impl_->mixer = nullptr;
  }
  running_ = false;
}

#else

struct MiniaudioOutput::Impl {};

MiniaudioOutput::MiniaudioOutput(const AudioOutputConfig& config)
    : sampleRateHz_(config.sampleRateHz > 0 ? config.sampleRateHz : 48000),
      bufferFrames_(config.bufferFrames > 0 ? config.bufferFrames : 512) {}

MiniaudioOutput::~MiniaudioOutput() = default;

Expected<void, AudioError> MiniaudioOutput::start(AudioMixer& mixer) {
  (void)mixer;
  return Unexpected(
      AudioError{AudioErrorCode::OutputUnavailable,
                 "MiniaudioOutput is unavailable on WebAssembly; use WebAudioOutput"});
}

void MiniaudioOutput::stop() {
  running_ = false;
}

#endif

}  // namespace donner::engine
