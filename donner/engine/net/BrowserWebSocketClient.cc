#include "donner/engine/net/BrowserWebSocketClient.h"

#ifdef __EMSCRIPTEN__
#include <emscripten/websocket.h>
#endif

namespace donner::engine {

namespace {

#ifdef __EMSCRIPTEN__
constexpr std::size_t kMaxQueuedBrowserEvents = 256;
#endif

}  // namespace

BrowserWebSocketClient::BrowserWebSocketClient() = default;

BrowserWebSocketClient::~BrowserWebSocketClient() {
#ifdef __EMSCRIPTEN__
  if (handle_ > 0) {
    emscripten_websocket_close(handle_, 1000, "destroyed");
    emscripten_websocket_delete(handle_);
    handle_ = 0;
  }
#endif
}

Expected<void, NetError> BrowserWebSocketClient::connect(const WebSocketConfig& config) {
#ifdef __EMSCRIPTEN__
  if (!emscripten_websocket_is_supported()) {
    return Unexpected(
        MakeNetError(NetErrorCode::UnsupportedPlatform, "Browser WebSocket API is not supported"));
  }
  if (config.url.empty()) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "WebSocket URL is empty"));
  }
  if (handle_ > 0) {
    emscripten_websocket_close(handle_, 1000, "reconnect");
    emscripten_websocket_delete(handle_);
    handle_ = 0;
  }

  config_ = config;
  events_.clear();

  EmscriptenWebSocketCreateAttributes attrs;
  emscripten_websocket_init_create_attributes(&attrs);
  attrs.url = config_.url.c_str();
  attrs.protocols = nullptr;
  attrs.createOnMainThread = EM_TRUE;

  handle_ = emscripten_websocket_new(&attrs);
  if (handle_ <= 0) {
    state_ = WebSocketState::Failed;
    return Unexpected(MakeNetError(NetErrorCode::ConnectFailed, "Failed to create WebSocket"));
  }

  state_ = WebSocketState::Connecting;

  emscripten_websocket_set_onopen_callback(
      handle_, this, [](int, const EmscriptenWebSocketOpenEvent*, void* userData) -> EM_BOOL {
        static_cast<BrowserWebSocketClient*>(userData)->onOpen();
        return EM_TRUE;
      });
  emscripten_websocket_set_onmessage_callback(
      handle_, this,
      [](int, const EmscriptenWebSocketMessageEvent* event, void* userData) -> EM_BOOL {
        const auto* data = reinterpret_cast<const std::uint8_t*>(event->data);
        static_cast<BrowserWebSocketClient*>(userData)->onMessage(
            std::span<const std::uint8_t>(data, event->numBytes), event->isText != 0);
        return EM_TRUE;
      });
  emscripten_websocket_set_onclose_callback(
      handle_, this,
      [](int, const EmscriptenWebSocketCloseEvent* event, void* userData) -> EM_BOOL {
        static_cast<BrowserWebSocketClient*>(userData)->onClose(event->code, event->reason);
        return EM_TRUE;
      });
  emscripten_websocket_set_onerror_callback(
      handle_, this, [](int, const EmscriptenWebSocketErrorEvent*, void* userData) -> EM_BOOL {
        static_cast<BrowserWebSocketClient*>(userData)->onError();
        return EM_TRUE;
      });

  return {};
#else
  (void)config;
  return Unexpected(MakeNetError(NetErrorCode::UnsupportedPlatform,
                                 "BrowserWebSocketClient requires Emscripten"));
#endif
}

Expected<void, NetError> BrowserWebSocketClient::sendBinary(std::span<const std::uint8_t> payload) {
#ifdef __EMSCRIPTEN__
  if (state_ != WebSocketState::Open || handle_ <= 0) {
    return Unexpected(MakeNetError(NetErrorCode::Disconnected, "WebSocket is not open"));
  }
  if (payload.size() > config_.maxMessageBytes) {
    return Unexpected(MakeNetError(NetErrorCode::MessageTooLarge, "Outgoing message exceeds cap"));
  }
  const EMSCRIPTEN_RESULT rc =
      emscripten_websocket_send_binary(handle_, const_cast<std::uint8_t*>(payload.data()),
                                       static_cast<std::uint32_t>(payload.size()));
  if (rc != EMSCRIPTEN_RESULT_SUCCESS) {
    return Unexpected(
        MakeNetError(NetErrorCode::IoError, "emscripten_websocket_send_binary failed"));
  }
  return {};
#else
  (void)payload;
  return Unexpected(MakeNetError(NetErrorCode::UnsupportedPlatform,
                                 "BrowserWebSocketClient requires Emscripten"));
#endif
}

Expected<void, NetError> BrowserWebSocketClient::sendPing(std::span<const std::uint8_t> payload) {
  (void)payload;
  // SPEC: WHATWG WebSocket API does not expose raw Ping control frames; FramedConnection uses
  // application-level Ping frames over binary messages in browser builds.
  return Unexpected(MakeNetError(NetErrorCode::UnsupportedPlatform,
                                 "Browser WebSocket does not expose control Ping frames"));
}

void BrowserWebSocketClient::close(std::uint16_t code, std::string_view reason) {
#ifdef __EMSCRIPTEN__
  if (handle_ > 0 && (state_ == WebSocketState::Connecting || state_ == WebSocketState::Open)) {
    state_ = WebSocketState::Closing;
    std::string reasonStr(reason);
    emscripten_websocket_close(handle_, code, reasonStr.c_str());
  }
#else
  (void)code;
  (void)reason;
#endif
}

void BrowserWebSocketClient::poll() {}

std::optional<WebSocketEvent> BrowserWebSocketClient::nextEvent() {
  if (events_.empty()) {
    return std::nullopt;
  }
  WebSocketEvent event = std::move(events_.front());
  events_.pop_front();
  return event;
}

#ifdef __EMSCRIPTEN__
void BrowserWebSocketClient::onOpen() {
  state_ = WebSocketState::Open;
  if (events_.size() < kMaxQueuedBrowserEvents) {
    events_.push_back(WebSocketEvent{WebSocketEvent::Kind::Opened});
  }
}

void BrowserWebSocketClient::onMessage(std::span<const std::uint8_t> bytes, bool isText) {
  if (isText) {
    onError();
    close(1003, "binary required");
    return;
  }
  // INVARIANT: Drop and close if incoming message exceeds maxMessageBytes before allocating.
  if (bytes.size() > config_.maxMessageBytes) {
    if (events_.size() < kMaxQueuedBrowserEvents) {
      events_.push_back(WebSocketEvent{
          WebSocketEvent::Kind::Error,
          {},
          0,
          {},
          MakeNetError(NetErrorCode::MessageTooLarge, "Incoming browser WS message too large"),
      });
    }
    close(1009, "message too large");
    return;
  }
  if (events_.size() < kMaxQueuedBrowserEvents) {
    WebSocketEvent event;
    event.kind = WebSocketEvent::Kind::Message;
    event.data.assign(bytes.begin(), bytes.end());
    events_.push_back(std::move(event));
  }
}

void BrowserWebSocketClient::onClose(std::uint16_t code, std::string_view reason) {
  state_ = WebSocketState::Closed;
  if (events_.size() < kMaxQueuedBrowserEvents) {
    WebSocketEvent event;
    event.kind = WebSocketEvent::Kind::Closed;
    event.closeCode = code;
    event.reason = std::string(reason);
    events_.push_back(std::move(event));
  }
}

void BrowserWebSocketClient::onError() {
  state_ = WebSocketState::Failed;
  if (events_.size() < kMaxQueuedBrowserEvents) {
    events_.push_back(WebSocketEvent{
        WebSocketEvent::Kind::Error,
        {},
        0,
        {},
        MakeNetError(NetErrorCode::IoError, "Browser WebSocket error"),
    });
  }
}
#endif

}  // namespace donner::engine
