#pragma once
/// @file
/// Abstract audio output backend interface for native, Web Audio, and in-memory null outputs.

#include <cstdint>
#include <span>

#include "donner/base/Expected.h"
#include "donner/engine/audio/AudioError.h"

namespace donner::engine {

class AudioMixer;

/// Selects which audio output backend an \ref AudioEngine uses.
enum class AudioOutputType : uint8_t {
  Null = 0,       ///< Deterministic in-memory output driven explicitly by caller.
  Miniaudio = 1,  ///< Native OS audio playback device via miniaudio.
  WebAudio = 2,   ///< Browser Web Audio output with user-gesture unlock.
};

/// Prints an \ref AudioOutputType name.
inline std::ostream& operator<<(std::ostream& os, AudioOutputType type) {
  switch (type) {
    case AudioOutputType::Null: return os << "Null";
    case AudioOutputType::Miniaudio: return os << "Miniaudio";
    case AudioOutputType::WebAudio: return os << "WebAudio";
  }
  return os << "Unknown";
}

/// Configuration used to initialize an audio output backend.
struct AudioOutputConfig {
  AudioOutputType type = AudioOutputType::Null;  //!< Backend implementation to instantiate.
  uint32_t sampleRateHz = 48000;                 //!< Target stereo mix sample rate in Hz.
  uint32_t bufferFrames = 512;                   //!< Preferred callback period size in frames.
};

/**
 * Abstract output sink pulling stereo float32 PCM frames from an \ref AudioMixer.
 */
class AudioOutput {
public:
  virtual ~AudioOutput() = default;

  /// Returns the concrete backend type of this output.
  virtual AudioOutputType type() const noexcept = 0;

  /// Returns true if rendering happens synchronously on the caller's thread (no audio thread).
  virtual bool isSynchronous() const noexcept = 0;

  /// Returns the active output sample rate in Hz.
  virtual uint32_t sampleRateHz() const noexcept = 0;

  /**
   * Starts the output backend and binds it to \p mixer.
   *
   * @param mixer Mixer supplying mixed stereo float32 PCM frames.
   */
  virtual Expected<void, AudioError> start(AudioMixer& mixer) = 0;

  /// Stops audio callbacks and releases any hardware or browser audio context resources.
  virtual void stop() = 0;

  /// Returns true if the output is started and running.
  virtual bool isRunning() const noexcept = 0;

  /// Notifies the output that a user input gesture occurred (unlocks Web Audio contexts).
  virtual void notifyUserGesture() noexcept {}

  /// Returns true if the output is unlocked and audible (always true for native and null outputs).
  virtual bool isUnlocked() const noexcept { return true; }

  /**
   * Synchronously renders interleaved stereo float32 frames (supported by synchronous null output).
   *
   * @param interleavedStereo Destination buffer (2 floats per stereo frame).
   */
  virtual Expected<void, AudioError> renderFrames(std::span<float> interleavedStereo) {
    (void)interleavedStereo;
    return Unexpected(AudioError{AudioErrorCode::OutputUnavailable,
                                 "Synchronous renderFrames is only supported on NullAudioOutput"});
  }
};

}  // namespace donner::engine
