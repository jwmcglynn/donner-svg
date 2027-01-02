#include "donner/engine/net/WebSocketClient.h"

#ifdef __EMSCRIPTEN__
#include "donner/engine/net/BrowserWebSocketClient.h"
#else
#include "donner/engine/net/NativeWebSocketClient.h"
#endif

namespace donner::engine {

std::ostream& operator<<(std::ostream& os, WebSocketState state) {
  switch (state) {
    case WebSocketState::Disconnected: return os << "Disconnected";
    case WebSocketState::Connecting: return os << "Connecting";
    case WebSocketState::Open: return os << "Open";
    case WebSocketState::Closing: return os << "Closing";
    case WebSocketState::Closed: return os << "Closed";
    case WebSocketState::Failed: return os << "Failed";
  }
  return os << "Unknown";
}

std::unique_ptr<WebSocketClient> CreateWebSocketClient() {
#ifdef __EMSCRIPTEN__
  return std::make_unique<BrowserWebSocketClient>();
#else
  return std::make_unique<NativeWebSocketClient>();
#endif
}

}  // namespace donner::engine
