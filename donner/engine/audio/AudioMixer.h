#pragma once
/// @file
/// Zero-allocation real-time stereo float32 audio mixer.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "donner/engine/audio/AudioTypes.h"
#include "donner/engine/audio/SpscQueue.h"

namespace donner::engine {

/// Operation kind queued from the control thread to the real-time mixer.
enum class AudioCommandType : uint8_t {
  StartVoice = 0,
  StopVoice = 1,
  SetVoiceGain = 2,
  SetVoicePan = 3,
  SetVoicePitch = 4,
  SetGroupVolume = 5,
  SetGroupMuted = 6,
  SetGroupPaused = 7,
  SetGroupVoiceLimit = 8,
  StopGroup = 9,
  SetMasterVolume = 10,
  SetMasterMuted = 11,
  UnloadSound = 12,
  Barrier = 13,
};

/// Trivially copyable command sent through the lock-free SPSC queue to \ref AudioMixer.
struct AudioCommand {
  AudioCommandType type = AudioCommandType::Barrier;  //!< Command kind.
  VoiceId voiceId = VoiceId::Invalid();               //!< Target voice handle, if applicable.
  AudioGroup group = AudioGroup::Effects;             //!< Target group, if applicable.
  uint8_t priority = 128;                             //!< Stealing priority for StartVoice.
  bool flag = false;                                  //!< Loop/mute/pause flag.
  uint32_t limit = 0;                                 //!< Voice limit for SetGroupVoiceLimit.
  float value = 0.0f;                                 //!< Primary scalar value (gain/pan/pitch).
  float pan = 0.0f;                                   //!< Pan for StartVoice.
  float pitch = 1.0f;                                 //!< Pitch ratio for StartVoice.
  float fadeSeconds = 0.0f;                           //!< Fade-in or fade-out duration in seconds.
  double startOffsetSeconds = 0.0;                    //!< Initial playback offset in seconds.
  const DecodedSound* sound = nullptr;                //!< Primary decoded PCM buffer (non-owning).
  const DecodedSound* chainedLoopSound = nullptr;     //!< Optional loop buffer chained after intro.
  uint64_t epoch = 0;                                 //!< Retirement epoch for UnloadSound/Barrier.
};

/**
 * Real-time stereo float32 audio mixer with fixed voice capacity and zero audio-thread allocations.
 *
 * Uses a stereo balance pan law where `pan = 0` preserves unit gain on both channels, `pan = -1`
 * routes fully left (`right = 0`), and `pan = +1` routes fully right (`left = 0`).
 *
 * All control mutations arrive via a lock-free SPSC command queue; \ref renderFrames never
 * allocates, never frees, and never acquires a mutex.
 */
class AudioMixer {
public:
  /// Maximum number of simultaneously active voices across all groups.
  static constexpr uint32_t kMaxVoices = 64;
  /// Capacity of the lock-free SPSC command ring buffer.
  static constexpr size_t kCommandQueueCapacity = 1024;

  /**
   * Constructs a mixer targeting \p sampleRateHz output sample rate.
   *
   * @param sampleRateHz Output mix sample rate in Hz (default 48000).
   */
  explicit AudioMixer(uint32_t sampleRateHz = 48000);

  AudioMixer(const AudioMixer&) = delete;
  AudioMixer& operator=(const AudioMixer&) = delete;

  /// Returns the output sample rate in Hz.
  uint32_t sampleRateHz() const noexcept { return sampleRateHz_; }

  /**
   * Enqueues a control command from the producer (main) thread.
   *
   * @param command Command to enqueue.
   * @return True if enqueued, or false if the command ring is full.
   */
  bool enqueueCommand(const AudioCommand& command) noexcept;

  /**
   * Drains all queued commands into mixer state.
   *
   * Must only be called from the audio thread, or from the owning thread when driving a
   * synchronous null output with no background audio thread.
   */
  void processCommands() noexcept;

  /**
   * Drains pending commands and renders interleaved stereo float32 PCM into \p interleavedStereo.
   *
   * Performs zero heap allocations and takes zero locks.
   *
   * @param interleavedStereo Destination buffer (2 floats per stereo frame).
   */
  void renderFrames(std::span<float> interleavedStereo) noexcept;

  /**
   * Returns true if \p id is currently active in the mixer (lock-free atomic read).
   *
   * @param id Voice handle to query.
   */
  bool isVoiceActive(VoiceId id) const noexcept;

  /// Returns total active voices across all groups (lock-free atomic read).
  uint32_t activeVoiceCount() const noexcept;

  /**
   * Returns active voices currently playing in \p group (lock-free atomic read).
   *
   * @param group Mixing group to query.
   */
  uint32_t activeVoiceCount(AudioGroup group) const noexcept;

  /// Returns the highest retirement epoch acknowledged by the audio thread.
  uint64_t processedEpoch() const noexcept {
    return processedEpoch_.load(std::memory_order_acquire);
  }

  /// Returns total stereo frames rendered since construction.
  uint64_t totalFramesRendered() const noexcept {
    return totalFramesRendered_.load(std::memory_order_acquire);
  }

private:
  struct GroupState {
    float volume = 1.0f;
    bool muted = false;
    bool paused = false;
    uint32_t voiceLimit = 16;
  };

  struct VoiceSlot {
    bool active = false;
    VoiceId id = VoiceId::Invalid();
    AudioGroup group = AudioGroup::Effects;
    uint8_t priority = 128;
    uint64_t startSequence = 0;
    const DecodedSound* sound = nullptr;
    const DecodedSound* chainedLoopSound = nullptr;
    double framePosition = 0.0;
    float gain = 1.0f;
    float pan = 0.0f;
    float pitch = 1.0f;
    bool loop = false;
    float fadeGain = 1.0f;
    float fadeStartGain = 1.0f;
    float fadeTarget = 1.0f;
    uint64_t fadeElapsedFrames = 0;
    uint64_t fadeTotalFrames = 0;
    bool stopOnFadeComplete = false;
  };

  void applyCommand(const AudioCommand& cmd) noexcept;
  void applyVoiceCommand(const AudioCommand& cmd) noexcept;
  void applyControlCommand(const AudioCommand& cmd) noexcept;
  void applyStartVoice(const AudioCommand& cmd) noexcept;
  void applyStopVoice(VoiceId id, float fadeOutSeconds) noexcept;
  void applyStopGroup(AudioGroup group, float fadeOutSeconds) noexcept;
  void applyUnloadSound(const DecodedSound* target, uint64_t epoch) noexcept;

  int32_t findSlotForVoice(AudioGroup group, uint8_t priority) const noexcept;
  int32_t findStealCandidate(bool filterGroup, AudioGroup group, uint8_t priority) const noexcept;
  int32_t findVoiceSlotById(VoiceId id) const noexcept;
  void deactivateSlot(uint32_t index) noexcept;
  void publishSlotState(uint32_t index) noexcept;
  void beginFadeOut(VoiceSlot& slot, uint32_t slotIndex, float fadeOutSeconds) noexcept;
  void mixVoice(uint32_t slotIndex, std::span<float> interleavedStereo, uint64_t frameCount,
                float groupGain) noexcept;
  bool advanceVoicePosition(VoiceSlot& slot, double step) noexcept;

  uint32_t sampleRateHz_ = 48000;
  float masterVolume_ = 1.0f;
  bool masterMuted_ = false;
  uint64_t nextStartSequence_ = 1;

  std::array<GroupState, kAudioGroupCount> groups_{};
  std::array<VoiceSlot, kMaxVoices> voices_{};
  std::array<std::atomic<uint64_t>, kMaxVoices> publishedVoiceIds_{};
  std::array<std::atomic<uint8_t>, kMaxVoices> publishedVoiceGroups_{};

  SpscQueue<AudioCommand, kCommandQueueCapacity> commandQueue_;
  std::atomic<uint64_t> processedEpoch_{0};
  std::atomic<uint64_t> totalFramesRendered_{0};
};

}  // namespace donner::engine
