#include "donner/engine/net/Session.h"

#include <algorithm>
#include <array>

#include "donner/engine/net/Frame.h"

namespace donner::engine {

namespace {

constexpr std::uint8_t kSessionProtocolVersion = 1u;
constexpr std::size_t kMinRoomCodeLength = 4u;
constexpr std::size_t kMaxRoomCodeLength = 8u;
constexpr std::string_view kRoomCodeAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

bool IsValidPeerRole(std::uint8_t raw) {
  return raw == static_cast<std::uint8_t>(PeerRole::Host) ||
         raw == static_cast<std::uint8_t>(PeerRole::Guest);
}

PeerRole OppositeRole(PeerRole role) {
  if (role == PeerRole::Host) {
    return PeerRole::Guest;
  }
  if (role == PeerRole::Guest) {
    return PeerRole::Host;
  }
  return PeerRole::None;
}

bool ContainsAsciiControl(std::string_view text) {
  for (const char ch : text) {
    const auto u = static_cast<unsigned char>(ch);
    if (u < 0x20u || u == 0x7Fu) {
      return true;
    }
  }
  return false;
}

bool ValidateSafeText(std::string_view text, std::uint32_t maxBytes) {
  if (text.size() > maxBytes) {
    return false;
  }
  const auto* ptr = reinterpret_cast<const std::uint8_t*>(text.data());
  if (!IsValidUtf8(std::span<const std::uint8_t>(ptr, text.size()))) {
    return false;
  }
  return !ContainsAsciiControl(text);
}

void WriteBe16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void WriteBe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 24u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void WriteBe64(std::vector<std::uint8_t>& out, std::uint64_t value) {
  WriteBe32(out, static_cast<std::uint32_t>((value >> 32u) & 0xFFFFFFFFu));
  WriteBe32(out, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
}

std::uint16_t ReadBe16(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8u) |
                                    static_cast<std::uint16_t>(bytes[offset + 1]));
}

std::uint32_t ReadBe32(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return (static_cast<std::uint32_t>(bytes[offset]) << 24u) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 16u) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 8u) |
         static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::uint64_t ReadBe64(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return (static_cast<std::uint64_t>(ReadBe32(bytes, offset)) << 32u) |
         static_cast<std::uint64_t>(ReadBe32(bytes, offset + 4));
}

std::string AppendRoomQueryIfMissing(std::string_view url, std::string_view roomCode) {
  if (url.find("room=") != std::string_view::npos) {
    return std::string(url);
  }
  const char sep = (url.find('?') == std::string_view::npos) ? '?' : '&';
  std::string out(url);
  out.push_back(sep);
  out += "room=";
  out.append(roomCode);
  return out;
}

Expected<SessionMessage, NetError> DecodeHello(std::span<const std::uint8_t> body) {
  if (body.size() < 2u || !IsValidPeerRole(body[0])) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Malformed Hello message"));
  }
  const std::size_t codeLen = body[1];
  if (codeLen < kMinRoomCodeLength || codeLen > kMaxRoomCodeLength || body.size() != 2u + codeLen) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Invalid Hello room code length"));
  }
  std::string code(reinterpret_cast<const char*>(body.data() + 2u), codeLen);
  if (!IsValidRoomCode(code)) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Invalid room code in Hello"));
  }
  SessionMessage msg;
  msg.type = SessionMessageType::Hello;
  msg.role = static_cast<PeerRole>(body[0]);
  msg.text = std::move(code);
  return msg;
}

Expected<SessionMessage, NetError> DecodeTurnInput(std::span<const std::uint8_t> body,
                                                   const SessionLimits& limits) {
  if (body.size() < 9u || !IsValidPeerRole(body[4])) {
    return Unexpected(MakeNetError(NetErrorCode::PayloadTruncated, "Truncated TurnInput message"));
  }
  const std::uint32_t turnNumber = ReadBe32(body, 0);
  const std::uint32_t dataLen = ReadBe32(body, 5);
  // INVARIANT: Validate TurnInput byte count before allocating payload storage.
  if (turnNumber == 0 || dataLen > limits.maxTurnInputBytes) {
    return Unexpected(MakeNetError(NetErrorCode::MessageTooLarge, "TurnInput exceeds size limit"));
  }
  if (body.size() - 9u != dataLen) {
    return Unexpected(MakeNetError(NetErrorCode::PayloadTruncated, "TurnInput length mismatch"));
  }
  SessionMessage msg;
  msg.type = SessionMessageType::TurnInput;
  msg.turnNumber = turnNumber;
  msg.role = static_cast<PeerRole>(body[4]);
  msg.data.assign(body.begin() + 9, body.end());
  return msg;
}

Expected<SessionMessage, NetError> DecodeFullState(std::span<const std::uint8_t> body,
                                                   const SessionLimits& limits) {
  if (body.size() < 16u) {
    return Unexpected(MakeNetError(NetErrorCode::PayloadTruncated, "Truncated FullState message"));
  }
  const std::uint32_t turnNumber = ReadBe32(body, 0);
  const std::uint64_t hash = ReadBe64(body, 4);
  const std::uint32_t stateLen = ReadBe32(body, 12);
  // INVARIANT: Validate FullState byte count before allocating snapshot storage.
  if (turnNumber == 0 || stateLen > limits.maxFullStateBytes) {
    return Unexpected(MakeNetError(NetErrorCode::MessageTooLarge, "FullState exceeds size limit"));
  }
  if (body.size() - 16u != stateLen) {
    return Unexpected(MakeNetError(NetErrorCode::PayloadTruncated, "FullState length mismatch"));
  }
  SessionMessage msg;
  msg.type = SessionMessageType::FullState;
  msg.turnNumber = turnNumber;
  msg.seedOrHash = hash;
  msg.data.assign(body.begin() + 16, body.end());
  return msg;
}

Expected<SessionMessage, NetError> DecodeTextMessage(SessionMessageType type,
                                                     std::span<const std::uint8_t> body,
                                                     std::uint32_t maxBytes) {
  if (body.size() < 2u) {
    return Unexpected(MakeNetError(NetErrorCode::PayloadTruncated, "Truncated text message"));
  }
  const std::uint16_t textLen = ReadBe16(body, 0);
  if (textLen > maxBytes) {
    return Unexpected(MakeNetError(NetErrorCode::MessageTooLarge, "Text message exceeds limit"));
  }
  if (body.size() - 2u != textLen) {
    return Unexpected(MakeNetError(NetErrorCode::PayloadTruncated, "Text message length mismatch"));
  }
  const std::string_view textView(reinterpret_cast<const char*>(body.data() + 2u), textLen);
  if (!ValidateSafeText(textView, maxBytes)) {
    return Unexpected(
        MakeNetError(NetErrorCode::InvalidUtf8, "Text message contains invalid UTF-8 or control"));
  }
  SessionMessage msg;
  msg.type = type;
  msg.text = std::string(textView);
  return msg;
}

}  // namespace

std::ostream& operator<<(std::ostream& os, PeerRole role) {
  switch (role) {
    case PeerRole::None: return os << "None";
    case PeerRole::Host: return os << "Host";
    case PeerRole::Guest: return os << "Guest";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, SessionState state) {
  switch (state) {
    case SessionState::Disconnected: return os << "Disconnected";
    case SessionState::Connecting: return os << "Connecting";
    case SessionState::Lobby: return os << "Lobby";
    case SessionState::Playing: return os << "Playing";
    case SessionState::Ended: return os << "Ended";
  }
  return os << "Unknown";
}

bool IsValidRoomCode(std::string_view code) {
  if (code.size() < kMinRoomCodeLength || code.size() > kMaxRoomCodeLength) {
    return false;
  }
  for (const char ch : code) {
    const bool isUpper = (ch >= 'A' && ch <= 'Z');
    const bool isDigit = (ch >= '0' && ch <= '9');
    if (!isUpper && !isDigit) {
      return false;
    }
  }
  return true;
}

std::string GenerateRoomCode(std::uint64_t seed) {
  std::uint64_t state = seed ^ UINT64_C(0x9E3779B97F4A7C15);
  std::string code;
  code.reserve(6u);
  for (std::size_t i = 0; i < 6u; ++i) {
    state += UINT64_C(0x9E3779B97F4A7C15);
    std::uint64_t z = state;
    z = (z ^ (z >> 30u)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27u)) * UINT64_C(0x94D049BB133111EB);
    z = z ^ (z >> 31u);
    code.push_back(kRoomCodeAlphabet[z % kRoomCodeAlphabet.size()]);
  }
  return code;
}

PeerRole ActiveRoleForTurn(std::uint32_t turnNumber, PeerRole firstTurnRole) {
  if (turnNumber == 0 || firstTurnRole == PeerRole::None) {
    return PeerRole::None;
  }
  return ((turnNumber % 2u) == 1u) ? firstTurnRole : OppositeRole(firstTurnRole);
}

Expected<std::vector<std::uint8_t>, NetError> EncodeSessionMessage(const SessionMessage& msg,
                                                                   const SessionLimits& limits) {
  std::vector<std::uint8_t> out;
  out.push_back(kSessionProtocolVersion);
  out.push_back(static_cast<std::uint8_t>(msg.type));

  switch (msg.type) {
    case SessionMessageType::Hello: {
      if (msg.role == PeerRole::None || !IsValidRoomCode(msg.text)) {
        return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Invalid Hello fields"));
      }
      out.push_back(static_cast<std::uint8_t>(msg.role));
      out.push_back(static_cast<std::uint8_t>(msg.text.size()));
      out.insert(out.end(), msg.text.begin(), msg.text.end());
      return out;
    }
    case SessionMessageType::Ready: {
      out.push_back(msg.ready ? 1u : 0u);
      return out;
    }
    case SessionMessageType::MatchStart: {
      if (msg.role == PeerRole::None) {
        return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Invalid MatchStart role"));
      }
      WriteBe64(out, msg.seedOrHash);
      out.push_back(static_cast<std::uint8_t>(msg.role));
      return out;
    }
    case SessionMessageType::TurnInput: {
      if (msg.turnNumber == 0 || msg.role == PeerRole::None) {
        return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Invalid TurnInput header"));
      }
      if (msg.data.size() > limits.maxTurnInputBytes) {
        return Unexpected(
            MakeNetError(NetErrorCode::MessageTooLarge, "TurnInput exceeds maxTurnInputBytes"));
      }
      WriteBe32(out, msg.turnNumber);
      out.push_back(static_cast<std::uint8_t>(msg.role));
      WriteBe32(out, static_cast<std::uint32_t>(msg.data.size()));
      out.insert(out.end(), msg.data.begin(), msg.data.end());
      return out;
    }
    case SessionMessageType::TurnHash: {
      if (msg.turnNumber == 0) {
        return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "TurnHash turn must be >=1"));
      }
      WriteBe32(out, msg.turnNumber);
      WriteBe64(out, msg.seedOrHash);
      return out;
    }
    case SessionMessageType::FullState: {
      if (msg.turnNumber == 0) {
        return Unexpected(
            MakeNetError(NetErrorCode::InvalidArgument, "FullState turn must be >= 1"));
      }
      if (msg.data.size() > limits.maxFullStateBytes) {
        return Unexpected(
            MakeNetError(NetErrorCode::MessageTooLarge, "FullState exceeds maxFullStateBytes"));
      }
      WriteBe32(out, msg.turnNumber);
      WriteBe64(out, msg.seedOrHash);
      WriteBe32(out, static_cast<std::uint32_t>(msg.data.size()));
      out.insert(out.end(), msg.data.begin(), msg.data.end());
      return out;
    }
    case SessionMessageType::Chat: {
      if (!ValidateSafeText(msg.text, limits.maxChatBytes)) {
        return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Invalid chat message"));
      }
      WriteBe16(out, static_cast<std::uint16_t>(msg.text.size()));
      out.insert(out.end(), msg.text.begin(), msg.text.end());
      return out;
    }
    case SessionMessageType::Leave: {
      if (!ValidateSafeText(msg.text, limits.maxReasonBytes)) {
        return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Invalid leave reason"));
      }
      WriteBe16(out, static_cast<std::uint16_t>(msg.text.size()));
      out.insert(out.end(), msg.text.begin(), msg.text.end());
      return out;
    }
  }
  return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Unknown session message type"));
}

Expected<SessionMessage, NetError> DecodeSessionMessage(std::span<const std::uint8_t> bytes,
                                                        const SessionLimits& limits) {
  if (bytes.size() < 2u) {
    return Unexpected(MakeNetError(NetErrorCode::PayloadTruncated, "Session message truncated"));
  }
  if (bytes[0] != kSessionProtocolVersion) {
    return Unexpected(
        MakeNetError(NetErrorCode::UnsupportedVersion, "Unsupported session protocol version"));
  }

  const auto body = bytes.subspan(2);
  switch (static_cast<SessionMessageType>(bytes[1])) {
    case SessionMessageType::Hello: return DecodeHello(body);
    case SessionMessageType::Ready: {
      if (body.size() != 1u || (body[0] != 0u && body[0] != 1u)) {
        return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Malformed Ready message"));
      }
      SessionMessage msg;
      msg.type = SessionMessageType::Ready;
      msg.ready = (body[0] == 1u);
      return msg;
    }
    case SessionMessageType::MatchStart: {
      if (body.size() != 9u || !IsValidPeerRole(body[8])) {
        return Unexpected(
            MakeNetError(NetErrorCode::ProtocolError, "Malformed MatchStart message"));
      }
      SessionMessage msg;
      msg.type = SessionMessageType::MatchStart;
      msg.seedOrHash = ReadBe64(body, 0);
      msg.role = static_cast<PeerRole>(body[8]);
      return msg;
    }
    case SessionMessageType::TurnInput: return DecodeTurnInput(body, limits);
    case SessionMessageType::TurnHash: {
      if (body.size() != 12u) {
        return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Malformed TurnHash message"));
      }
      const std::uint32_t turnNumber = ReadBe32(body, 0);
      if (turnNumber == 0) {
        return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "TurnHash turn must be >= 1"));
      }
      SessionMessage msg;
      msg.type = SessionMessageType::TurnHash;
      msg.turnNumber = turnNumber;
      msg.seedOrHash = ReadBe64(body, 4);
      return msg;
    }
    case SessionMessageType::FullState: return DecodeFullState(body, limits);
    case SessionMessageType::Chat:
      return DecodeTextMessage(SessionMessageType::Chat, body, limits.maxChatBytes);
    case SessionMessageType::Leave:
      return DecodeTextMessage(SessionMessageType::Leave, body, limits.maxReasonBytes);
  }
  return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Unknown session message type"));
}

Session::Session(FramedConnection::TransportFactory factory) : connection_(std::move(factory)) {}

Expected<void, NetError> Session::join(const SessionConfig& config, std::uint64_t nowMs) {
  if (!IsValidRoomCode(config.roomCode)) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Invalid room code"));
  }
  if (config.role != PeerRole::Host && config.role != PeerRole::Guest) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Role must be Host or Guest"));
  }

  config_ = config;
  config_.connection.ws.url = AppendRoomQueryIfMissing(config_.connection.ws.url, config_.roomCode);
  const std::uint32_t minFramePayload = config_.limits.maxFullStateBytes + 32u;
  if (config_.connection.limits.maxPayloadBytes < minFramePayload) {
    config_.connection.limits.maxPayloadBytes =
        std::min(minFramePayload, kHardMaxFramePayloadBytes);
  }

  state_ = SessionState::Connecting;
  peerJoined_ = false;
  localReady_ = false;
  peerReady_ = false;
  helloSent_ = false;
  currentTurn_ = 0;
  firstTurnRole_ = config_.firstTurnRole;
  localTurnHash_.reset();
  remoteTurnHash_.reset();
  cachedAuthoritativeSnapshot_.clear();
  awaitingFullState_ = false;
  turnTimeoutEmitted_ = false;
  lastTickMs_ = nowMs;
  lastPeerActivityMs_ = nowMs;
  turnStartedMs_ = nowMs;
  lastChatSentMs_.reset();
  events_.clear();

  auto res = connection_.connect(config_.connection, nowMs);
  if (!res.has_value()) {
    state_ = SessionState::Ended;
    return Unexpected(res.error());
  }
  return {};
}

Expected<void, NetError> Session::sendMessage(const SessionMessage& msg) {
  auto encoded = EncodeSessionMessage(msg, config_.limits);
  if (!encoded.has_value()) {
    return Unexpected(encoded.error());
  }
  auto seq = connection_.sendData(*encoded);
  if (!seq.has_value()) {
    return Unexpected(seq.error());
  }
  return {};
}

void Session::emitEvent(SessionEvent event) {
  if (events_.size() < config_.limits.maxQueuedEvents) {
    events_.push_back(std::move(event));
  }
}

Expected<void, NetError> Session::setReady(bool ready) {
  if (state_ != SessionState::Lobby) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Ready state requires Lobby"));
  }
  localReady_ = ready;
  SessionMessage msg;
  msg.type = SessionMessageType::Ready;
  msg.ready = ready;
  if (auto res = sendMessage(msg); !res.has_value()) {
    return Unexpected(res.error());
  }
  emitEvent(SessionEvent{SessionEvent::Kind::ReadyChanged, config_.role, ready});
  maybeStartMatch(lastTickMs_);
  return {};
}

Expected<void, NetError> Session::submitTurnInput(std::uint32_t turnNumber,
                                                  std::span<const std::uint8_t> inputBytes) {
  if (state_ != SessionState::Playing) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Session is not in Playing state"));
  }
  if (turnNumber != currentTurn_) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Turn number mismatch"));
  }
  if (activeTurnRole() != config_.role) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Not local player's turn"));
  }
  if (inputBytes.size() > config_.limits.maxTurnInputBytes) {
    return Unexpected(
        MakeNetError(NetErrorCode::MessageTooLarge, "Turn input exceeds maxTurnInputBytes"));
  }

  SessionMessage msg;
  msg.type = SessionMessageType::TurnInput;
  msg.turnNumber = turnNumber;
  msg.role = config_.role;
  msg.data.assign(inputBytes.begin(), inputBytes.end());
  return sendMessage(msg);
}

Expected<void, NetError> Session::submitTurnStateHash(
    std::uint32_t turnNumber, std::uint64_t stateHash,
    std::span<const std::uint8_t> authoritativeSnapshot) {
  if (state_ != SessionState::Playing) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Session is not in Playing state"));
  }
  if (turnNumber != currentTurn_) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Turn hash turn mismatch"));
  }
  if (authoritativeSnapshot.size() > config_.limits.maxFullStateBytes) {
    return Unexpected(
        MakeNetError(NetErrorCode::MessageTooLarge, "Authoritative snapshot exceeds size limit"));
  }

  localTurnHash_ = stateHash;
  if (activeTurnRole() == config_.role && !authoritativeSnapshot.empty()) {
    cachedAuthoritativeSnapshot_.assign(authoritativeSnapshot.begin(), authoritativeSnapshot.end());
  } else {
    cachedAuthoritativeSnapshot_.clear();
  }

  SessionMessage msg;
  msg.type = SessionMessageType::TurnHash;
  msg.turnNumber = turnNumber;
  msg.seedOrHash = stateHash;
  if (auto res = sendMessage(msg); !res.has_value()) {
    return Unexpected(res.error());
  }

  reconcileTurnHashes(lastTickMs_);
  return {};
}

Expected<void, NetError> Session::sendFullState(std::uint32_t turnNumber, std::uint64_t stateHash,
                                                std::span<const std::uint8_t> stateBytes) {
  if (state_ != SessionState::Playing) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Session is not in Playing state"));
  }
  if (turnNumber != currentTurn_ || activeTurnRole() != config_.role) {
    return Unexpected(
        MakeNetError(NetErrorCode::ProtocolError, "Only active turn owner may send FullState"));
  }
  if (stateBytes.size() > config_.limits.maxFullStateBytes) {
    return Unexpected(
        MakeNetError(NetErrorCode::MessageTooLarge, "Full state exceeds maxFullStateBytes"));
  }

  SessionMessage msg;
  msg.type = SessionMessageType::FullState;
  msg.turnNumber = turnNumber;
  msg.seedOrHash = stateHash;
  msg.data.assign(stateBytes.begin(), stateBytes.end());
  if (auto res = sendMessage(msg); !res.has_value()) {
    return Unexpected(res.error());
  }

  advanceTurn(lastTickMs_);
  return {};
}

Expected<void, NetError> Session::sendChat(std::string_view text) {
  if (state_ != SessionState::Lobby && state_ != SessionState::Playing) {
    return Unexpected(MakeNetError(NetErrorCode::Disconnected, "Cannot chat outside active room"));
  }
  if (text.empty() || !ValidateSafeText(text, config_.limits.maxChatBytes)) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Invalid or oversized chat"));
  }
  if (lastChatSentMs_.has_value() && lastTickMs_ >= *lastChatSentMs_ &&
      (lastTickMs_ - *lastChatSentMs_) < config_.limits.chatMinIntervalMs) {
    return Unexpected(MakeNetError(NetErrorCode::RateLimited, "Chat message rate limited"));
  }

  SessionMessage msg;
  msg.type = SessionMessageType::Chat;
  msg.text = std::string(text);
  auto res = sendMessage(msg);
  if (res.has_value()) {
    lastChatSentMs_ = lastTickMs_;
  }
  return res;
}

void Session::leave(std::string_view reason) {
  if (state_ == SessionState::Ended || state_ == SessionState::Disconnected) {
    return;
  }
  std::string safeReason(reason);
  if (!ValidateSafeText(safeReason, config_.limits.maxReasonBytes)) {
    safeReason.clear();
  }
  SessionMessage msg;
  msg.type = SessionMessageType::Leave;
  msg.text = safeReason;
  (void)sendMessage(msg);
  connection_.close(1000u, safeReason);
  state_ = SessionState::Ended;
  SessionEvent ended;
  ended.kind = SessionEvent::Kind::Ended;
  ended.text = std::move(safeReason);
  emitEvent(std::move(ended));
}

void Session::maybeStartMatch(std::uint64_t nowMs) {
  if (state_ != SessionState::Lobby || config_.role != PeerRole::Host || !peerJoined_ ||
      !localReady_ || !peerReady_) {
    return;
  }
  SessionMessage msg;
  msg.type = SessionMessageType::MatchStart;
  msg.seedOrHash = config_.matchSeed;
  msg.role = config_.firstTurnRole;
  if (!sendMessage(msg).has_value()) {
    return;
  }
  firstTurnRole_ = config_.firstTurnRole;
  state_ = SessionState::Playing;
  currentTurn_ = 1u;
  localTurnHash_.reset();
  remoteTurnHash_.reset();
  cachedAuthoritativeSnapshot_.clear();
  awaitingFullState_ = false;
  turnTimeoutEmitted_ = false;
  turnStartedMs_ = nowMs;

  SessionEvent started;
  started.kind = SessionEvent::Kind::MatchStarted;
  started.role = firstTurnRole_;
  started.turnNumber = currentTurn_;
  started.seedOrHash = config_.matchSeed;
  emitEvent(std::move(started));
}

void Session::advanceTurn(std::uint64_t nowMs) {
  ++currentTurn_;
  localTurnHash_.reset();
  remoteTurnHash_.reset();
  cachedAuthoritativeSnapshot_.clear();
  awaitingFullState_ = false;
  turnTimeoutEmitted_ = false;
  turnStartedMs_ = nowMs;
}

void Session::reconcileTurnHashes(std::uint64_t nowMs) {
  if (!localTurnHash_.has_value() || !remoteTurnHash_.has_value()) {
    return;
  }
  const std::uint64_t localHash = *localTurnHash_;
  const std::uint64_t remoteHash = *remoteTurnHash_;
  const std::uint32_t turn = currentTurn_;
  if (localHash == remoteHash) {
    SessionEvent matched;
    matched.kind = SessionEvent::Kind::TurnHashesMatched;
    matched.turnNumber = turn;
    matched.seedOrHash = localHash;
    emitEvent(std::move(matched));
    advanceTurn(nowMs);
    return;
  }

  const PeerRole authoritative = activeTurnRole();
  SessionEvent mismatch;
  mismatch.kind = SessionEvent::Kind::StateHashMismatch;
  mismatch.role = authoritative;
  mismatch.turnNumber = turn;
  mismatch.seedOrHash = localHash;
  mismatch.remoteStateHash = remoteHash;
  emitEvent(std::move(mismatch));

  if (config_.role == authoritative) {
    if (!cachedAuthoritativeSnapshot_.empty()) {
      (void)sendFullState(turn, localHash, cachedAuthoritativeSnapshot_);
    }
  } else {
    awaitingFullState_ = true;
  }
}

void Session::handleHello(const SessionMessage& msg, std::uint64_t nowMs) {
  if (msg.text != config_.roomCode || msg.role != OppositeRole(config_.role)) {
    emitEvent(SessionEvent{
        SessionEvent::Kind::Error,
        msg.role,
        false,
        0,
        0,
        0,
        {},
        {},
        MakeNetError(NetErrorCode::ProtocolError, "Peer Hello role or room code mismatch"),
    });
    return;
  }
  if (!peerJoined_) {
    peerJoined_ = true;
    lastPeerActivityMs_ = nowMs;
    SessionEvent joined;
    joined.kind = SessionEvent::Kind::PeerJoined;
    joined.role = msg.role;
    joined.text = msg.text;
    emitEvent(std::move(joined));
    maybeStartMatch(nowMs);
  }
}

void Session::handleReady(const SessionMessage& msg, std::uint64_t nowMs) {
  if (state_ != SessionState::Lobby) {
    return;
  }
  peerReady_ = msg.ready;
  emitEvent(SessionEvent{SessionEvent::Kind::ReadyChanged, OppositeRole(config_.role), msg.ready});
  maybeStartMatch(nowMs);
}

void Session::handleMatchStart(const SessionMessage& msg, std::uint64_t nowMs) {
  if (state_ != SessionState::Lobby || config_.role != PeerRole::Guest) {
    return;
  }
  firstTurnRole_ = msg.role;
  state_ = SessionState::Playing;
  currentTurn_ = 1u;
  localTurnHash_.reset();
  remoteTurnHash_.reset();
  cachedAuthoritativeSnapshot_.clear();
  awaitingFullState_ = false;
  turnTimeoutEmitted_ = false;
  turnStartedMs_ = nowMs;

  SessionEvent started;
  started.kind = SessionEvent::Kind::MatchStarted;
  started.role = firstTurnRole_;
  started.turnNumber = currentTurn_;
  started.seedOrHash = msg.seedOrHash;
  emitEvent(std::move(started));
}

void Session::handleTurnInput(SessionMessage&& msg, std::uint64_t nowMs) {
  if (state_ != SessionState::Playing || msg.turnNumber != currentTurn_ ||
      msg.role != activeTurnRole() || msg.role == config_.role) {
    emitEvent(SessionEvent{
        SessionEvent::Kind::Error,
        msg.role,
        false,
        msg.turnNumber,
        0,
        0,
        {},
        {},
        MakeNetError(NetErrorCode::ProtocolError, "Unexpected TurnInput turn or actor"),
    });
    return;
  }
  turnStartedMs_ = nowMs;
  SessionEvent received;
  received.kind = SessionEvent::Kind::TurnInputReceived;
  received.role = msg.role;
  received.turnNumber = msg.turnNumber;
  received.data = std::move(msg.data);
  emitEvent(std::move(received));
}

void Session::handleTurnHash(const SessionMessage& msg, std::uint64_t nowMs) {
  if (state_ != SessionState::Playing || msg.turnNumber != currentTurn_) {
    return;
  }
  remoteTurnHash_ = msg.seedOrHash;
  reconcileTurnHashes(nowMs);
}

void Session::handleFullState(SessionMessage&& msg, std::uint64_t nowMs) {
  if (state_ != SessionState::Playing || msg.turnNumber != currentTurn_ ||
      activeTurnRole() == config_.role) {
    emitEvent(SessionEvent{
        SessionEvent::Kind::Error,
        OppositeRole(config_.role),
        false,
        msg.turnNumber,
        0,
        0,
        {},
        {},
        MakeNetError(NetErrorCode::ProtocolError, "Unexpected FullState message"),
    });
    return;
  }
  SessionEvent synced;
  synced.kind = SessionEvent::Kind::FullStateReceived;
  synced.role = activeTurnRole();
  synced.turnNumber = msg.turnNumber;
  synced.seedOrHash = msg.seedOrHash;
  synced.data = std::move(msg.data);
  emitEvent(std::move(synced));
  advanceTurn(nowMs);
}

void Session::handleChat(SessionMessage&& msg) {
  if (state_ != SessionState::Lobby && state_ != SessionState::Playing) {
    return;
  }
  SessionEvent chat;
  chat.kind = SessionEvent::Kind::ChatReceived;
  chat.role = OppositeRole(config_.role);
  chat.text = std::move(msg.text);
  emitEvent(std::move(chat));
}

void Session::handleLeave(SessionMessage&& msg) {
  if (state_ == SessionState::Ended) {
    return;
  }
  SessionEvent left;
  left.kind = SessionEvent::Kind::PeerLeft;
  left.role = OppositeRole(config_.role);
  left.text = msg.text;
  emitEvent(std::move(left));

  connection_.close(1000u, "peer left");
  state_ = SessionState::Ended;

  SessionEvent ended;
  ended.kind = SessionEvent::Kind::Ended;
  ended.text = std::move(msg.text);
  emitEvent(std::move(ended));
}

void Session::handleMessage(SessionMessage&& msg, std::uint64_t nowMs) {
  lastPeerActivityMs_ = nowMs;
  switch (msg.type) {
    case SessionMessageType::Hello: handleHello(msg, nowMs); return;
    case SessionMessageType::Ready: handleReady(msg, nowMs); return;
    case SessionMessageType::MatchStart: handleMatchStart(msg, nowMs); return;
    case SessionMessageType::TurnInput: handleTurnInput(std::move(msg), nowMs); return;
    case SessionMessageType::TurnHash: handleTurnHash(msg, nowMs); return;
    case SessionMessageType::FullState: handleFullState(std::move(msg), nowMs); return;
    case SessionMessageType::Chat: handleChat(std::move(msg)); return;
    case SessionMessageType::Leave: handleLeave(std::move(msg)); return;
  }
}

void Session::tick(std::uint64_t nowMs) {
  lastTickMs_ = nowMs;
  if (state_ == SessionState::Disconnected || state_ == SessionState::Ended) {
    return;
  }

  connection_.tick(nowMs);
  while (auto ev = connection_.nextEvent()) {
    switch (ev->kind) {
      case FramedConnectionEvent::Kind::Opened: {
        state_ = SessionState::Lobby;
        lastPeerActivityMs_ = nowMs;
        emitEvent(SessionEvent{SessionEvent::Kind::Connected, config_.role});
        if (!helloSent_) {
          helloSent_ = true;
          SessionMessage hello;
          hello.type = SessionMessageType::Hello;
          hello.role = config_.role;
          hello.text = config_.roomCode;
          (void)sendMessage(hello);
        }
        break;
      }
      case FramedConnectionEvent::Kind::Resumed: {
        lastPeerActivityMs_ = nowMs;
        break;
      }
      case FramedConnectionEvent::Kind::Data: {
        auto decoded = DecodeSessionMessage(ev->payload, config_.limits);
        if (!decoded.has_value()) {
          emitEvent(SessionEvent{
              SessionEvent::Kind::Error, PeerRole::None, false, 0, 0, 0, {}, {}, decoded.error()});
        } else {
          handleMessage(std::move(*decoded), nowMs);
        }
        break;
      }
      case FramedConnectionEvent::Kind::Closed: {
        if (state_ != SessionState::Ended) {
          state_ = SessionState::Ended;
          SessionEvent ended;
          ended.kind = SessionEvent::Kind::Ended;
          ended.text = std::move(ev->reason);
          emitEvent(std::move(ended));
        }
        break;
      }
      case FramedConnectionEvent::Kind::Error: {
        emitEvent(SessionEvent{
            SessionEvent::Kind::Error, PeerRole::None, false, 0, 0, 0, {}, {}, ev->error});
        if (connection_.state() == FramedConnectionState::Failed && state_ != SessionState::Ended) {
          state_ = SessionState::Ended;
          SessionEvent ended;
          ended.kind = SessionEvent::Kind::Ended;
          ended.text = ev->error.message;
          emitEvent(std::move(ended));
        }
        break;
      }
    }
  }

  if (state_ == SessionState::Ended) {
    return;
  }

  if (peerJoined_ && config_.peerTimeoutMs > 0 && nowMs >= lastPeerActivityMs_ &&
      (nowMs - lastPeerActivityMs_) >= config_.peerTimeoutMs) {
    connection_.close(1001u, "peer timeout");
    state_ = SessionState::Ended;
    emitEvent(SessionEvent{SessionEvent::Kind::PeerTimedOut, OppositeRole(config_.role)});
    SessionEvent ended;
    ended.kind = SessionEvent::Kind::Ended;
    ended.text = "peer timeout";
    emitEvent(std::move(ended));
    return;
  }

  if (state_ == SessionState::Playing && !turnTimeoutEmitted_ && config_.turnTimeoutMs > 0 &&
      nowMs >= turnStartedMs_ && (nowMs - turnStartedMs_) >= config_.turnTimeoutMs) {
    turnTimeoutEmitted_ = true;
    SessionEvent timeout;
    timeout.kind = SessionEvent::Kind::TurnTimedOut;
    timeout.role = activeTurnRole();
    timeout.turnNumber = currentTurn_;
    emitEvent(std::move(timeout));
  }
}

std::optional<SessionEvent> Session::nextEvent() {
  if (events_.empty()) {
    return std::nullopt;
  }
  SessionEvent ev = std::move(events_.front());
  events_.pop_front();
  return ev;
}

}  // namespace donner::engine
