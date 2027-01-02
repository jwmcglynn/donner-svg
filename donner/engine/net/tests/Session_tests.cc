#include "donner/engine/net/Session.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "donner/engine/net/tests/FakeWebSocketTransport.h"

namespace donner::engine {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;

std::vector<SessionEvent> DrainEvents(Session& session) {
  std::vector<SessionEvent> out;
  while (auto ev = session.nextEvent()) {
    out.push_back(std::move(*ev));
  }
  return out;
}

bool HasEventKind(const std::vector<SessionEvent>& events, SessionEvent::Kind kind) {
  for (const SessionEvent& ev : events) {
    if (ev.kind == kind) {
      return true;
    }
  }
  return false;
}

void PumpPair(tests::FakeNetwork& net, Session& host, Session& guest, std::uint64_t& nowMs,
              std::uint32_t steps, std::uint32_t stepMs = 10u) {
  for (std::uint32_t i = 0; i < steps; ++i) {
    nowMs += stepMs;
    net.advanceTo(nowMs);
    host.tick(nowMs);
    guest.tick(nowMs);
  }
}

SessionConfig MakeConfig(const std::string& roomCode, PeerRole role) {
  SessionConfig cfg;
  cfg.roomCode = roomCode;
  cfg.role = role;
  cfg.matchSeed = UINT64_C(0x123456789ABCDEF0);
  cfg.peerTimeoutMs = 10000u;
  cfg.turnTimeoutMs = 5000u;
  cfg.connection.ws.url = "ws://127.0.0.1:8080/ws";
  cfg.connection.sessionToken = (role == PeerRole::Host) ? 100u : 200u;
  cfg.connection.pingIntervalMs = 2000u;
  cfg.connection.pongTimeoutMs = 6000u;
  cfg.connection.retransmitIntervalMs = 40u;
  cfg.connection.reconnectBaseDelayMs = 50u;
  cfg.limits.chatMinIntervalMs = 100u;
  return cfg;
}

TEST(SessionTests, RoomCodeValidationAndGeneration) {
  EXPECT_TRUE(IsValidRoomCode("ABCD"));
  EXPECT_TRUE(IsValidRoomCode("K7M9P2"));
  EXPECT_TRUE(IsValidRoomCode("12345678"));
  EXPECT_FALSE(IsValidRoomCode("ABC"));
  EXPECT_FALSE(IsValidRoomCode("123456789"));
  EXPECT_FALSE(IsValidRoomCode("abcd12"));
  EXPECT_FALSE(IsValidRoomCode("AB-12"));

  const std::string codeA = GenerateRoomCode(1u);
  const std::string codeB = GenerateRoomCode(2u);
  EXPECT_TRUE(IsValidRoomCode(codeA));
  EXPECT_TRUE(IsValidRoomCode(codeB));
  EXPECT_EQ(codeA.size(), 6u);
  EXPECT_NE(codeA, codeB);
}

TEST(SessionTests, MessageCodecRejectsUntrustedInputsBeforeAllocating) {
  // FullState claiming 2 GiB payload with only 18 bytes on the wire.
  const std::vector<std::uint8_t> maliciousFullState = {
      1u,    static_cast<std::uint8_t>(SessionMessageType::FullState),
      0,     0,
      0,     1,
      0,     0,
      0,     0,
      0,     0,
      0,     1,
      0x7Fu, 0xFFu,
      0xFFu, 0xFFu,
  };
  const auto decoded = DecodeSessionMessage(maliciousFullState);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, NetErrorCode::MessageTooLarge);

  // Chat with embedded control byte must be refused.
  const std::vector<std::uint8_t> badChat = {
      1u, static_cast<std::uint8_t>(SessionMessageType::Chat), 0, 3, 'h', '\n', 'i',
  };
  const auto decodedChat = DecodeSessionMessage(badChat);
  ASSERT_FALSE(decodedChat.has_value());
  EXPECT_EQ(decodedChat.error().code, NetErrorCode::InvalidUtf8);
}

TEST(SessionTests, FullMatchWithReadyTurnsHashMatchMismatchSyncChatAndLeave) {
  tests::FakeNetwork net;
  Session host([&]() { return net.createEndpointA(); });
  Session guest([&]() { return net.createEndpointB(); });

  const std::string roomCode = GenerateRoomCode(99u);
  std::uint64_t nowMs = 0u;
  ASSERT_TRUE(host.join(MakeConfig(roomCode, PeerRole::Host), nowMs).has_value());
  ASSERT_TRUE(guest.join(MakeConfig(roomCode, PeerRole::Guest), nowMs).has_value());

  PumpPair(net, host, guest, nowMs, 5u);
  EXPECT_TRUE(host.peerJoined());
  EXPECT_TRUE(guest.peerJoined());
  EXPECT_EQ(host.state(), SessionState::Lobby);
  EXPECT_EQ(guest.state(), SessionState::Lobby);

  ASSERT_TRUE(host.setReady(true).has_value());
  ASSERT_TRUE(guest.setReady(true).has_value());
  PumpPair(net, host, guest, nowMs, 5u);

  const auto hostLobbyEvents = DrainEvents(host);
  const auto guestLobbyEvents = DrainEvents(guest);
  EXPECT_TRUE(HasEventKind(hostLobbyEvents, SessionEvent::Kind::MatchStarted));
  EXPECT_TRUE(HasEventKind(guestLobbyEvents, SessionEvent::Kind::MatchStarted));
  EXPECT_EQ(host.state(), SessionState::Playing);
  EXPECT_EQ(guest.state(), SessionState::Playing);
  EXPECT_EQ(host.currentTurn(), 1u);
  EXPECT_EQ(guest.currentTurn(), 1u);
  EXPECT_EQ(host.activeTurnRole(), PeerRole::Host);

  // Turn 1 (Host): matching hashes advance both peers to turn 2.
  const std::vector<std::uint8_t> turn1Input = {0x10u, 0x20u, 0x30u};
  EXPECT_FALSE(guest.submitTurnInput(1u, turn1Input).has_value());
  ASSERT_TRUE(host.submitTurnInput(1u, turn1Input).has_value());
  PumpPair(net, host, guest, nowMs, 5u);

  const auto guestTurn1Events = DrainEvents(guest);
  ASSERT_EQ(guestTurn1Events.size(), 1u);
  EXPECT_EQ(guestTurn1Events[0].kind, SessionEvent::Kind::TurnInputReceived);
  EXPECT_EQ(guestTurn1Events[0].turnNumber, 1u);
  EXPECT_THAT(guestTurn1Events[0].data, ElementsAre(0x10u, 0x20u, 0x30u));

  const std::uint64_t hash1 = UINT64_C(0xAAAABBBBCCCCDDDD);
  ASSERT_TRUE(host.submitTurnStateHash(1u, hash1).has_value());
  ASSERT_TRUE(guest.submitTurnStateHash(1u, hash1).has_value());
  PumpPair(net, host, guest, nowMs, 5u);

  EXPECT_TRUE(HasEventKind(DrainEvents(host), SessionEvent::Kind::TurnHashesMatched));
  EXPECT_TRUE(HasEventKind(DrainEvents(guest), SessionEvent::Kind::TurnHashesMatched));
  EXPECT_EQ(host.currentTurn(), 2u);
  EXPECT_EQ(guest.currentTurn(), 2u);
  EXPECT_EQ(host.activeTurnRole(), PeerRole::Guest);

  // Turn 2 (Guest): hashes differ -> Guest's authoritative snapshot syncs Host.
  const std::vector<std::uint8_t> turn2Input = {0x44u, 0x55u};
  const std::vector<std::uint8_t> authSnapshot = {0xDEu, 0xADu, 0xBEu, 0xEFu};
  ASSERT_TRUE(guest.submitTurnInput(2u, turn2Input).has_value());
  PumpPair(net, host, guest, nowMs, 5u);
  (void)DrainEvents(host);

  ASSERT_TRUE(guest.submitTurnStateHash(2u, UINT64_C(0x1111), authSnapshot).has_value());
  ASSERT_TRUE(host.submitTurnStateHash(2u, UINT64_C(0x2222)).has_value());
  PumpPair(net, host, guest, nowMs, 8u);

  const auto hostDesyncEvents = DrainEvents(host);
  EXPECT_TRUE(HasEventKind(hostDesyncEvents, SessionEvent::Kind::StateHashMismatch));
  bool gotSnapshot = false;
  for (const SessionEvent& ev : hostDesyncEvents) {
    if (ev.kind == SessionEvent::Kind::FullStateReceived) {
      gotSnapshot = true;
      EXPECT_EQ(ev.turnNumber, 2u);
      EXPECT_EQ(ev.seedOrHash, UINT64_C(0x1111));
      EXPECT_THAT(ev.data, ElementsAre(0xDEu, 0xADu, 0xBEu, 0xEFu));
    }
  }
  EXPECT_TRUE(gotSnapshot);
  EXPECT_EQ(host.currentTurn(), 3u);
  EXPECT_EQ(guest.currentTurn(), 3u);

  // Chat line and rate-limit check.
  ASSERT_TRUE(host.sendChat("gl hf").has_value());
  EXPECT_EQ(host.sendChat("spam").error().code, NetErrorCode::RateLimited);
  EXPECT_EQ(host.sendChat("bad\nline").error().code, NetErrorCode::InvalidArgument);
  PumpPair(net, host, guest, nowMs, 5u);

  const auto guestChatEvents = DrainEvents(guest);
  bool gotChat = false;
  for (const SessionEvent& ev : guestChatEvents) {
    if (ev.kind == SessionEvent::Kind::ChatReceived) {
      gotChat = true;
      EXPECT_EQ(ev.role, PeerRole::Host);
      EXPECT_EQ(ev.text, "gl hf");
    }
  }
  EXPECT_TRUE(gotChat);

  // Clean leave notifies peer and ends both sides.
  guest.leave("gg");
  PumpPair(net, host, guest, nowMs, 5u);
  const auto hostEndEvents = DrainEvents(host);
  EXPECT_TRUE(HasEventKind(hostEndEvents, SessionEvent::Kind::PeerLeft));
  EXPECT_TRUE(HasEventKind(hostEndEvents, SessionEvent::Kind::Ended));
  EXPECT_EQ(host.state(), SessionState::Ended);
  EXPECT_EQ(guest.state(), SessionState::Ended);
}

TEST(SessionTests, CompletesMatchUnderSimulatedLossDelayReorderingAndReconnect) {
  tests::FakeNetworkProfile harsh;
  harsh.seed = 777u;
  harsh.dropProbability = 0.25;
  harsh.minDelayMs = 10u;
  harsh.maxDelayMs = 60u;
  harsh.reorderProbability = 0.45;
  harsh.duplicateProbability = 0.15;

  tests::FakeNetwork net(harsh);
  Session host([&]() { return net.createEndpointA(); });
  Session guest([&]() { return net.createEndpointB(); });

  const std::string roomCode = "R4ND99";
  std::uint64_t nowMs = 0u;
  ASSERT_TRUE(host.join(MakeConfig(roomCode, PeerRole::Host), nowMs).has_value());
  ASSERT_TRUE(guest.join(MakeConfig(roomCode, PeerRole::Guest), nowMs).has_value());

  PumpPair(net, host, guest, nowMs, 60u, 15u);
  ASSERT_TRUE(host.peerJoined());
  ASSERT_TRUE(guest.peerJoined());

  ASSERT_TRUE(host.setReady(true).has_value());
  ASSERT_TRUE(guest.setReady(true).has_value());
  PumpPair(net, host, guest, nowMs, 80u, 15u);
  ASSERT_EQ(host.state(), SessionState::Playing);
  ASSERT_EQ(guest.state(), SessionState::Playing);
  (void)DrainEvents(host);
  (void)DrainEvents(guest);

  // Simulate an abrupt transport drop on Host mid-match, then play 4 turns + chat.
  net.dropEndpointA();
  for (std::uint32_t turn = 1u; turn <= 4u; ++turn) {
    Session& active = (turn % 2u == 1u) ? host : guest;
    Session& passive = (turn % 2u == 1u) ? guest : host;
    const std::vector<std::uint8_t> input = {static_cast<std::uint8_t>(turn), 0x77u};
    ASSERT_TRUE(active.submitTurnInput(turn, input).has_value());

    bool passiveGotInput = false;
    for (int i = 0; i < 120 && !passiveGotInput; ++i) {
      PumpPair(net, host, guest, nowMs, 1u, 15u);
      for (const SessionEvent& ev : DrainEvents(passive)) {
        if (ev.kind == SessionEvent::Kind::TurnInputReceived && ev.turnNumber == turn) {
          EXPECT_THAT(ev.data, ElementsAre(static_cast<std::uint8_t>(turn), 0x77u));
          passiveGotInput = true;
        }
      }
      (void)DrainEvents(active);
    }
    ASSERT_TRUE(passiveGotInput) << "turn " << turn;

    const std::uint64_t authHash = UINT64_C(0x5000) + turn;
    if (turn == 3u) {
      const std::vector<std::uint8_t> snap = {0xFAu, 0xCEu, static_cast<std::uint8_t>(turn)};
      ASSERT_TRUE(active.submitTurnStateHash(turn, authHash, snap).has_value());
      ASSERT_TRUE(passive.submitTurnStateHash(turn, authHash ^ 1u).has_value());
    } else {
      ASSERT_TRUE(active.submitTurnStateHash(turn, authHash).has_value());
      ASSERT_TRUE(passive.submitTurnStateHash(turn, authHash).has_value());
    }

    for (int i = 0; i < 120 && (host.currentTurn() <= turn || guest.currentTurn() <= turn); ++i) {
      PumpPair(net, host, guest, nowMs, 1u, 15u);
    }
    EXPECT_EQ(host.currentTurn(), turn + 1u);
    EXPECT_EQ(guest.currentTurn(), turn + 1u);
    (void)DrainEvents(host);
    (void)DrainEvents(guest);
  }

  EXPECT_GT(net.droppedPacketCount(), 0u);
  EXPECT_GT(net.reorderedPacketCount(), 0u);
}

TEST(SessionTests, DetectsTurnTimeoutAndPeerTimeout) {
  tests::FakeNetwork net;
  Session host([&]() { return net.createEndpointA(); });
  Session guest([&]() { return net.createEndpointB(); });

  SessionConfig hostCfg = MakeConfig("TIME01", PeerRole::Host);
  hostCfg.peerTimeoutMs = 4000u;
  hostCfg.turnTimeoutMs = 1500u;
  hostCfg.connection.pingIntervalMs = 0u;

  SessionConfig guestCfg = MakeConfig("TIME01", PeerRole::Guest);
  guestCfg.peerTimeoutMs = 4000u;
  guestCfg.turnTimeoutMs = 1500u;
  guestCfg.connection.pingIntervalMs = 0u;

  std::uint64_t nowMs = 0u;
  ASSERT_TRUE(host.join(hostCfg, nowMs).has_value());
  ASSERT_TRUE(guest.join(guestCfg, nowMs).has_value());
  PumpPair(net, host, guest, nowMs, 5u, 10u);

  ASSERT_TRUE(host.setReady(true).has_value());
  ASSERT_TRUE(guest.setReady(true).has_value());
  PumpPair(net, host, guest, nowMs, 5u, 10u);
  (void)DrainEvents(host);
  (void)DrainEvents(guest);

  // Advance past turnTimeoutMs without submitting input; TurnTimedOut fires.
  nowMs += 1600u;
  host.tick(nowMs);
  const auto turnEvents = DrainEvents(host);
  EXPECT_TRUE(HasEventKind(turnEvents, SessionEvent::Kind::TurnTimedOut));
  EXPECT_THAT(host.state(), Eq(SessionState::Playing));

  // Advance past peerTimeoutMs with zero traffic from guest; PeerTimedOut ends the session.
  nowMs += 3000u;
  host.tick(nowMs);
  const auto timeoutEvents = DrainEvents(host);
  EXPECT_TRUE(HasEventKind(timeoutEvents, SessionEvent::Kind::PeerTimedOut));
  EXPECT_TRUE(HasEventKind(timeoutEvents, SessionEvent::Kind::Ended));
  EXPECT_EQ(host.state(), SessionState::Ended);
}

}  // namespace
}  // namespace donner::engine
