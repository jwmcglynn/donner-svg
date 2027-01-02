#include "donner/engine/audio/NullAudioOutput.h"

#include "donner/engine/audio/AudioMixer.h"

namespace donner::engine {

NullAudioOutput::NullAudioOutput(uint32_t sampleRateHz)
    : sampleRateHz_(sampleRateHz > 0 ? sampleRateHz : 48000) {}

Expected<void, AudioError> NullAudioOutput::start(AudioMixer& mixer) {
  mixer_ = &mixer;
  running_ = true;
  return {};
}

void NullAudioOutput::stop() {
  running_ = false;
  mixer_ = nullptr;
}

Expected<void, AudioError> NullAudioOutput::renderFrames(std::span<float> interleavedStereo) {
  if (!running_ || mixer_ == nullptr) {
    return Unexpected(
        AudioError{AudioErrorCode::OutputUnavailable, "NullAudioOutput is not started"});
  }
  if (interleavedStereo.size() % 2u != 0u) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument,
                                 "Interleaved stereo buffer length must be even"});
  }
  mixer_->renderFrames(interleavedStereo);
  return {};
}

}  // namespace donner::engine
