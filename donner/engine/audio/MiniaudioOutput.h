#pragma once
/// @file
/// Native OS audio playback output backend powered by miniaudio.

#include <cstdint>
#include <memory>

#include "donner/engine/audio/AudioOutput.h"

namespace donner::engine {

/**
 * Native playback output backed by a miniaudio `ma_device`.
 *
 * The real-time device callback invokes \ref AudioMixer::renderFrames directly without taking locks
 * or performing heap allocations.
 */
class MiniaudioOutput final : public AudioOutput {
public:
  /**
   * Constructs a native miniaudio output with \p config.
   *
   * @param config Output sample rate and preferred callback period.
   */
  explicit MiniaudioOutput(const AudioOutputConfig& config = {});

  ~MiniaudioOutput() override;

  MiniaudioOutput(const MiniaudioOutput&) = delete;
  MiniaudioOutput& operator=(const MiniaudioOutput&) = delete;

  /// @copydoc AudioOutput::type
  AudioOutputType type() const noexcept override { return AudioOutputType::Miniaudio; }

  /// @copydoc AudioOutput::isSynchronous
  bool isSynchronous() const noexcept override { return false; }

  /// @copydoc AudioOutput::sampleRateHz
  uint32_t sampleRateHz() const noexcept override { return sampleRateHz_; }

  /// @copydoc AudioOutput::start
  Expected<void, AudioError> start(AudioMixer& mixer) override;

  /// @copydoc AudioOutput::stop
  void stop() override;

  /// @copydoc AudioOutput::isRunning
  bool isRunning() const noexcept override { return running_; }

private:
  struct Impl;

  uint32_t sampleRateHz_ = 48000;
  uint32_t bufferFrames_ = 512;
  bool running_ = false;
  std::unique_ptr<Impl> impl_;
};

}  // namespace donner::engine
