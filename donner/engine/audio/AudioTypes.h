#pragma once
/// @file
/// Core handles, parameter structs, decoded PCM representation, and signal metrics for audio.

#include <compare>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <vector>

namespace donner::engine {

/// Generational handle identifying a loaded sound asset.
struct SoundId {
  uint64_t raw = 0;  //!< Packed generation and slot index; zero denotes an invalid handle.

  /// Returns an invalid handle.
  static constexpr SoundId Invalid() { return SoundId{0}; }

  /// Returns true when the handle is non-zero.
  constexpr bool isValid() const { return raw != 0; }

  /// Explicit boolean conversion returning \ref isValid.
  constexpr explicit operator bool() const { return isValid(); }

  /// Three-way comparison.
  auto operator<=>(const SoundId&) const = default;
  /// Equality comparison.
  bool operator==(const SoundId&) const = default;
};

/// Prints a \ref SoundId for diagnostics.
std::ostream& operator<<(std::ostream& os, SoundId id);

/// Generational handle identifying an active or previously started playing voice.
struct VoiceId {
  uint64_t raw = 0;  //!< Packed generation and voice slot index; zero denotes an invalid handle.

  /// Returns an invalid handle.
  static constexpr VoiceId Invalid() { return VoiceId{0}; }

  /// Returns true when the handle is non-zero.
  constexpr bool isValid() const { return raw != 0; }

  /// Explicit boolean conversion returning \ref isValid.
  constexpr explicit operator bool() const { return isValid(); }

  /// Three-way comparison.
  auto operator<=>(const VoiceId&) const = default;
  /// Equality comparison.
  bool operator==(const VoiceId&) const = default;
};

/// Prints a \ref VoiceId for diagnostics.
std::ostream& operator<<(std::ostream& os, VoiceId id);

/// Mixing groups for volume, mute, pause, and per-group voice stealing limits.
enum class AudioGroup : uint8_t {
  Music = 0,    ///< Background music and crossfaded tracks.
  Effects = 1,  ///< Sound effects and gameplay audio.
  Voice = 2,    ///< Spoken lines and vocal cues.
};

/// Total number of mixing groups.
inline constexpr size_t kAudioGroupCount = 3;

/// Converts an \ref AudioGroup to a zero-based array index.
constexpr size_t AudioGroupIndex(AudioGroup group) {
  return static_cast<size_t>(group);
}

/// Prints an \ref AudioGroup name.
std::ostream& operator<<(std::ostream& os, AudioGroup group);

/// Optional format hint for decoding encoded audio bytes.
enum class AudioFormatHint : uint8_t {
  Auto = 0,  ///< Detect format from container header bytes.
  Wav = 1,   ///< RIFF WAVE container.
  Mp3 = 2,   ///< MPEG Layer III stream.
  Ogg = 3,   ///< OGG Vorbis stream.
};

/// Prints an \ref AudioFormatHint name.
std::ostream& operator<<(std::ostream& os, AudioFormatHint hint);

/// Safety limits applied before allocating memory for untrusted audio assets.
struct AudioLoadLimits {
  size_t maxEncodedBytes = 32u * 1024u * 1024u;    //!< Maximum accepted encoded input size.
  uint64_t maxDecodedFrames = 48000u * 60u * 15u;  //!< Maximum decoded PCM frames per sound.
  size_t maxDecodedBytes = 64u * 1024u * 1024u;    //!< Maximum decoded float32 byte size.
  uint32_t maxChannels = 8u;                       //!< Maximum accepted source channel count.
  uint32_t minSampleRateHz = 4000u;                //!< Minimum accepted source sample rate.
  uint32_t maxSampleRateHz = 192000u;              //!< Maximum accepted source sample rate.
  uint32_t maxLoadedSounds = 1024u;                //!< Maximum simultaneously loaded sounds.
};

/// Metadata describing a loaded sound.
struct SoundInfo {
  uint64_t frameCount = 0;    //!< Total PCM frames in the sound.
  uint32_t sampleRateHz = 0;  //!< Source sample rate in Hz.
  uint32_t channels = 0;      //!< Decoded channel count (1 for mono, 2 for stereo).

  /// Returns the duration of the sound in seconds.
  double durationSeconds() const {
    return sampleRateHz > 0 ? static_cast<double>(frameCount) / static_cast<double>(sampleRateHz)
                            : 0.0;
  }

  /// Equality comparison.
  bool operator==(const SoundInfo&) const = default;
};

/// Prints \ref SoundInfo for diagnostics.
std::ostream& operator<<(std::ostream& os, const SoundInfo& info);

/// Immutable decoded PCM float32 audio buffer normalized to mono or stereo.
struct DecodedSound {
  std::vector<float> samples;  //!< Interleaved float32 PCM samples.
  uint32_t channels = 0;       //!< Channel count (1 or 2).
  uint32_t sampleRateHz = 0;   //!< Sample rate in Hz.

  /// Returns the number of PCM frames stored in \ref samples.
  uint64_t frameCount() const {
    return channels > 0 ? static_cast<uint64_t>(samples.size() / channels) : 0;
  }

  /// Returns the duration of this buffer in seconds.
  double durationSeconds() const {
    return sampleRateHz > 0 ? static_cast<double>(frameCount()) / static_cast<double>(sampleRateHz)
                            : 0.0;
  }

  /// Builds a \ref SoundInfo summary of this decoded sound.
  SoundInfo info() const {
    return SoundInfo{
        .frameCount = frameCount(),
        .sampleRateHz = sampleRateHz,
        .channels = channels,
    };
  }
};

/// Playback parameters for starting a voice.
struct PlayParams {
  AudioGroup group = AudioGroup::Effects;  //!< Target mixing group.
  uint8_t priority = 128;                  //!< Stealing priority; larger value is higher priority.
  float gain = 1.0f;                       //!< Linear amplitude multiplier (>= 0).
  float pan = 0.0f;                 //!< Stereo balance in [-1, 1] (-1 left, 0 center, 1 right).
  float pitch = 1.0f;               //!< Playback speed/pitch ratio (> 0, 1.0 is normal).
  bool loop = false;                //!< Whether playback loops seamlessly upon reaching end.
  double startOffsetSeconds = 0.0;  //!< Initial playback offset in seconds (>= 0).
  float fadeInSeconds = 0.0f;       //!< Optional linear fade-in duration in seconds (>= 0).
};

/// Parameters for starting or crossfading music with an optional intro and seamless loop section.
struct MusicParams {
  SoundId intro = SoundId::Invalid();  //!< Optional intro clip played once before \ref loop.
  SoundId loop = SoundId::Invalid();   //!< Looping clip started sample-accurately after \ref intro.
  float gain = 1.0f;                   //!< Linear gain multiplier for the music track.
  float pitch = 1.0f;                  //!< Playback pitch ratio (> 0).
  float fadeInSeconds = 0.0f;          //!< Fade-in time when no previous music is crossfading.
  float crossFadeSeconds = 0.0f;       //!< Crossfade duration when replacing playing music.
  uint8_t priority = 255;              //!< Priority within \ref AudioGroup::Music.
};

/// Numeric measurements extracted from a rendered stereo float32 buffer.
struct AudioMetrics {
  float peak = 0.0f;                   //!< Maximum absolute sample amplitude across both channels.
  float leftPeak = 0.0f;               //!< Maximum absolute amplitude in the left channel.
  float rightPeak = 0.0f;              //!< Maximum absolute amplitude in the right channel.
  float rms = 0.0f;                    //!< Root-mean-square amplitude across all samples.
  uint64_t totalFrames = 0;            //!< Total stereo frames analyzed.
  uint64_t firstNonSilentFrame = 0;    //!< First frame exceeding the silence threshold.
  uint64_t lastNonSilentFrame = 0;     //!< One past the last frame exceeding the silence threshold.
  bool hasSignal = false;              //!< True if at least one frame exceeded the threshold.
  double startTimeSeconds = 0.0;       //!< Start time corresponding to \ref firstNonSilentFrame.
  double activeDurationSeconds = 0.0;  //!< Active span from first to last non-silent frame.

  /// Equality comparison.
  bool operator==(const AudioMetrics&) const = default;
};

/// Prints \ref AudioMetrics for test diagnostics.
std::ostream& operator<<(std::ostream& os, const AudioMetrics& metrics);

/**
 * Computes peak, RMS, start time, and active duration metrics over an interleaved stereo buffer.
 *
 * @param interleavedStereo Interleaved stereo float32 PCM samples (2 floats per frame).
 * @param sampleRateHz Sample rate in Hz.
 * @param silenceThreshold Minimum absolute sample amplitude considered non-silent.
 */
AudioMetrics MeasureAudio(std::span<const float> interleavedStereo, uint32_t sampleRateHz,
                          float silenceThreshold = 1e-4f);

/**
 * Estimates the fundamental frequency of a mono-mixed stereo signal via rising zero-crossings.
 *
 * @param interleavedStereo Interleaved stereo float32 PCM samples.
 * @param sampleRateHz Sample rate in Hz.
 */
double EstimateFrequencyHz(std::span<const float> interleavedStereo, uint32_t sampleRateHz);

}  // namespace donner::engine
