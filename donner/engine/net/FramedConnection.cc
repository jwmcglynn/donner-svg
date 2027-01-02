#include "donner/engine/net/FramedConnection.h"

#include <algorithm>

namespace donner::engine {

std::ostream& operator<<(std::ostream& os, FramedConnectionState state) {
  switch (state) {
    case FramedConnectionState::Disconnected: return os << "Disconnected";
    case FramedConnectionState::Connecting: return os << "Connecting";
    case FramedConnectionState::Open: return os << "Open";
    case FramedConnectionState::Reconnecting: return os << "Reconnecting";
    case FramedConnectionState::Closed: return os << "Closed";
    case FramedConnectionState::Failed: return os << "Failed";
  }
  return os << "Unknown";
}

FramedConnection::FramedConnection(TransportFactory factory) : factory_(std::move(factory)) {}

Expected<void, NetError> FramedConnection::connect(const FramedConnectionConfig& config,
                                                   std::uint64_t nowMs) {
  if (!factory_) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Transport factory is empty"));
  }

  config_ = config;
  config_.limits.maxPayloadBytes =
      std::min(config_.limits.maxPayloadBytes, kHardMaxFramePayloadBytes);
  if (config_.ws.maxMessageBytes < config_.limits.maxPayloadBytes + kFrameHeaderBytes) {
    config_.ws.maxMessageBytes =
        config_.limits.maxPayloadBytes + static_cast<std::uint32_t>(kFrameHeaderBytes);
  }

  everOpened_ = false;
  intentionalClose_ = false;
  lastTickMs_ = nowMs;
  lastActivityMs_ = nowMs;
  lastPingSentMs_ = nowMs;
  pendingPingSeq_ = 0;
  awaitingPong_ = false;
  lastRttMs_.reset();
  nextSendSeq_ = 1;
  lastReceivedSeq_ = 0;
  lastAckedSeq_ = 0;
  reconnectAttempts_ = 0;
  nextReconnectMs_ = 0;
  unackedOutgoing_.clear();
  reorderBuffer_.clear();
  events_.clear();

  state_ = FramedConnectionState::Connecting;
  return openTransport(nowMs);
}

Expected<void, NetError> FramedConnection::openTransport(std::uint64_t nowMs) {
  transport_ = factory_();
  if (!transport_) {
    state_ = FramedConnectionState::Failed;
    return Unexpected(MakeNetError(NetErrorCode::ConnectFailed, "Factory returned null transport"));
  }
  auto result = transport_->connect(config_.ws);
  if (!result.has_value()) {
    transport_.reset();
    if (everOpened_) {
      beginReconnect(nowMs, result.error().message);
      return {};
    }
    state_ = FramedConnectionState::Failed;
    return Unexpected(result.error());
  }
  return {};
}

Expected<std::uint32_t, NetError> FramedConnection::sendData(
    std::span<const std::uint8_t> payload) {
  if (state_ != FramedConnectionState::Open && state_ != FramedConnectionState::Reconnecting) {
    return Unexpected(MakeNetError(NetErrorCode::Disconnected, "Connection is not active"));
  }
  const std::size_t maxBuffered =
      std::min<std::size_t>(config_.limits.maxQueuedOutgoing, config_.limits.maxResumeBuffer);
  if (unackedOutgoing_.size() >= maxBuffered) {
    return Unexpected(MakeNetError(NetErrorCode::QueueFull, "Outgoing frame queue is full"));
  }

  Frame frame;
  frame.version = kFrameProtocolVersion;
  frame.type = FrameType::Data;
  frame.flags = 0;
  frame.sequence = nextSendSeq_;
  frame.payload.assign(payload.begin(), payload.end());

  auto wire = EncodeFrame(frame, config_.limits);
  if (!wire.has_value()) {
    return Unexpected(wire.error());
  }

  ++nextSendSeq_;
  PendingOutgoing pending;
  pending.frame = std::move(frame);
  pending.wireBytes = std::move(*wire);
  pending.lastSentMs = lastTickMs_;

  if (state_ == FramedConnectionState::Open && transport_) {
    (void)transport_->sendBinary(pending.wireBytes);
  }
  const std::uint32_t assignedSeq = pending.frame.sequence;
  unackedOutgoing_.push_back(std::move(pending));
  return assignedSeq;
}

void FramedConnection::close(std::uint16_t code, std::string_view reason) {
  intentionalClose_ = true;
  if (transport_) {
    transport_->close(code, reason);
  }
  state_ = FramedConnectionState::Closed;
}

void FramedConnection::emitEvent(FramedConnectionEvent event) {
  if (events_.size() < config_.limits.maxQueuedIncoming) {
    events_.push_back(std::move(event));
  }
}

void FramedConnection::sendRawFrame(const Frame& frame) {
  if (!transport_ || state_ != FramedConnectionState::Open) {
    return;
  }
  auto wire = EncodeFrame(frame, config_.limits);
  if (wire.has_value()) {
    (void)transport_->sendBinary(*wire);
  }
}

void FramedConnection::acknowledgeUpTo(std::uint32_t ackSeq) {
  if (ackSeq > lastAckedSeq_) {
    lastAckedSeq_ = ackSeq;
  }
  while (!unackedOutgoing_.empty() && unackedOutgoing_.front().frame.sequence <= lastAckedSeq_) {
    unackedOutgoing_.pop_front();
  }
}

void FramedConnection::replayUnacked(std::uint64_t nowMs) {
  if (!transport_ || state_ != FramedConnectionState::Open) {
    return;
  }
  for (PendingOutgoing& pending : unackedOutgoing_) {
    (void)transport_->sendBinary(pending.wireBytes);
    pending.lastSentMs = nowMs;
  }
}

void FramedConnection::deliverOrderedData() {
  while (true) {
    const auto it = reorderBuffer_.find(lastReceivedSeq_ + 1u);
    if (it == reorderBuffer_.end()) {
      break;
    }
    ++lastReceivedSeq_;
    FramedConnectionEvent event;
    event.kind = FramedConnectionEvent::Kind::Data;
    event.sequence = lastReceivedSeq_;
    event.payload = std::move(it->second);
    reorderBuffer_.erase(it);
    emitEvent(std::move(event));
  }
}

void FramedConnection::handleIncomingFrame(Frame&& frame, std::uint64_t nowMs) {
  lastActivityMs_ = nowMs;
  switch (frame.type) {
    case FrameType::Data: {
      if (frame.sequence == 0) {
        emitEvent(FramedConnectionEvent{
            FramedConnectionEvent::Kind::Error,
            0,
            {},
            0,
            {},
            MakeNetError(NetErrorCode::ProtocolError, "Data frame sequence must be >= 1"),
        });
        return;
      }
      if (frame.sequence == lastReceivedSeq_ + 1u) {
        ++lastReceivedSeq_;
        emitEvent(FramedConnectionEvent{
            FramedConnectionEvent::Kind::Data,
            frame.sequence,
            std::move(frame.payload),
            0,
            {},
            {},
        });
        deliverOrderedData();
      } else if (frame.sequence > lastReceivedSeq_ + 1u) {
        if (reorderBuffer_.find(frame.sequence) == reorderBuffer_.end()) {
          if (reorderBuffer_.size() >= config_.limits.maxReorderBuffer) {
            emitEvent(FramedConnectionEvent{
                FramedConnectionEvent::Kind::Error,
                frame.sequence,
                {},
                0,
                {},
                MakeNetError(NetErrorCode::QueueFull, "Incoming reorder buffer full"),
            });
            return;
          }
          reorderBuffer_.emplace(frame.sequence, std::move(frame.payload));
        }
      }
      Frame ack;
      ack.type = FrameType::Ack;
      ack.sequence = lastReceivedSeq_;
      sendRawFrame(ack);
      return;
    }
    case FrameType::Ping: {
      Frame pong;
      pong.type = FrameType::Pong;
      pong.sequence = frame.sequence;
      pong.payload = std::move(frame.payload);
      sendRawFrame(pong);
      return;
    }
    case FrameType::Pong: {
      if (awaitingPong_ && frame.sequence == pendingPingSeq_) {
        awaitingPong_ = false;
        const std::uint64_t elapsed = nowMs >= lastPingSentMs_ ? (nowMs - lastPingSentMs_) : 0u;
        lastRttMs_ = static_cast<std::uint32_t>(std::min<std::uint64_t>(elapsed, 0xFFFFFFFFu));
      }
      return;
    }
    case FrameType::Resume: {
      auto resume = DecodeResumePayload(frame.payload);
      if (!resume.has_value()) {
        emitEvent(FramedConnectionEvent{
            FramedConnectionEvent::Kind::Error, 0, {}, 0, {}, resume.error()});
        return;
      }
      acknowledgeUpTo(resume->lastReceivedSeq);
      Frame ack;
      ack.type = FrameType::ResumeAck;
      ack.sequence = lastReceivedSeq_;
      ack.payload = EncodeResumePayload(ResumePayload{config_.sessionToken, lastReceivedSeq_});
      sendRawFrame(ack);
      replayUnacked(nowMs);
      return;
    }
    case FrameType::ResumeAck: {
      auto resume = DecodeResumePayload(frame.payload);
      if (!resume.has_value()) {
        emitEvent(FramedConnectionEvent{
            FramedConnectionEvent::Kind::Error, 0, {}, 0, {}, resume.error()});
        return;
      }
      acknowledgeUpTo(resume->lastReceivedSeq);
      replayUnacked(nowMs);
      emitEvent(FramedConnectionEvent{FramedConnectionEvent::Kind::Resumed});
      return;
    }
    case FrameType::Ack: {
      acknowledgeUpTo(frame.sequence);
      return;
    }
  }
}

void FramedConnection::beginReconnect(std::uint64_t nowMs, std::string_view reason) {
  transport_.reset();
  awaitingPong_ = false;
  if (intentionalClose_ || !everOpened_ || reconnectAttempts_ >= config_.maxReconnectAttempts) {
    state_ = FramedConnectionState::Failed;
    emitEvent(FramedConnectionEvent{
        FramedConnectionEvent::Kind::Error,
        0,
        {},
        0,
        std::string(reason),
        MakeNetError(NetErrorCode::Disconnected, reason),
    });
    return;
  }

  const std::uint32_t shift = std::min<std::uint32_t>(reconnectAttempts_, 10u);
  const std::uint64_t delay =
      std::min<std::uint64_t>(static_cast<std::uint64_t>(config_.reconnectBaseDelayMs) << shift,
                              config_.reconnectMaxDelayMs);
  ++reconnectAttempts_;
  nextReconnectMs_ = nowMs + delay;
  state_ = FramedConnectionState::Reconnecting;
}

void FramedConnection::handleTransportEvent(WebSocketEvent&& event, std::uint64_t nowMs) {
  switch (event.kind) {
    case WebSocketEvent::Kind::Opened: {
      const bool isReconnect = everOpened_;
      everOpened_ = true;
      state_ = FramedConnectionState::Open;
      reconnectAttempts_ = 0;
      lastActivityMs_ = nowMs;
      lastPingSentMs_ = nowMs;
      awaitingPong_ = false;
      if (isReconnect) {
        Frame resumeFrame;
        resumeFrame.type = FrameType::Resume;
        resumeFrame.sequence = lastReceivedSeq_;
        resumeFrame.payload =
            EncodeResumePayload(ResumePayload{config_.sessionToken, lastReceivedSeq_});
        sendRawFrame(resumeFrame);
      } else {
        emitEvent(FramedConnectionEvent{FramedConnectionEvent::Kind::Opened});
      }
      return;
    }
    case WebSocketEvent::Kind::Message: {
      auto decoded = DecodeFrame(event.data, config_.limits);
      if (!decoded.has_value()) {
        emitEvent(FramedConnectionEvent{
            FramedConnectionEvent::Kind::Error, 0, {}, 0, {}, decoded.error()});
        return;
      }
      handleIncomingFrame(std::move(*decoded), nowMs);
      return;
    }
    case WebSocketEvent::Kind::Pong: {
      lastActivityMs_ = nowMs;
      return;
    }
    case WebSocketEvent::Kind::Closed: {
      if (intentionalClose_ || event.closeCode == 1000u) {
        transport_.reset();
        state_ = FramedConnectionState::Closed;
        emitEvent(FramedConnectionEvent{FramedConnectionEvent::Kind::Closed,
                                        0,
                                        {},
                                        event.closeCode,
                                        std::move(event.reason),
                                        {}});
      } else {
        beginReconnect(nowMs, event.reason.empty() ? "transport closed" : event.reason);
      }
      return;
    }
    case WebSocketEvent::Kind::Error: {
      if (everOpened_ && !intentionalClose_) {
        beginReconnect(nowMs, event.error.message);
      } else {
        transport_.reset();
        state_ = FramedConnectionState::Failed;
        emitEvent(FramedConnectionEvent{
            FramedConnectionEvent::Kind::Error, 0, {}, 0, {}, std::move(event.error)});
      }
      return;
    }
  }
}

void FramedConnection::tick(std::uint64_t nowMs) {
  lastTickMs_ = nowMs;
  if (state_ == FramedConnectionState::Reconnecting) {
    if (!transport_ && nowMs >= nextReconnectMs_) {
      (void)openTransport(nowMs);
    }
  }

  if (transport_) {
    transport_->poll();
    while (auto event = transport_->nextEvent()) {
      handleTransportEvent(std::move(*event), nowMs);
      if (!transport_) {
        break;
      }
    }
  }

  if (state_ != FramedConnectionState::Open) {
    return;
  }

  if (config_.retransmitIntervalMs > 0) {
    for (PendingOutgoing& pending : unackedOutgoing_) {
      if (nowMs >= pending.lastSentMs &&
          (nowMs - pending.lastSentMs) >= config_.retransmitIntervalMs) {
        if (transport_) {
          (void)transport_->sendBinary(pending.wireBytes);
        }
        pending.lastSentMs = nowMs;
      }
    }
  }

  if (awaitingPong_ && config_.pongTimeoutMs > 0 && nowMs >= lastPingSentMs_ &&
      (nowMs - lastPingSentMs_) >= config_.pongTimeoutMs) {
    beginReconnect(nowMs, "pong timeout");
    return;
  }

  if (!awaitingPong_ && config_.pingIntervalMs > 0 && nowMs >= lastPingSentMs_ &&
      (nowMs - lastPingSentMs_) >= config_.pingIntervalMs) {
    ++pendingPingSeq_;
    Frame ping;
    ping.type = FrameType::Ping;
    ping.sequence = pendingPingSeq_;
    sendRawFrame(ping);
    lastPingSentMs_ = nowMs;
    awaitingPong_ = true;
  }
}

std::optional<FramedConnectionEvent> FramedConnection::nextEvent() {
  if (events_.empty()) {
    return std::nullopt;
  }
  FramedConnectionEvent event = std::move(events_.front());
  events_.pop_front();
  return event;
}

}  // namespace donner::engine
