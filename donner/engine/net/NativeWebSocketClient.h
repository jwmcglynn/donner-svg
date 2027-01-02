#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/engine/net/WebSocketClient.h"

namespace donner::engine {

/// Parsed components of a `ws://` or `wss://` URL.
struct ParsedWebSocketUrl {
  bool secure = false;      //!< True for `wss://`, false for `ws://`.
  std::string host;         //!< Hostname or IP literal (without IPv6 brackets).
  std::uint16_t port = 0;   //!< TCP port (defaults to 80 or 443).
  std::string target;       //!< Request target path and optional query string.
  bool isLoopback = false;  //!< True for localhost, 127.0.0.1, or ::1.

  /// Equality comparison for tests.
  bool operator==(const ParsedWebSocketUrl& other) const = default;
};

/// Parses and validates a WebSocket URL.
/// @param url URL string to parse.
/// @return Parsed URL components or a \ref NetError.
Expected<ParsedWebSocketUrl, NetError> ParseWebSocketUrl(std::string_view url);

/// Computes the RFC 6455 `Sec-WebSocket-Accept` value for a client handshake key.
/// @param clientKey Base64-encoded 16-byte nonce from `Sec-WebSocket-Key`.
/// @return Base64-encoded SHA-1 digest of `clientKey + GUID`.
std::string ComputeWebSocketAcceptKey(std::string_view clientKey);

/// Minimal RFC 6455 binary WebSocket client over non-blocking POSIX TCP sockets.
///
/// No TLS library is bundled in Donner, so `wss://` URLs return \ref NetErrorCode::TlsNotSupported.
/// Plain `ws://` is restricted to loopback addresses (`localhost`, `127.0.0.1`, `::1`) unless
/// \ref WebSocketConfig::allowNonLoopbackPlaintext is explicitly set.
class NativeWebSocketClient final : public WebSocketClient {
public:
  NativeWebSocketClient();
  ~NativeWebSocketClient() override;

  NativeWebSocketClient(const NativeWebSocketClient&) = delete;
  NativeWebSocketClient& operator=(const NativeWebSocketClient&) = delete;

  Expected<void, NetError> connect(const WebSocketConfig& config) override;
  Expected<void, NetError> sendBinary(std::span<const std::uint8_t> payload) override;
  Expected<void, NetError> sendPing(std::span<const std::uint8_t> payload = {}) override;
  void close(std::uint16_t code = 1000, std::string_view reason = {}) override;
  void poll() override;
  std::optional<WebSocketEvent> nextEvent() override;
  [[nodiscard]] WebSocketState state() const override { return state_; }

private:
  void resetSocket();
  void failWith(NetErrorCode code, std::string_view message);
  Expected<void, NetError> queueClientFrame(std::uint8_t opcode,
                                            std::span<const std::uint8_t> payload);
  void flushWrites();
  bool readAvailable();
  void processHandshakeBuffer();
  void processFrameBuffer();
  void handleCompleteControlFrame(std::uint8_t opcode, std::span<const std::uint8_t> payload);

  int socketFd_ = -1;
  bool tcpConnected_ = false;
  bool handshakeSent_ = false;
  WebSocketState state_ = WebSocketState::Disconnected;
  WebSocketConfig config_;
  std::string expectedAcceptKey_;
  std::vector<std::uint8_t> readBuffer_;
  std::vector<std::uint8_t> writeBuffer_;
  std::size_t writeOffset_ = 0;
  bool fragmentActive_ = false;
  std::uint8_t fragmentOpcode_ = 0;
  std::vector<std::uint8_t> fragmentBuffer_;
  std::deque<WebSocketEvent> events_;
};

}  // namespace donner::engine
