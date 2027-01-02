#pragma once
/// @file

#include <cstdint>
#include <deque>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/net/FramedConnection.h"
#include "donner/engine/net/NetError.h"

namespace donner::engine {

/// Role of a participant in a two-player session.
enum class PeerRole : std::uint8_t {
  None = 0,
  Host = 1,
  Guest = 2,
};

/// Prints a human-readable peer role name.
std::ostream& operator<<(std::ostream& os, PeerRole role);

/// Lifecycle state of a two-player \ref Session.
enum class SessionState : std::uint8_t {
  Disconnected,
  Connecting,
  Lobby,
  Playing,
  Ended,
};

/// Prints a human-readable session state name.
std::ostream& operator<<(std::ostream& os, SessionState state);

/// Wire discriminant for binary session messages inside \ref FrameType::Data payloads.
enum class SessionMessageType : std::uint8_t {
  Hello = 1,
  Ready = 2,
  MatchStart = 3,
  TurnInput = 4,
  TurnHash = 5,
  FullState = 6,
  Chat = 7,
  Leave = 8,
};

/// Resource limits for untrusted session payloads.
struct SessionLimits {
  std::uint32_t maxTurnInputBytes = 4096u;        //!< Max bytes for one turn's input payload.
  std::uint32_t maxFullStateBytes = 64u * 1024u;  //!< Max bytes for a full state sync snapshot.
  std::uint32_t maxChatBytes = 256u;              //!< Max UTF-8 bytes for one chat line.
  std::uint32_t maxReasonBytes = 128u;            //!< Max UTF-8 bytes for a leave reason.
  std::uint32_t maxQueuedEvents = 256u;           //!< Max buffered session events.
  std::uint32_t chatMinIntervalMs = 200u;         //!< Minimum interval between outgoing chat lines.
};

/// Decoded session protocol message (exposed for testing and fuzzing).
struct SessionMessage {
  SessionMessageType type = SessionMessageType::Hello;  //!< Message kind.
  PeerRole role = PeerRole::None;                       //!< Peer role when applicable.
  bool ready = false;                                   //!< Ready flag for Ready messages.
  std::uint32_t turnNumber = 0;                         //!< 1-based turn index.
  std::uint64_t seedOrHash = 0;                         //!< Match seed or state hash.
  std::string text;                                     //!< Room code, chat line, or reason.
  std::vector<std::uint8_t> data;                       //!< Turn input or full state bytes.

  /// Equality comparison for tests.
  bool operator==(const SessionMessage& other) const = default;
};

/// Configuration for joining a two-player \ref Session.
struct SessionConfig {
  std::string roomCode;                     //!< 4..8 uppercase alphanumeric room code.
  PeerRole role = PeerRole::Host;           //!< Local role (Host or Guest).
  std::uint64_t matchSeed = 1u;             //!< Seed published by Host when both peers are ready.
  PeerRole firstTurnRole = PeerRole::Host;  //!< Which role acts on turn 1.
  std::uint32_t peerTimeoutMs = 15000u;     //!< Peer inactivity timeout in ms (0 disables).
  std::uint32_t turnTimeoutMs = 30000u;     //!< Active turn inactivity timeout in ms (0 disables).
  FramedConnectionConfig connection;        //!< Underlying framed WebSocket configuration.
  SessionLimits limits;                     //!< Payload and queue limits.
};

/// Event emitted by \ref Session::nextEvent.
struct SessionEvent {
  /// Event discriminant.
  enum class Kind : std::uint8_t {
    Connected,
    PeerJoined,
    ReadyChanged,
    MatchStarted,
    TurnInputReceived,
    TurnHashesMatched,
    StateHashMismatch,
    FullStateReceived,
    ChatReceived,
    PeerLeft,
    PeerTimedOut,
    TurnTimedOut,
    Ended,
    Error,
  };

  Kind kind = Kind::Error;            //!< Event category.
  PeerRole role = PeerRole::None;     //!< Relevant role (sender, active, or authoritative).
  bool ready = false;                 //!< Ready state for ReadyChanged.
  std::uint32_t turnNumber = 0;       //!< Turn index for turn/hash/state events.
  std::uint64_t seedOrHash = 0;       //!< Match seed or local/authoritative state hash.
  std::uint64_t remoteStateHash = 0;  //!< Remote state hash for StateHashMismatch.
  std::string text;                   //!< Chat message or leave/end reason.
  std::vector<std::uint8_t> data;     //!< Turn input or full state bytes.
  NetError error;                     //!< Error details for Error events.
};

/// Returns true if @p code is a valid 4..8 character uppercase ASCII alphanumeric room code.
bool IsValidRoomCode(std::string_view code);

/// Generates a deterministic 6-character unambiguous room code from @p seed.
std::string GenerateRoomCode(std::uint64_t seed);

/// Returns the active turn owner for 1-based @p turnNumber given @p firstTurnRole.
PeerRole ActiveRoleForTurn(std::uint32_t turnNumber, PeerRole firstTurnRole = PeerRole::Host);

/// Serializes a \ref SessionMessage after checking @p limits.
Expected<std::vector<std::uint8_t>, NetError> EncodeSessionMessage(
    const SessionMessage& msg, const SessionLimits& limits = {});

/// Decodes and validates an untrusted binary \ref SessionMessage without over-allocating.
Expected<SessionMessage, NetError> DecodeSessionMessage(std::span<const std::uint8_t> bytes,
                                                        const SessionLimits& limits = {});

/// Two-player room session with ready state, alternating turns, hash reconciliation, and chat.
///
/// Runs over a \ref FramedConnection so it works identically over native sockets, browser
/// WebSockets, and simulated unreliable test transports.
class Session {
public:
  /// Constructs a session backed by @p factory (defaults to \ref CreateWebSocketClient).
  explicit Session(FramedConnection::TransportFactory factory = CreateWebSocketClient);

  /// Joins a room using @p config at monotonic timestamp @p nowMs.
  /// @param config Room code, role, timeouts, and transport configuration.
  /// @param nowMs Current monotonic timestamp in milliseconds.
  /// @return Success or a \ref NetError.
  Expected<void, NetError> join(const SessionConfig& config, std::uint64_t nowMs);

  /// Sets the local player's ready state in the lobby.
  /// @param ready Whether the local player is ready to start.
  /// @return Success or a \ref NetError.
  Expected<void, NetError> setReady(bool ready);

  /// Submits turn inputs for @p turnNumber (must match the current turn and local active role).
  /// @param turnNumber Current 1-based turn number.
  /// @param inputBytes Serialized turn input bytes.
  /// @return Success or a \ref NetError.
  Expected<void, NetError> submitTurnInput(std::uint32_t turnNumber,
                                           std::span<const std::uint8_t> inputBytes);

  /// Reports the local post-turn simulation hash for @p turnNumber.
  ///
  /// If this peer is the active turn's authoritative owner and provides @p authoritativeSnapshot,
  /// the snapshot is automatically sent if the peer reports a differing hash.
  /// @param turnNumber Completed 1-based turn number.
  /// @param stateHash Simulation state hash after the turn.
  /// @param authoritativeSnapshot Optional authoritative full-state bytes for desync recovery.
  /// @return Success or a \ref NetError.
  Expected<void, NetError> submitTurnStateHash(
      std::uint32_t turnNumber, std::uint64_t stateHash,
      std::span<const std::uint8_t> authoritativeSnapshot = {});

  /// Explicitly sends an authoritative full-state snapshot for @p turnNumber after a mismatch.
  /// @param turnNumber Mismatched 1-based turn number.
  /// @param stateHash Authoritative state hash matching @p stateBytes.
  /// @param stateBytes Full state snapshot bytes.
  /// @return Success or a \ref NetError.
  Expected<void, NetError> sendFullState(std::uint32_t turnNumber, std::uint64_t stateHash,
                                         std::span<const std::uint8_t> stateBytes);

  /// Sends a validated UTF-8 chat line to the peer.
  /// @param text Chat text (bounded by \ref SessionLimits::maxChatBytes, no control chars).
  /// @return Success or a \ref NetError.
  Expected<void, NetError> sendChat(std::string_view text);

  /// Sends a clean leave message and ends the session.
  /// @param reason Optional short UTF-8 leave reason.
  void leave(std::string_view reason = {});

  /// Pumps the underlying connection, message handlers, and peer/turn timeouts.
  /// @param nowMs Current monotonic timestamp in milliseconds.
  void tick(std::uint64_t nowMs);

  /// Pops the oldest queued \ref SessionEvent, or `std::nullopt` if empty.
  std::optional<SessionEvent> nextEvent();

  /// Returns the current session lifecycle state.
  [[nodiscard]] SessionState state() const { return state_; }

  /// Returns the local player's role.
  [[nodiscard]] PeerRole role() const { return config_.role; }

  /// Returns the validated room code.
  [[nodiscard]] std::string roomCode() const { return config_.roomCode; }

  /// Returns true once the opposite peer has completed the Hello handshake.
  [[nodiscard]] bool peerJoined() const { return peerJoined_; }

  /// Returns whether the local player is marked ready.
  [[nodiscard]] bool localReady() const { return localReady_; }

  /// Returns whether the remote peer is marked ready.
  [[nodiscard]] bool peerReady() const { return peerReady_; }

  /// Returns the current 1-based turn number (0 before match start).
  [[nodiscard]] std::uint32_t currentTurn() const { return currentTurn_; }

  /// Returns the active role for \ref currentTurn.
  [[nodiscard]] PeerRole activeTurnRole() const {
    return currentTurn_ == 0 ? PeerRole::None : ActiveRoleForTurn(currentTurn_, firstTurnRole_);
  }

  /// Returns true when waiting for an authoritative \ref FullState sync after a hash mismatch.
  [[nodiscard]] bool awaitingFullState() const { return awaitingFullState_; }

private:
  Expected<void, NetError> sendMessage(const SessionMessage& msg);
  void handleMessage(SessionMessage&& msg, std::uint64_t nowMs);
  void handleHello(const SessionMessage& msg, std::uint64_t nowMs);
  void handleReady(const SessionMessage& msg, std::uint64_t nowMs);
  void handleMatchStart(const SessionMessage& msg, std::uint64_t nowMs);
  void handleTurnInput(SessionMessage&& msg, std::uint64_t nowMs);
  void handleTurnHash(const SessionMessage& msg, std::uint64_t nowMs);
  void handleFullState(SessionMessage&& msg, std::uint64_t nowMs);
  void handleChat(SessionMessage&& msg);
  void handleLeave(SessionMessage&& msg);
  void maybeStartMatch(std::uint64_t nowMs);
  void reconcileTurnHashes(std::uint64_t nowMs);
  void advanceTurn(std::uint64_t nowMs);
  void emitEvent(SessionEvent event);

  FramedConnection connection_;
  SessionConfig config_;
  SessionState state_ = SessionState::Disconnected;
  bool peerJoined_ = false;
  bool localReady_ = false;
  bool peerReady_ = false;
  bool helloSent_ = false;
  std::uint32_t currentTurn_ = 0;
  PeerRole firstTurnRole_ = PeerRole::Host;
  std::optional<std::uint64_t> localTurnHash_;
  std::optional<std::uint64_t> remoteTurnHash_;
  std::vector<std::uint8_t> cachedAuthoritativeSnapshot_;
  bool awaitingFullState_ = false;
  bool turnTimeoutEmitted_ = false;
  std::uint64_t lastTickMs_ = 0;
  std::uint64_t lastPeerActivityMs_ = 0;
  std::uint64_t turnStartedMs_ = 0;
  std::optional<std::uint64_t> lastChatSentMs_;
  std::deque<SessionEvent> events_;
};

}  // namespace donner::engine
