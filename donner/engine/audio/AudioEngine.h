#pragma once
/// @file
/// Handle-based audio engine managing loaded sounds, voices, music transitions, and outputs.

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/audio/AudioError.h"
#include "donner/engine/audio/AudioMixer.h"
#include "donner/engine/audio/AudioOutput.h"
#include "donner/engine/audio/AudioTypes.h"
#include "donner/engine/audio/RandomSoundPicker.h"

namespace donner::engine {

/// Configuration for creating an \ref AudioEngine instance.
struct AudioEngineConfig {
  AudioOutputConfig output;    //!< Output backend selection and mix sample rate.
  AudioLoadLimits loadLimits;  //!< Untrusted asset size, frame, and sound-count limits.
};

/**
 * High-level handle-based audio engine for games and tools.
 *
 * Owns decoded sound assets, a zero-allocation real-time \ref AudioMixer, and a pluggable
 * \ref AudioOutput (Null for deterministic testing/rendering, Miniaudio for native playback, or
 * WebAudio for browsers). All asset unloading retires buffers through mixer epochs so the audio
 * thread never frees memory.
 */
class AudioEngine {
public:
  /**
   * Creates and starts an \ref AudioEngine using the output backend specified in \p config.
   *
   * @param config Engine output and asset limit configuration.
   */
  static Expected<std::unique_ptr<AudioEngine>, AudioError> Create(
      const AudioEngineConfig& config = {});

  /**
   * Creates and starts an \ref AudioEngine with a caller-supplied \ref AudioOutput backend.
   *
   * @param output Output backend instance (must be non-null).
   * @param loadLimits Untrusted asset loading limits.
   */
  static Expected<std::unique_ptr<AudioEngine>, AudioError> CreateWithOutput(
      std::unique_ptr<AudioOutput> output, const AudioLoadLimits& loadLimits = {});

  ~AudioEngine();

  AudioEngine(const AudioEngine&) = delete;
  AudioEngine& operator=(const AudioEngine&) = delete;

  /// Loads WAV, MP3, or OGG audio bytes from memory subject to configured limits.
  Expected<SoundId, AudioError> loadFromMemory(std::span<const uint8_t> bytes,
                                               AudioFormatHint hint = AudioFormatHint::Auto);

  /// Reads and decodes a WAV, MP3, or OGG audio file subject to configured limits.
  Expected<SoundId, AudioError> loadFromFile(const std::filesystem::path& path,
                                             AudioFormatHint hint = AudioFormatHint::Auto);

  /// Loads raw interleaved float32 PCM samples (mono or stereo) subject to configured limits.
  Expected<SoundId, AudioError> loadPcm(std::span<const float> interleavedSamples,
                                        uint32_t channels, uint32_t sampleRateHz);

  /**
   * Unloads a loaded sound handle and stops voices referencing it.
   *
   * Decoded sample memory is retired safely until the mixer acknowledges the unload epoch.
   *
   * @param id Handle previously returned by a load method.
   * @return True if the handle was valid and unloaded, false otherwise.
   */
  bool unload(SoundId id);

  /// Returns metadata for \p id, or `std::nullopt` if invalid or unloaded.
  std::optional<SoundInfo> soundInfo(SoundId id) const;

  /// Returns the number of currently loaded sounds.
  uint32_t loadedSoundCount() const;

  /// Starts playback of \p sound with \p params, enforcing group voice limits and stealing.
  Expected<VoiceId, AudioError> play(SoundId sound, const PlayParams& params = {});

  /// Picks a non-repeating sound from \p picker and plays it with \p params.
  Expected<VoiceId, AudioError> playRandom(RandomSoundPicker& picker,
                                           const PlayParams& params = {});

  /// Stops \p voice immediately or with a linear fade-out over \p fadeOutSeconds.
  void stop(VoiceId voice, float fadeOutSeconds = 0.0f);

  /// Updates the linear gain of an active voice.
  void setVoiceGain(VoiceId voice, float gain);

  /// Updates the stereo pan (`[-1, 1]`) of an active voice.
  void setVoicePan(VoiceId voice, float pan);

  /// Updates the pitch multiplier (`> 0`) of an active voice.
  void setVoicePitch(VoiceId voice, float pitch);

  /// Returns true if \p voice is currently active in the mixer.
  bool isPlaying(VoiceId voice) const;

  /// Returns total active voices across all mixing groups.
  uint32_t activeVoiceCount() const;

  /// Returns active voices currently playing in \p group.
  uint32_t activeVoiceCount(AudioGroup group) const;

  /**
   * Starts or crossfades music with an optional intro section chaining sample-accurately into a
   * looping section.
   *
   * @param params Music track handles, gain, pitch, fade-in, and crossfade settings.
   */
  Expected<VoiceId, AudioError> playMusic(const MusicParams& params);

  /// Stops the currently playing music voice, optionally fading out over \p fadeOutSeconds.
  void stopMusic(float fadeOutSeconds = 0.0f);

  /// Updates the linear gain of the current music voice.
  void setMusicGain(float gain);

  /// Updates the pitch ratio of the current music voice.
  void setMusicPitch(float pitch);

  /// Returns the handle of the active music voice, or Invalid if none is playing.
  VoiceId currentMusicVoice() const;

  /// Returns true if the current music voice is actively playing.
  bool isMusicPlaying() const;

  /// Sets the linear volume multiplier for \p group (`>= 0`).
  void setGroupVolume(AudioGroup group, float volume);

  /// Returns the configured volume multiplier for \p group.
  float groupVolume(AudioGroup group) const;

  /// Mutes or unmutes \p group (muted voices keep advancing silently).
  void setGroupMuted(AudioGroup group, bool muted);

  /// Returns true if \p group is muted.
  bool isGroupMuted(AudioGroup group) const;

  /// Pauses or resumes \p group (paused voices freeze playback position and fades).
  void setGroupPaused(AudioGroup group, bool paused);

  /// Returns true if \p group is paused.
  bool isGroupPaused(AudioGroup group) const;

  /// Sets the maximum simultaneous voices allowed in \p group before stealing applies.
  void setGroupVoiceLimit(AudioGroup group, uint32_t limit);

  /// Returns the configured voice limit for \p group.
  uint32_t groupVoiceLimit(AudioGroup group) const;

  /// Stops all active voices in \p group, optionally fading out over \p fadeOutSeconds.
  void stopGroup(AudioGroup group, float fadeOutSeconds = 0.0f);

  /// Sets the master output volume multiplier (`>= 0`).
  void setMasterVolume(float volume);

  /// Returns the master volume multiplier.
  float masterVolume() const { return masterVolume_; }

  /// Mutes or unmutes master output.
  void setMasterMuted(bool muted);

  /// Returns true if master output is muted.
  bool isMasterMuted() const { return masterMuted_; }

  /// Reclaims unloaded sound buffers whose retirement epochs have been processed by the mixer.
  void update();

  /// Forwards a browser user input gesture to unlock Web Audio output.
  void notifyUserGesture();

  /// Returns true if the output backend is unlocked and audible.
  bool isOutputUnlocked() const;

  /// Returns the active output sample rate in Hz.
  uint32_t sampleRateHz() const;

  /// Returns the active output backend type.
  AudioOutputType outputType() const;

  /**
   * Renders interleaved stereo float32 frames synchronously (supported by Null and simulated Web
   * Audio outputs).
   *
   * @param interleavedStereo Destination buffer (2 floats per stereo frame).
   */
  Expected<void, AudioError> renderFrames(std::span<float> interleavedStereo);

  /**
   * Convenience helper rendering \p durationSeconds of stereo audio into a new vector.
   *
   * @param durationSeconds Duration to render in seconds (`>= 0`).
   */
  Expected<std::vector<float>, AudioError> renderSeconds(double durationSeconds);

  /// Direct access to the underlying mixer for low-level diagnostics and tests.
  AudioMixer& mixer() UTILS_LIFETIME_BOUND { return *mixer_; }

  /// Direct const access to the underlying mixer.
  const AudioMixer& mixer() const UTILS_LIFETIME_BOUND { return *mixer_; }

private:
  struct SoundSlot {
    uint32_t generation = 1;
    std::unique_ptr<DecodedSound> data;
  };

  struct RetiredSound {
    uint64_t epoch = 0;
    std::unique_ptr<DecodedSound> data;
  };

  struct GroupMirror {
    float volume = 1.0f;
    bool muted = false;
    bool paused = false;
    uint32_t voiceLimit = 16;
  };

  AudioEngine(std::unique_ptr<AudioOutput> output, const AudioLoadLimits& loadLimits);

  Expected<SoundId, AudioError> insertDecodedSound(DecodedSound decoded);
  const DecodedSound* resolveSound(SoundId id) const;
  Expected<std::pair<const DecodedSound*, const DecodedSound*>, AudioError> resolveMusicTracks(
      SoundId intro, SoundId loop) const;
  VoiceId allocateVoiceId();
  bool sendCommand(const AudioCommand& command);
  void flushIfSynchronous();
  void reclaimRetiredSounds();

  AudioLoadLimits loadLimits_;
  std::unique_ptr<AudioMixer> mixer_;
  std::unique_ptr<AudioOutput> output_;
  std::vector<SoundSlot> soundSlots_;
  std::vector<RetiredSound> retiredSounds_;
  uint32_t loadedSoundCount_ = 0;
  uint64_t nextVoiceRaw_ = 1;
  uint64_t nextRetireEpoch_ = 1;
  VoiceId currentMusicVoice_ = VoiceId::Invalid();
  float masterVolume_ = 1.0f;
  bool masterMuted_ = false;
  std::array<GroupMirror, kAudioGroupCount> groups_{};
};

}  // namespace donner::engine
