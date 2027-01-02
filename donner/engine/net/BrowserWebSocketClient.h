#pragma once
/// @file

#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string_view>

#include "donner/engine/net/WebSocketClient.h"

namespace donner::engine {

/// Browser WebSocket client backed by Emscripten's `<emscripten/websocket.h>` API.
///
/// Browser WebSockets automatically use the host page's TLS stack for `wss://` and send
/// same-origin session cookies managed by the browser. On non-Emscripten targets, calling
/// \ref connect returns \ref NetErrorCode::UnsupportedPlatform.
class BrowserWebSocketClient final : public WebSocketClient {
public:
  BrowserWebSocketClient();
  ~BrowserWebSocketClient() override;

  BrowserWebSocketClient(const BrowserWebSocketClient&) = delete;
  BrowserWebSocketClient& operator=(const BrowserWebSocketClient&) = delete;

  Expected<void, NetError> connect(const WebSocketConfig& config) override;
  Expected<void, NetError> sendBinary(std::span<const std::uint8_t> payload) override;
  Expected<void, NetError> sendPing(std::span<const std::uint8_t> payload = {}) override;
  void close(std::uint16_t code = 1000, std::string_view reason = {}) override;
  void poll() override;
  std::optional<WebSocketEvent> nextEvent() override;
  [[nodiscard]] WebSocketState state() const override { return state_; }

private:
#ifdef __EMSCRIPTEN__
  void onOpen();
  void onMessage(std::span<const std::uint8_t> bytes, bool isText);
  void onClose(std::uint16_t code, std::string_view reason);
  void onError();

  int handle_ = 0;
#endif

  WebSocketState state_ = WebSocketState::Disconnected;
  WebSocketConfig config_;
  std::deque<WebSocketEvent> events_;
};

}  // namespace donner::engine
