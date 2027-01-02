#include "donner/engine/audio/AudioError.h"

namespace donner::engine {

std::ostream& operator<<(std::ostream& os, AudioErrorCode code) {
  switch (code) {
    case AudioErrorCode::InvalidArgument: return os << "InvalidArgument";
    case AudioErrorCode::EmptyInput: return os << "EmptyInput";
    case AudioErrorCode::UnsupportedFormat: return os << "UnsupportedFormat";
    case AudioErrorCode::DecodeFailed: return os << "DecodeFailed";
    case AudioErrorCode::LimitExceeded: return os << "LimitExceeded";
    case AudioErrorCode::FileReadFailed: return os << "FileReadFailed";
    case AudioErrorCode::SoundNotFound: return os << "SoundNotFound";
    case AudioErrorCode::VoiceLimitReached: return os << "VoiceLimitReached";
    case AudioErrorCode::CommandQueueFull: return os << "CommandQueueFull";
    case AudioErrorCode::DeviceInitFailed: return os << "DeviceInitFailed";
    case AudioErrorCode::OutputUnavailable: return os << "OutputUnavailable";
    case AudioErrorCode::ScriptParseError: return os << "ScriptParseError";
    case AudioErrorCode::WriteFailed: return os << "WriteFailed";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, const AudioError& error) {
  os << error.code;
  if (!error.message.empty()) {
    os << ": " << error.message;
  }
  return os;
}

}  // namespace donner::engine
