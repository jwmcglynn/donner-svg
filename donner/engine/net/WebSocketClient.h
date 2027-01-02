#pragma once
/// @file

#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/net/NetError.h"

namespace donner::engine {

/// Connection lifecycle state of a \ref WebSocketClient.
enum class WebSocketState : std::uint8_t {
  Disconnected,
  Connecting,
  Open,
  Closing,
  Closed,
  Failed,
};

/// Prints a human-readable WebSocket state name.
std::ostream& operator<<(std::ostream& os, WebSocketState state);

/// Configuration for opening a WebSocket connection.
struct WebSocketConfig {
  std::string url;                              //!< Target ws:// or wss:// URL.
  std::string origin;                           //!< Optional Origin header (native clients).
  std::string cookie;                           //!< Optional Cookie header (native clients).
  std::vector<std::string> subprotocols;        //!< Optional Sec-WebSocket-Protocol entries.
  std::uint32_t maxMessageBytes = 64u * 1024u;  //!< Hard cap on incoming message bytes.
  std::uint32_t connectTimeoutMs = 5000u;       //!< TCP/handshake connect timeout in ms.
  bool allowNonLoopbackPlaintext = false;  //!< Must be true to allow native ws:// off localhost.
};

/// Event delivered by \ref WebSocketClient::nextEvent.
struct WebSocketEvent {
  /// Event discriminant.
  enum class Kind : std::uint8_t {
    Opened,
    Message,
    Pong,
    Closed,
    Error,
  };

  Kind kind = Kind::Error;         //!< Event category.
  std::vector<std::uint8_t> data;  //!< Binary payload for Message or Pong events.
  std::uint16_t closeCode = 0;     //!< RFC 6455 close status code for Closed events.
  std::string reason;              //!< Optional UTF-8 close reason.
  NetError error;                  //!< Error details for Error events.
};

/// Platform-independent binary WebSocket transport interface.
///
/// Native builds use \ref NativeWebSocketClient over POSIX sockets (plain `ws://` to localhost,
/// because no TLS library is bundled). WebAssembly builds use \ref BrowserWebSocketClient backed
/// by Emscripten's browser WebSocket API (which inherits browser TLS for `wss://`).
class WebSocketClient {
public:
  virtual ~WebSocketClient() = default;

  /// Begins connecting to the endpoint described by @p config.
  /// @param config Target URL, headers, and message limits.
  /// @return Success if the connection attempt started, or a \ref NetError.
  virtual Expected<void, NetError> connect(const WebSocketConfig& config) = 0;

  /// Queues a binary WebSocket message for transmission.
  /// @param payload Binary bytes to send.
  /// @return Success or a \ref NetError if closed, oversized, or full.
  virtual Expected<void, NetError> sendBinary(std::span<const std::uint8_t> payload) = 0;

  /// Sends a WebSocket Ping control frame when supported by the backend.
  /// @param payload Optional ping payload (at most 125 bytes per RFC 6455).
  /// @return Success or a \ref NetError.
  virtual Expected<void, NetError> sendPing(std::span<const std::uint8_t> payload = {}) = 0;

  /// Initiates a clean WebSocket close handshake.
  /// @param code RFC 6455 close code (1000 for normal closure).
  /// @param reason Optional short UTF-8 close reason.
  virtual void close(std::uint16_t code = 1000, std::string_view reason = {}) = 0;

  /// Drives non-blocking socket I/O and queues any resulting events.
  virtual void poll() = 0;

  /// Pops the oldest pending \ref WebSocketEvent, or `std::nullopt` if none is queued.
  virtual std::optional<WebSocketEvent> nextEvent() = 0;

  /// Returns the current connection state.
  [[nodiscard]] virtual WebSocketState state() const = 0;
};

/// Creates the platform-default \ref WebSocketClient implementation.
std::unique_ptr<WebSocketClient> CreateWebSocketClient();

}  // namespace donner::engine
