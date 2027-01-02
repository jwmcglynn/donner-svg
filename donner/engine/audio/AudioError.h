#pragma once
/// @file
/// Error types returned by the Donner audio engine.

#include <cstdint>
#include <ostream>
#include <string>

namespace donner::engine {

/// Failure category returned by audio operations.
enum class AudioErrorCode : uint8_t {
  InvalidArgument,    ///< A caller-provided argument is out of range or invalid.
  EmptyInput,         ///< Encoded audio input is empty.
  UnsupportedFormat,  ///< Audio format is unknown or unsupported.
  DecodeFailed,       ///< Audio stream failed to decode or produced invalid samples.
  LimitExceeded,      ///< Input exceeded configured byte, frame, channel, or sound limits.
  FileReadFailed,     ///< File could not be read within the configured size bound.
  SoundNotFound,      ///< SoundId does not refer to a currently loaded sound.
  VoiceLimitReached,  ///< Group or mixer voice limit was reached and no voice could be stolen.
  CommandQueueFull,   ///< Lock-free command queue to the mixer is full.
  DeviceInitFailed,   ///< Native or browser audio output failed to initialize.
  OutputUnavailable,  ///< Requested output operation is unavailable on the active backend.
  ScriptParseError,   ///< Event script syntax or parameter error.
  WriteFailed,        ///< Failed to write output audio data to disk.
};

/// Prints a human-readable name for \p code.
std::ostream& operator<<(std::ostream& os, AudioErrorCode code);

/// Error value returned via `donner::Expected`.
struct AudioError {
  AudioErrorCode code = AudioErrorCode::InvalidArgument;  //!< Error category.
  std::string message;                                    //!< Human-readable diagnostic detail.

  /// Equality comparison.
  bool operator==(const AudioError&) const = default;
};

/// Prints \p error as `<code>: <message>`.
std::ostream& operator<<(std::ostream& os, const AudioError& error);

}  // namespace donner::engine
