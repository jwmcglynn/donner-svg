#pragma once
/// @file
/// Browser Web Audio output backend with user-gesture unlock handling.

#include <atomic>
#include <cstdint>
#include <ostream>
#include <span>
#include <vector>

#include "donner/engine/audio/AudioOutput.h"

namespace donner::engine {

/// Lifecycle state of browser Web Audio autoplay unlock.
enum class WebAudioUnlockState : uint8_t {
  Uninitialized = 0,  ///< AudioContext has not been created yet.
  Locked = 1,         ///< Context is suspended awaiting the first user gesture.
  Unlocked = 2,       ///< Context is unlocked and delivering mixed audio frames.
};

/// Prints a \ref WebAudioUnlockState name.
std::ostream& operator<<(std::ostream& os, WebAudioUnlockState state);

/**
 * Browser Web Audio output backend that unlocks its `AudioContext` on the first user gesture.
 *
 * Under Emscripten, installs gesture listeners (`pointerdown`, `keydown`, `touchstart`,
 * `mousedown`) to resume the browser `AudioContext`, and pulls stereo float32 PCM from
 * \ref AudioMixer using a pre-allocated buffer so rendering never allocates.
 *
 * On native builds, can optionally be instantiated with \p simulateForTests set to true to
 * deterministically test the locked -> gesture -> unlocked transition without a browser.
 */
class WebAudioOutput final : public AudioOutput {
public:
  /**
   * Constructs a Web Audio output backend.
   *
   * @param config Output sample rate and callback buffer size.
   * @param simulateForTests When true on native builds, simulates browser unlock behavior without
   *                         requiring Emscripten.
   */
  explicit WebAudioOutput(const AudioOutputConfig& config = {}, bool simulateForTests = false);

  ~WebAudioOutput() override;

  WebAudioOutput(const WebAudioOutput&) = delete;
  WebAudioOutput& operator=(const WebAudioOutput&) = delete;

  /// @copydoc AudioOutput::type
  AudioOutputType type() const noexcept override { return AudioOutputType::WebAudio; }

  /// @copydoc AudioOutput::isSynchronous
  bool isSynchronous() const noexcept override { return simulateForTests_; }

  /// @copydoc AudioOutput::sampleRateHz
  uint32_t sampleRateHz() const noexcept override { return sampleRateHz_; }

  /// @copydoc AudioOutput::start
  Expected<void, AudioError> start(AudioMixer& mixer) override;

  /// @copydoc AudioOutput::stop
  void stop() override;

  /// @copydoc AudioOutput::isRunning
  bool isRunning() const noexcept override { return running_; }

  /// @copydoc AudioOutput::notifyUserGesture
  void notifyUserGesture() noexcept override;

  /// @copydoc AudioOutput::isUnlocked
  bool isUnlocked() const noexcept override {
    return unlockState_.load(std::memory_order_acquire) == WebAudioUnlockState::Unlocked;
  }

  /// Returns the current unlock state of the Web Audio context.
  WebAudioUnlockState unlockState() const noexcept {
    return unlockState_.load(std::memory_order_acquire);
  }

  /**
   * Renders frames in simulated test mode (outputs silence while locked, live mix once unlocked).
   *
   * @param interleavedStereo Destination stereo float32 buffer.
   */
  Expected<void, AudioError> renderFrames(std::span<float> interleavedStereo) override;

  /// Internal callback invoked by the Emscripten Web Audio bridge to render into the scratch
  /// buffer.
  void renderBridgeFrames(uint32_t frameCount) noexcept;

  /// Internal callback invoked by JavaScript when the `AudioContext` transitions to `running`.
  void markUnlockedFromBridge() noexcept;

private:
  uint32_t sampleRateHz_ = 48000;
  uint32_t bufferFrames_ = 512;
  bool simulateForTests_ = false;
  bool running_ = false;
  AudioMixer* mixer_ = nullptr;
  std::vector<float> scratchBuffer_;
  std::atomic<WebAudioUnlockState> unlockState_{WebAudioUnlockState::Uninitialized};
};

}  // namespace donner::engine
