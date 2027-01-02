#include "donner/engine/net/FramedConnection.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace donner::engine {
namespace {

using ::testing::ElementsAre;

struct FakePipe {
  std::deque<std::vector<std::uint8_t>> aToB;
  std::deque<std::vector<std::uint8_t>> bToA;
};

class ScriptedWebSocketClient final : public WebSocketClient {
public:
  struct SharedEndpoint {
    std::deque<std::vector<std::uint8_t>>* inbox = nullptr;
    std::deque<std::vector<std::uint8_t>>* outbox = nullptr;
    bool openOnConnect = true;
    bool dropNextOpen = false;
    std::vector<ScriptedWebSocketClient*> instances;
  };

  explicit ScriptedWebSocketClient(SharedEndpoint* endpoint) : endpoint_(endpoint) {
    endpoint_->instances.push_back(this);
  }

  Expected<void, NetError> connect(const WebSocketConfig& config) override {
    config_ = config;
    if (endpoint_->dropNextOpen) {
      endpoint_->dropNextOpen = false;
      state_ = WebSocketState::Failed;
      events_.push_back(WebSocketEvent{
          WebSocketEvent::Kind::Error,
          {},
          0,
          {},
          MakeNetError(NetErrorCode::ConnectFailed, "simulated failure"),
      });
      return {};
    }
    state_ = WebSocketState::Open;
    if (endpoint_->openOnConnect) {
      events_.push_back(WebSocketEvent{WebSocketEvent::Kind::Opened});
    }
    return {};
  }

  Expected<void, NetError> sendBinary(std::span<const std::uint8_t> payload) override {
    if (state_ != WebSocketState::Open) {
      return Unexpected(MakeNetError(NetErrorCode::Disconnected, "closed"));
    }
    endpoint_->outbox->emplace_back(payload.begin(), payload.end());
    return {};
  }

  Expected<void, NetError> sendPing(std::span<const std::uint8_t>) override { return {}; }

  void close(std::uint16_t code, std::string_view reason) override {
    state_ = WebSocketState::Closed;
    events_.push_back(
        WebSocketEvent{WebSocketEvent::Kind::Closed, {}, code, std::string(reason), {}});
  }

  void forceAbruptDisconnect() {
    state_ = WebSocketState::Closed;
    events_.push_back(WebSocketEvent{WebSocketEvent::Kind::Closed, {}, 1006u, "network drop", {}});
  }

  void poll() override {
    if (state_ != WebSocketState::Open) {
      return;
    }
    while (!endpoint_->inbox->empty()) {
      WebSocketEvent ev;
      ev.kind = WebSocketEvent::Kind::Message;
      ev.data = std::move(endpoint_->inbox->front());
      endpoint_->inbox->pop_front();
      events_.push_back(std::move(ev));
    }
  }

  std::optional<WebSocketEvent> nextEvent() override {
    if (events_.empty()) {
      return std::nullopt;
    }
    WebSocketEvent ev = std::move(events_.front());
    events_.pop_front();
    return ev;
  }

  [[nodiscard]] WebSocketState state() const override { return state_; }

private:
  SharedEndpoint* endpoint_;
  WebSocketConfig config_;
  WebSocketState state_ = WebSocketState::Disconnected;
  std::deque<WebSocketEvent> events_;
};

TEST(FramedConnectionTests, OrderedDeliveryPingPongAndAck) {
  FakePipe pipe;
  ScriptedWebSocketClient::SharedEndpoint epA{&pipe.bToA, &pipe.aToB};
  ScriptedWebSocketClient::SharedEndpoint epB{&pipe.aToB, &pipe.bToA};

  FramedConnection connA([&]() { return std::make_unique<ScriptedWebSocketClient>(&epA); });
  FramedConnection connB([&]() { return std::make_unique<ScriptedWebSocketClient>(&epB); });

  FramedConnectionConfig cfg;
  cfg.ws.url = "ws://127.0.0.1:8080/ws";
  cfg.sessionToken = 0xCAFEu;
  cfg.pingIntervalMs = 1000u;
  cfg.pongTimeoutMs = 3000u;

  ASSERT_TRUE(connA.connect(cfg, 0u).has_value());
  ASSERT_TRUE(connB.connect(cfg, 0u).has_value());
  connA.tick(0u);
  connB.tick(0u);
  ASSERT_EQ(connA.nextEvent()->kind, FramedConnectionEvent::Kind::Opened);
  ASSERT_EQ(connB.nextEvent()->kind, FramedConnectionEvent::Kind::Opened);

  const std::vector<std::uint8_t> first = {1u, 2u};
  const std::vector<std::uint8_t> second = {3u, 4u};
  ASSERT_TRUE(connA.sendData(first).has_value());
  ASSERT_TRUE(connA.sendData(second).has_value());
  EXPECT_EQ(connA.unackedCount(), 2u);

  // Swap the two wire frames in transit to verify strict sequence reordering.
  ASSERT_EQ(pipe.aToB.size(), 2u);
  std::swap(pipe.aToB[0], pipe.aToB[1]);

  connB.tick(10u);
  auto ev1 = connB.nextEvent();
  auto ev2 = connB.nextEvent();
  ASSERT_TRUE(ev1.has_value());
  ASSERT_TRUE(ev2.has_value());
  EXPECT_EQ(ev1->sequence, 1u);
  EXPECT_THAT(ev1->payload, ElementsAre(1u, 2u));
  EXPECT_EQ(ev2->sequence, 2u);
  EXPECT_THAT(ev2->payload, ElementsAre(3u, 4u));

  // Ack reaches A and clears its unacked buffer.
  connA.tick(20u);
  EXPECT_EQ(connA.unackedCount(), 0u);
  EXPECT_EQ(connA.lastAckedSequence(), 2u);

  // Trigger Ping at t=1000ms, Pong arrives at t=1025ms.
  connA.tick(1000u);
  connB.tick(1010u);
  connA.tick(1025u);
  ASSERT_TRUE(connA.lastRttMs().has_value());
  EXPECT_EQ(*connA.lastRttMs(), 25u);
}

TEST(FramedConnectionTests, ReconnectWithResumeReplaysUnackedWithoutDuplicates) {
  FakePipe pipe;
  ScriptedWebSocketClient::SharedEndpoint epA{&pipe.bToA, &pipe.aToB};
  ScriptedWebSocketClient::SharedEndpoint epB{&pipe.aToB, &pipe.bToA};

  FramedConnection connA([&]() { return std::make_unique<ScriptedWebSocketClient>(&epA); });
  FramedConnection connB([&]() { return std::make_unique<ScriptedWebSocketClient>(&epB); });

  FramedConnectionConfig cfg;
  cfg.ws.url = "ws://127.0.0.1:8080/ws";
  cfg.sessionToken = 0x1234u;
  cfg.reconnectBaseDelayMs = 100u;
  cfg.retransmitIntervalMs = 0u;

  ASSERT_TRUE(connA.connect(cfg, 0u).has_value());
  ASSERT_TRUE(connB.connect(cfg, 0u).has_value());
  connA.tick(0u);
  connB.tick(0u);
  (void)connA.nextEvent();
  (void)connB.nextEvent();

  const std::vector<std::uint8_t> msg1 = {11u};
  const std::vector<std::uint8_t> msg2 = {22u};
  ASSERT_TRUE(connA.sendData(msg1).has_value());
  connB.tick(10u);
  auto bMsg1 = connB.nextEvent();
  ASSERT_TRUE(bMsg1.has_value());
  EXPECT_THAT(bMsg1->payload, ElementsAre(11u));

  // Drop B's ack and drop A's connection before msg2 arrives.
  pipe.bToA.clear();
  ASSERT_TRUE(connA.sendData(msg2).has_value());
  pipe.aToB.clear();
  epA.instances.back()->forceAbruptDisconnect();

  connA.tick(20u);
  EXPECT_EQ(connA.state(), FramedConnectionState::Reconnecting);

  // Advance past reconnect backoff; A reconnects, sends Resume, B replies ResumeAck, A replays
  // msg2.
  connA.tick(120u);
  EXPECT_EQ(connA.state(), FramedConnectionState::Open);
  connB.tick(130u);
  connA.tick(140u);
  connB.tick(150u);

  auto resumed = connA.nextEvent();
  ASSERT_TRUE(resumed.has_value());
  EXPECT_EQ(resumed->kind, FramedConnectionEvent::Kind::Resumed);

  // B must receive msg2 exactly once and NOT receive msg1 again.
  auto bMsg2 = connB.nextEvent();
  ASSERT_TRUE(bMsg2.has_value());
  EXPECT_EQ(bMsg2->sequence, 2u);
  EXPECT_THAT(bMsg2->payload, ElementsAre(22u));
  EXPECT_FALSE(connB.nextEvent().has_value());
}

TEST(FramedConnectionTests, EnforcesPayloadAndQueueLimits) {
  FakePipe pipe;
  ScriptedWebSocketClient::SharedEndpoint epA{&pipe.bToA, &pipe.aToB};
  FramedConnection connA([&]() { return std::make_unique<ScriptedWebSocketClient>(&epA); });

  FramedConnectionConfig cfg;
  cfg.ws.url = "ws://127.0.0.1:8080/ws";
  cfg.limits.maxPayloadBytes = 8u;
  cfg.limits.maxResumeBuffer = 2u;
  cfg.limits.maxQueuedOutgoing = 2u;

  ASSERT_TRUE(connA.connect(cfg, 0u).has_value());
  connA.tick(0u);
  (void)connA.nextEvent();

  const std::vector<std::uint8_t> tooBig(9u, 0xFFu);
  const auto bigRes = connA.sendData(tooBig);
  ASSERT_FALSE(bigRes.has_value());
  EXPECT_EQ(bigRes.error().code, NetErrorCode::FrameTooLarge);

  const std::vector<std::uint8_t> ok = {1u, 2u};
  ASSERT_TRUE(connA.sendData(ok).has_value());
  ASSERT_TRUE(connA.sendData(ok).has_value());
  const auto fullRes = connA.sendData(ok);
  ASSERT_FALSE(fullRes.has_value());
  EXPECT_EQ(fullRes.error().code, NetErrorCode::QueueFull);
}

}  // namespace
}  // namespace donner::engine
