#pragma once
/// @file

#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "donner/engine/net/WebSocketClient.h"

namespace donner::engine::tests {

/// Fault-injection profile for \ref FakeNetwork.
struct FakeNetworkProfile {
  std::uint64_t seed = 42u;
  double dropProbability = 0.0;
  std::uint32_t minDelayMs = 0u;
  std::uint32_t maxDelayMs = 0u;
  double reorderProbability = 0.0;
  double duplicateProbability = 0.0;
};

/// Deterministic two-endpoint simulated WebSocket transport with loss, delay, and reordering.
class FakeNetwork {
public:
  explicit FakeNetwork(FakeNetworkProfile profile = {}) : profile_(profile), rng_(profile.seed) {}

  void setProfile(FakeNetworkProfile profile) {
    profile_ = profile;
    rng_.seed(profile.seed);
  }

  std::unique_ptr<WebSocketClient> createEndpointA() {
    auto client = std::make_unique<Endpoint>(this, /*isA=*/true);
    endpointA_ = client.get();
    return client;
  }

  std::unique_ptr<WebSocketClient> createEndpointB() {
    auto client = std::make_unique<Endpoint>(this, /*isA=*/false);
    endpointB_ = client.get();
    return client;
  }

  void advanceTo(std::uint64_t nowMs) {
    nowMs_ = nowMs;
    deliverQueue(inFlightAToB_, endpointB_);
    deliverQueue(inFlightBToA_, endpointA_);
  }

  void dropEndpointA() {
    if (endpointA_ != nullptr) {
      endpointA_->abruptDisconnect();
    }
  }

  void dropEndpointB() {
    if (endpointB_ != nullptr) {
      endpointB_->abruptDisconnect();
    }
  }

  [[nodiscard]] std::size_t droppedPacketCount() const { return droppedPackets_; }
  [[nodiscard]] std::size_t reorderedPacketCount() const { return reorderedPackets_; }
  [[nodiscard]] std::size_t totalSentPackets() const { return totalSentPackets_; }

private:
  struct InFlightPacket {
    std::uint64_t deliverAtMs = 0;
    std::vector<std::uint8_t> payload;
  };

  class Endpoint final : public WebSocketClient {
  public:
    Endpoint(FakeNetwork* net, bool isA) : net_(net), isA_(isA) {}
    ~Endpoint() override { net_->detachEndpoint(this, isA_); }

    Expected<void, NetError> connect(const WebSocketConfig& config) override {
      config_ = config;
      state_ = WebSocketState::Open;
      events_.push_back(WebSocketEvent{WebSocketEvent::Kind::Opened});
      return {};
    }

    Expected<void, NetError> sendBinary(std::span<const std::uint8_t> payload) override {
      if (state_ != WebSocketState::Open) {
        return Unexpected(MakeNetError(NetErrorCode::Disconnected, "Fake endpoint closed"));
      }
      if (payload.size() > config_.maxMessageBytes) {
        return Unexpected(MakeNetError(NetErrorCode::MessageTooLarge, "Payload exceeds limit"));
      }
      net_->enqueuePacket(isA_, payload);
      return {};
    }

    Expected<void, NetError> sendPing(std::span<const std::uint8_t>) override { return {}; }

    void close(std::uint16_t code, std::string_view reason) override {
      state_ = WebSocketState::Closed;
      events_.push_back(
          WebSocketEvent{WebSocketEvent::Kind::Closed, {}, code, std::string(reason), {}});
    }

    void abruptDisconnect() {
      if (state_ == WebSocketState::Open) {
        state_ = WebSocketState::Closed;
        events_.push_back(
            WebSocketEvent{WebSocketEvent::Kind::Closed, {}, 1006u, "simulated drop", {}});
      }
    }

    void deliver(std::vector<std::uint8_t> payload) {
      if (state_ != WebSocketState::Open) {
        return;
      }
      WebSocketEvent ev;
      ev.kind = WebSocketEvent::Kind::Message;
      ev.data = std::move(payload);
      events_.push_back(std::move(ev));
    }

    void poll() override {}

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
    FakeNetwork* net_;
    bool isA_;
    WebSocketConfig config_;
    WebSocketState state_ = WebSocketState::Disconnected;
    std::deque<WebSocketEvent> events_;
  };

  void detachEndpoint(Endpoint* ep, bool isA) {
    if (isA && endpointA_ == ep) {
      endpointA_ = nullptr;
    } else if (!isA && endpointB_ == ep) {
      endpointB_ = nullptr;
    }
  }

  void enqueuePacket(bool fromA, std::span<const std::uint8_t> payload) {
    ++totalSentPackets_;
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    if (profile_.dropProbability > 0.0 && unit(rng_) < profile_.dropProbability) {
      ++droppedPackets_;
      return;
    }

    std::uint32_t delay = profile_.minDelayMs;
    if (profile_.maxDelayMs > profile_.minDelayMs) {
      std::uniform_int_distribution<std::uint32_t> dist(profile_.minDelayMs, profile_.maxDelayMs);
      delay = dist(rng_);
    }

    auto& queue = fromA ? inFlightAToB_ : inFlightBToA_;
    if (profile_.reorderProbability > 0.0 && unit(rng_) < profile_.reorderProbability) {
      delay += std::max<std::uint32_t>(15u, profile_.maxDelayMs);
      ++reorderedPackets_;
    }

    InFlightPacket packet{nowMs_ + delay,
                          std::vector<std::uint8_t>(payload.begin(), payload.end())};
    queue.push_back(packet);

    if (profile_.duplicateProbability > 0.0 && unit(rng_) < profile_.duplicateProbability) {
      InFlightPacket dup = packet;
      dup.deliverAtMs += 5u;
      queue.push_back(std::move(dup));
    }
  }

  void deliverQueue(std::vector<InFlightPacket>& queue, Endpoint* target) {
    if (target == nullptr) {
      queue.clear();
      return;
    }
    std::vector<InFlightPacket> ready;
    std::vector<InFlightPacket> remaining;
    for (auto& pkt : queue) {
      if (pkt.deliverAtMs <= nowMs_) {
        ready.push_back(std::move(pkt));
      } else {
        remaining.push_back(std::move(pkt));
      }
    }
    queue = std::move(remaining);
    std::stable_sort(ready.begin(), ready.end(),
                     [](const InFlightPacket& a, const InFlightPacket& b) {
                       return a.deliverAtMs < b.deliverAtMs;
                     });
    for (auto& pkt : ready) {
      target->deliver(std::move(pkt.payload));
    }
  }

  FakeNetworkProfile profile_;
  std::mt19937_64 rng_;
  std::uint64_t nowMs_ = 0;
  Endpoint* endpointA_ = nullptr;
  Endpoint* endpointB_ = nullptr;
  std::vector<InFlightPacket> inFlightAToB_;
  std::vector<InFlightPacket> inFlightBToA_;
  std::size_t droppedPackets_ = 0;
  std::size_t reorderedPackets_ = 0;
  std::size_t totalSentPackets_ = 0;
};

}  // namespace donner::engine::tests
