#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string_view>

namespace donner::ipc {

/// Reason a message could not be decoded or encoded.
enum class IpcErrorCode : std::uint8_t {
  /// The buffer ends before the frame does. More bytes from the peer can complete it.
  IncompleteFrame,
  BadMagic,            ///< The frame does not start with the magic number of the protocol.
  UnsupportedVersion,  ///< The peer uses another version of the protocol.
  UnknownMessageType,  ///< The message type is not one that the receiver accepts.
  TruncatedField,      ///< A field needs more bytes than its message or list has left.
  TrailingBytes,       ///< A message or list has bytes left after its last field.
  LimitExceeded,       ///< A size, count or depth is above its limit.
  InvalidValue,        ///< A `bool` or enum field holds a value outside its type.
};

/// Outputs the name of the error code.
std::ostream& operator<<(std::ostream& os, IpcErrorCode code);

/**
 * Describes why a message was rejected.
 *
 * It holds only numbers and names from the receiver's own schema, never bytes from the peer, so it
 * is safe to write to a log or a terminal.
 */
struct IpcError {
  IpcErrorCode code = IpcErrorCode::IncompleteFrame;  //!< Reason for the error.
  std::string_view field = {};  //!< Schema name of the field, or empty for the frame or message.
  std::size_t offset = 0;       //!< Position in bytes from the start of the frame or \ref List.
  std::uint64_t actual = 0;     //!< Size, count or value that was found.
  std::uint64_t expected = 0;  //!< Required value, or the limit that \ref actual is above or below.

  /// Returns true if all members are equal.
  bool operator==(const IpcError& other) const = default;

  /// Outputs a one-line description.
  friend std::ostream& operator<<(std::ostream& os, const IpcError& error);
};

}  // namespace donner::ipc
