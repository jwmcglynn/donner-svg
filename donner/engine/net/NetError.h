#pragma once
/// @file

#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>

namespace donner::engine {

/// Categorized error codes for the networking module.
enum class NetErrorCode : std::uint8_t {
  InvalidUrl,
  TlsNotSupported,
  InvalidArgument,
  ConnectFailed,
  HandshakeFailed,
  ProtocolError,
  FrameTooLarge,
  UnsupportedVersion,
  MessageTooLarge,
  PayloadTruncated,
  InvalidUtf8,
  Disconnected,
  QueueFull,
  RateLimited,
  RoomFull,
  RoomNotFound,
  NotAuthorized,
  Timeout,
  IoError,
  UnsupportedPlatform,
};

/// Prints a human-readable error code name for diagnostics and tests.
std::ostream& operator<<(std::ostream& os, NetErrorCode code);

/// Value-type error returned by networking operations (exceptions are disabled).
struct NetError {
  NetErrorCode code = NetErrorCode::ProtocolError;  //!< Categorized failure reason.
  std::string message;                              //!< Diagnostic description.

  /// Equality comparison for tests and callers.
  bool operator==(const NetError& other) const = default;
};

/// Formats a \ref NetError for logging and gtest output.
std::ostream& operator<<(std::ostream& os, const NetError& error);

/// Returns a \ref NetError constructed from @p code and @p message.
NetError MakeNetError(NetErrorCode code, std::string_view message);

}  // namespace donner::engine
