#include "donner/engine/net/NetError.h"

namespace donner::engine {

std::ostream& operator<<(std::ostream& os, NetErrorCode code) {
  switch (code) {
    case NetErrorCode::InvalidUrl: return os << "InvalidUrl";
    case NetErrorCode::TlsNotSupported: return os << "TlsNotSupported";
    case NetErrorCode::InvalidArgument: return os << "InvalidArgument";
    case NetErrorCode::ConnectFailed: return os << "ConnectFailed";
    case NetErrorCode::HandshakeFailed: return os << "HandshakeFailed";
    case NetErrorCode::ProtocolError: return os << "ProtocolError";
    case NetErrorCode::FrameTooLarge: return os << "FrameTooLarge";
    case NetErrorCode::UnsupportedVersion: return os << "UnsupportedVersion";
    case NetErrorCode::MessageTooLarge: return os << "MessageTooLarge";
    case NetErrorCode::PayloadTruncated: return os << "PayloadTruncated";
    case NetErrorCode::InvalidUtf8: return os << "InvalidUtf8";
    case NetErrorCode::Disconnected: return os << "Disconnected";
    case NetErrorCode::QueueFull: return os << "QueueFull";
    case NetErrorCode::RateLimited: return os << "RateLimited";
    case NetErrorCode::RoomFull: return os << "RoomFull";
    case NetErrorCode::RoomNotFound: return os << "RoomNotFound";
    case NetErrorCode::NotAuthorized: return os << "NotAuthorized";
    case NetErrorCode::Timeout: return os << "Timeout";
    case NetErrorCode::IoError: return os << "IoError";
    case NetErrorCode::UnsupportedPlatform: return os << "UnsupportedPlatform";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, const NetError& error) {
  return os << error.code << "(" << error.message << ")";
}

NetError MakeNetError(NetErrorCode code, std::string_view message) {
  return NetError{code, std::string(message)};
}

}  // namespace donner::engine
