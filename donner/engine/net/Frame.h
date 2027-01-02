#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/net/NetError.h"

namespace donner::engine {

/// Wire protocol version for framed binary messages.
inline constexpr std::uint8_t kFrameProtocolVersion = 1;

/// Fixed byte length of the binary frame header (version, type, flags, sequence, length).
inline constexpr std::size_t kFrameHeaderBytes = 12;

/// Hard upper bound on any frame payload to prevent untrusted allocations.
inline constexpr std::uint32_t kHardMaxFramePayloadBytes = 1024u * 1024u;

/// Discriminant for framed binary messages carried over a WebSocket connection.
enum class FrameType : std::uint8_t {
  Data = 1,       //!< Application payload with monotonic sequence number.
  Ping = 2,       //!< Application-level keepalive probe.
  Pong = 3,       //!< Response to \ref FrameType::Ping echoing its payload.
  Resume = 4,     //!< Reconnect handshake carrying session token and last received sequence.
  ResumeAck = 5,  //!< Acknowledgement of \ref FrameType::Resume with peer's last received sequence.
  Ack = 6,        //!< Cumulative sequence acknowledgement for reliable delivery.
};

/// Prints a human-readable frame type name.
std::ostream& operator<<(std::ostream& os, FrameType type);

/// Resource limits enforced before allocating memory for incoming or outgoing frames.
struct FrameLimits {
  std::uint32_t maxPayloadBytes = 64u * 1024u;  //!< Maximum payload bytes per frame.
  std::uint32_t maxQueuedOutgoing = 128u;       //!< Maximum buffered outgoing frames.
  std::uint32_t maxQueuedIncoming = 128u;       //!< Maximum buffered incoming frames.
  std::uint32_t maxResumeBuffer = 64u;          //!< Maximum unacknowledged frames retained.
  std::uint32_t maxReorderBuffer = 64u;         //!< Maximum out-of-order incoming frames retained.
};

/// Framed binary message header and payload.
struct Frame {
  std::uint8_t version = kFrameProtocolVersion;  //!< Wire protocol version.
  FrameType type = FrameType::Data;              //!< Frame discriminant.
  std::uint16_t flags = 0;                       //!< Reserved flags (must be 0 in version 1).
  std::uint32_t sequence = 0;                    //!< Monotonic sequence number.
  std::vector<std::uint8_t> payload;             //!< Raw binary payload bytes.

  /// Equality comparison for tests.
  bool operator==(const Frame& other) const = default;
};

/// Payload of \ref FrameType::Resume and \ref FrameType::ResumeAck frames.
struct ResumePayload {
  std::uint64_t sessionToken = 0;     //!< Stable token identifying the logical connection.
  std::uint32_t lastReceivedSeq = 0;  //!< Highest contiguous sequence received by sender.

  /// Equality comparison for tests.
  bool operator==(const ResumePayload& other) const = default;
};

/// Fixed byte length of a serialized \ref ResumePayload.
inline constexpr std::size_t kResumePayloadBytes = 12;

/// Encodes @p frame into network-order wire bytes after checking @p limits.
/// @param frame Frame to serialize.
/// @param limits Payload size bounds.
/// @return Encoded wire bytes or a \ref NetError.
Expected<std::vector<std::uint8_t>, NetError> EncodeFrame(const Frame& frame,
                                                          const FrameLimits& limits = {});

/// Decodes and validates a single frame from untrusted @p bytes without over-allocating.
/// @param bytes Complete binary WebSocket message.
/// @param limits Payload size bounds checked before allocating.
/// @return Decoded \ref Frame or a \ref NetError.
Expected<Frame, NetError> DecodeFrame(std::span<const std::uint8_t> bytes,
                                      const FrameLimits& limits = {});

/// Serializes @p resume into a fixed 12-byte big-endian payload.
/// @param resume Resume metadata to encode.
/// @return Encoded 12-byte buffer.
std::vector<std::uint8_t> EncodeResumePayload(const ResumePayload& resume);

/// Decodes a \ref ResumePayload from @p bytes.
/// @param bytes Exact 12-byte payload.
/// @return Decoded \ref ResumePayload or a \ref NetError.
Expected<ResumePayload, NetError> DecodeResumePayload(std::span<const std::uint8_t> bytes);

/// Validates that @p data is well-formed UTF-8 without NUL or overlong encodings.
/// @param data Byte span to validate.
/// @return True when @p data is valid UTF-8.
bool IsValidUtf8(std::span<const std::uint8_t> data);

}  // namespace donner::engine
