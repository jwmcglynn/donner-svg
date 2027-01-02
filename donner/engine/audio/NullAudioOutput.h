#pragma once
/// @file
/// Synchronous in-memory audio output backend used for tests and offline rendering.

#include <cstdint>
#include <span>

#include "donner/engine/audio/AudioOutput.h"

namespace donner::engine {

/**
 * Deterministic, threadless output backend that renders mixed stereo PCM into caller memory.
 */
class NullAudioOutput final : public AudioOutput {
public:
  /**
   * Constructs a null output targeting \p sampleRateHz.
   *
   * @param sampleRateHz Sample rate in Hz (default 48000).
   */
  explicit NullAudioOutput(uint32_t sampleRateHz = 48000);

  /// @copydoc AudioOutput::type
  AudioOutputType type() const noexcept override { return AudioOutputType::Null; }

  /// @copydoc AudioOutput::isSynchronous
  bool isSynchronous() const noexcept override { return true; }

  /// @copydoc AudioOutput::sampleRateHz
  uint32_t sampleRateHz() const noexcept override { return sampleRateHz_; }

  /// @copydoc AudioOutput::start
  Expected<void, AudioError> start(AudioMixer& mixer) override;

  /// @copydoc AudioOutput::stop
  void stop() override;

  /// @copydoc AudioOutput::isRunning
  bool isRunning() const noexcept override { return running_; }

  /// @copydoc AudioOutput::renderFrames
  Expected<void, AudioError> renderFrames(std::span<float> interleavedStereo) override;

private:
  uint32_t sampleRateHz_ = 48000;
  AudioMixer* mixer_ = nullptr;
  bool running_ = false;
};

}  // namespace donner::engine
