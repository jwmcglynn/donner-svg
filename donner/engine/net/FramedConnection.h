#pragma once
/// @file

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/net/Frame.h"
#include "donner/engine/net/WebSocketClient.h"

namespace donner::engine {

/// Connection state of a \ref FramedConnection including reconnect/resume phases.
enum class FramedConnectionState : std::uint8_t {
  Disconnected,
  Connecting,
  Open,
  Reconnecting,
  Closed,
  Failed,
};

/// Prints a human-readable framed connection state.
std::ostream& operator<<(std::ostream& os, FramedConnectionState state);

/// Tuning and resource limits for \ref FramedConnection.
struct FramedConnectionConfig {
  WebSocketConfig ws;                    //!< Underlying WebSocket configuration.
  FrameLimits limits;                    //!< Frame payload and queue bounds.
  std::uint64_t sessionToken = 0;        //!< Logical connection token used for resume.
  std::uint32_t pingIntervalMs = 5000u;  //!< Interval between application-level pings (0 = off).
  std::uint32_t pongTimeoutMs = 15000u;  //!< Disconnect if no pong arrives within this window.
  std::uint32_t retransmitIntervalMs = 250u;  //!< Retransmit interval for unacked data frames.
  std::uint32_t reconnectBaseDelayMs = 250u;  //!< Initial reconnect backoff delay.
  std::uint32_t reconnectMaxDelayMs = 4000u;  //!< Cap on reconnect backoff delay.
  std::uint32_t maxReconnectAttempts = 5u;    //!< Reconnect attempts before entering Failed.
};

/// Events emitted by \ref FramedConnection.
struct FramedConnectionEvent {
  /// Event discriminant.
  enum class Kind : std::uint8_t {
    Opened,
    Resumed,
    Data,
    Closed,
    Error,
  };

  Kind kind = Kind::Error;            //!< Event category.
  std::uint32_t sequence = 0;         //!< Sequence number for Data events.
  std::vector<std::uint8_t> payload;  //!< Application bytes for Data events.
  std::uint16_t closeCode = 0;        //!< Close status for Closed events.
  std::string reason;                 //!< Optional close reason.
  NetError error;                     //!< Error details for Error events.
};

/// Reliable framed binary channel over a \ref WebSocketClient.
///
/// Enforces \ref FrameLimits, tracks sequence numbers with ordered delivery and bounded
/// retransmission/reordering, sends periodic application pings, and automatically reconnects and
/// replays unacknowledged frames with \ref FrameType::Resume.
class FramedConnection {
public:
  /// Factory used to build a fresh \ref WebSocketClient on initial connect and reconnect.
  using TransportFactory = std::function<std::unique_ptr<WebSocketClient>()>;

  /// Constructs a framed connection using @p factory (defaults to \ref CreateWebSocketClient).
  explicit FramedConnection(TransportFactory factory = CreateWebSocketClient);

  /// Starts connecting at monotonic time @p nowMs using @p config.
  /// @param config WebSocket, framing, ping, and reconnect settings.
  /// @param nowMs Current monotonic timestamp in milliseconds.
  /// @return Success or a \ref NetError.
  Expected<void, NetError> connect(const FramedConnectionConfig& config, std::uint64_t nowMs);

  /// Sends a framed binary data message with the next monotonic sequence number.
  /// @param payload Application bytes (bounded by \ref FrameLimits::maxPayloadBytes).
  /// @return Assigned sequence number or a \ref NetError.
  Expected<std::uint32_t, NetError> sendData(std::span<const std::uint8_t> payload);

  /// Gracefully closes the connection without triggering reconnect.
  /// @param code RFC 6455 close code.
  /// @param reason Optional short UTF-8 close reason.
  void close(std::uint16_t code = 1000, std::string_view reason = {});

  /// Pumps underlying transport I/O, keepalive pings, retransmissions, and reconnect backoff.
  /// @param nowMs Current monotonic timestamp in milliseconds.
  void tick(std::uint64_t nowMs);

  /// Pops the oldest pending \ref FramedConnectionEvent, or `std::nullopt` if empty.
  std::optional<FramedConnectionEvent> nextEvent();

  /// Returns the current connection state.
  [[nodiscard]] FramedConnectionState state() const { return state_; }

  /// Returns the highest contiguous sequence received from the peer.
  [[nodiscard]] std::uint32_t lastReceivedSequence() const { return lastReceivedSeq_; }

  /// Returns the highest sequence acknowledged by the peer.
  [[nodiscard]] std::uint32_t lastAckedSequence() const { return lastAckedSeq_; }

  /// Returns the number of unacknowledged outgoing frames currently retained for resume.
  [[nodiscard]] std::size_t unackedCount() const { return unackedOutgoing_.size(); }

  /// Returns the most recently measured ping round-trip time in milliseconds, if available.
  [[nodiscard]] std::optional<std::uint32_t> lastRttMs() const { return lastRttMs_; }

private:
  struct PendingOutgoing {
    Frame frame;
    std::vector<std::uint8_t> wireBytes;
    std::uint64_t lastSentMs = 0;
  };

  Expected<void, NetError> openTransport(std::uint64_t nowMs);
  void handleTransportEvent(WebSocketEvent&& event, std::uint64_t nowMs);
  void handleIncomingFrame(Frame&& frame, std::uint64_t nowMs);
  void deliverOrderedData();
  void acknowledgeUpTo(std::uint32_t ackSeq);
  void sendRawFrame(const Frame& frame);
  void replayUnacked(std::uint64_t nowMs);
  void beginReconnect(std::uint64_t nowMs, std::string_view reason);
  void emitEvent(FramedConnectionEvent event);

  TransportFactory factory_;
  std::unique_ptr<WebSocketClient> transport_;
  FramedConnectionConfig config_;
  FramedConnectionState state_ = FramedConnectionState::Disconnected;
  bool everOpened_ = false;
  bool intentionalClose_ = false;
  std::uint64_t lastTickMs_ = 0;
  std::uint64_t lastActivityMs_ = 0;
  std::uint64_t lastPingSentMs_ = 0;
  std::uint32_t pendingPingSeq_ = 0;
  bool awaitingPong_ = false;
  std::optional<std::uint32_t> lastRttMs_;
  std::uint32_t nextSendSeq_ = 1;
  std::uint32_t lastReceivedSeq_ = 0;
  std::uint32_t lastAckedSeq_ = 0;
  std::uint32_t reconnectAttempts_ = 0;
  std::uint64_t nextReconnectMs_ = 0;
  std::deque<PendingOutgoing> unackedOutgoing_;
  std::map<std::uint32_t, std::vector<std::uint8_t>> reorderBuffer_;
  std::deque<FramedConnectionEvent> events_;
};

}  // namespace donner::engine
