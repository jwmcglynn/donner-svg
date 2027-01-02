#include "donner/engine/net/NativeWebSocketClient.h"

#include <arpa/inet.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "donner/base/tests/StallGuard.h"
#include "donner/engine/net/BrowserWebSocketClient.h"

namespace donner::engine {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;

bool SendAll(int fd, const void* data, std::size_t len) {
  const auto* ptr = static_cast<const std::uint8_t*>(data);
  std::size_t sent = 0;
  while (sent < len) {
    const ssize_t n = ::send(fd, ptr + sent, len - sent, 0);
    if (n <= 0) {
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

bool RecvExact(int fd, std::uint8_t* out, std::size_t len) {
  std::size_t got = 0;
  while (got < len) {
    const ssize_t n = ::recv(fd, out + got, len - got, 0);
    if (n <= 0) {
      return false;
    }
    got += static_cast<std::size_t>(n);
  }
  return true;
}

bool SendServerFrame(int fd, bool fin, std::uint8_t opcode, std::span<const std::uint8_t> payload) {
  std::vector<std::uint8_t> raw;
  raw.push_back(static_cast<std::uint8_t>((fin ? 0x80u : 0x00u) | (opcode & 0x0Fu)));
  if (payload.size() < 126u) {
    raw.push_back(static_cast<std::uint8_t>(payload.size()));
  } else if (payload.size() <= 0xFFFFu) {
    raw.push_back(126u);
    raw.push_back(static_cast<std::uint8_t>((payload.size() >> 8u) & 0xFFu));
    raw.push_back(static_cast<std::uint8_t>(payload.size() & 0xFFu));
  } else {
    raw.push_back(127u);
    const std::uint64_t len64 = static_cast<std::uint64_t>(payload.size());
    for (int shift = 56; shift >= 0; shift -= 8) {
      raw.push_back(static_cast<std::uint8_t>((len64 >> static_cast<unsigned>(shift)) & 0xFFu));
    }
  }
  raw.insert(raw.end(), payload.begin(), payload.end());
  return SendAll(fd, raw.data(), raw.size());
}

struct ServerReadFrame {
  std::uint8_t opcode = 0;
  std::vector<std::uint8_t> payload;
};

std::optional<ServerReadFrame> ReadMaskedClientFrame(int fd) {
  std::uint8_t header[2];
  if (!RecvExact(fd, header, 2)) {
    return std::nullopt;
  }
  if ((header[1] & 0x80u) == 0) {
    return std::nullopt;
  }
  std::size_t payloadLen = header[1] & 0x7Fu;
  if (payloadLen == 126u) {
    std::uint8_t ext[2];
    if (!RecvExact(fd, ext, 2)) {
      return std::nullopt;
    }
    payloadLen = (static_cast<std::size_t>(ext[0]) << 8u) | ext[1];
  } else if (payloadLen == 127u) {
    std::uint8_t ext[8];
    if (!RecvExact(fd, ext, 8)) {
      return std::nullopt;
    }
    payloadLen = 0;
    for (int i = 0; i < 8; ++i) {
      payloadLen = (payloadLen << 8u) | ext[i];
    }
  }
  std::uint8_t mask[4];
  if (!RecvExact(fd, mask, 4)) {
    return std::nullopt;
  }
  ServerReadFrame frame;
  frame.opcode = static_cast<std::uint8_t>(header[0] & 0x0Fu);
  frame.payload.resize(payloadLen);
  if (payloadLen > 0 && !RecvExact(fd, frame.payload.data(), payloadLen)) {
    return std::nullopt;
  }
  for (std::size_t i = 0; i < payloadLen; ++i) {
    frame.payload[i] ^= mask[i & 3u];
  }
  return frame;
}

class LocalLoopbackWsServer {
public:
  enum class Mode {
    Echo,
    SendFragmented,
    RejectForbidden,
    SendOversizedFrame,
  };

  explicit LocalLoopbackWsServer(Mode mode) : mode_(mode) {
    listenFd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    ::setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    ::bind(listenFd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    ::listen(listenFd_, 4);

    socklen_t len = sizeof(addr);
    ::getsockname(listenFd_, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);

    thread_ = std::thread([this]() { run(); });
  }

  ~LocalLoopbackWsServer() {
    ::shutdown(listenFd_, SHUT_RDWR);
    ::close(listenFd_);
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  std::uint16_t port() const { return port_; }

  std::string capturedRequest() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return capturedRequest_;
  }

private:
  void run() {
    const int clientFd = ::accept(listenFd_, nullptr, nullptr);
    if (clientFd < 0) {
      return;
    }

    std::string req;
    char buf[1024];
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 8192u) {
      const ssize_t n = ::recv(clientFd, buf, sizeof(buf), 0);
      if (n <= 0) {
        ::close(clientFd);
        return;
      }
      req.append(buf, static_cast<std::size_t>(n));
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      capturedRequest_ = req;
    }

    if (mode_ == Mode::RejectForbidden) {
      const std::string resp = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n";
      SendAll(clientFd, resp.data(), resp.size());
      ::close(clientFd);
      return;
    }

    const std::string keyHeader = "Sec-WebSocket-Key: ";
    const std::size_t keyPos = req.find(keyHeader);
    if (keyPos == std::string::npos) {
      ::close(clientFd);
      return;
    }
    const std::size_t keyEnd = req.find("\r\n", keyPos);
    const std::string clientKey =
        req.substr(keyPos + keyHeader.size(), keyEnd - (keyPos + keyHeader.size()));
    const std::string acceptKey = ComputeWebSocketAcceptKey(clientKey);

    const std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " +
        acceptKey + "\r\n\r\n";
    if (!SendAll(clientFd, resp.data(), resp.size())) {
      ::close(clientFd);
      return;
    }

    if (mode_ == Mode::SendFragmented) {
      const std::vector<std::uint8_t> part1 = {10u, 20u};
      const std::vector<std::uint8_t> part2 = {30u, 40u};
      SendServerFrame(clientFd, false, 0x2u, part1);
      SendServerFrame(clientFd, true, 0x0u, part2);
      const std::vector<std::uint8_t> closePayload = {0x03u, 0xE8u};
      SendServerFrame(clientFd, true, 0x8u, closePayload);
      ::close(clientFd);
      return;
    }

    if (mode_ == Mode::SendOversizedFrame) {
      const std::vector<std::uint8_t> huge(512u, 0xABu);
      SendServerFrame(clientFd, true, 0x2u, huge);
      ::close(clientFd);
      return;
    }

    while (auto frame = ReadMaskedClientFrame(clientFd)) {
      if (frame->opcode == 0x8u) {
        SendServerFrame(clientFd, true, 0x8u, frame->payload);
        break;
      }
      if (frame->opcode == 0x9u) {
        SendServerFrame(clientFd, true, 0xAu, frame->payload);
        continue;
      }
      if (frame->opcode == 0x2u) {
        SendServerFrame(clientFd, true, 0x2u, frame->payload);
      }
    }
    ::close(clientFd);
  }

  Mode mode_;
  int listenFd_ = -1;
  std::uint16_t port_ = 0;
  std::thread thread_;
  mutable std::mutex mutex_;
  std::string capturedRequest_;
};

TEST(NativeWebSocketClientTests, Rfc6455AcceptKeyVector) {
  EXPECT_EQ(ComputeWebSocketAcceptKey("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

TEST(NativeWebSocketClientTests, UrlParsing) {
  const auto wsLocal = ParseWebSocketUrl("ws://127.0.0.1:8080/ws?room=ABC123");
  ASSERT_TRUE(wsLocal.has_value()) << wsLocal.error();
  EXPECT_FALSE(wsLocal->secure);
  EXPECT_EQ(wsLocal->host, "127.0.0.1");
  EXPECT_EQ(wsLocal->port, 8080u);
  EXPECT_EQ(wsLocal->target, "/ws?room=ABC123");
  EXPECT_TRUE(wsLocal->isLoopback);

  const auto ipv6 = ParseWebSocketUrl("ws://[::1]:9000/ws");
  ASSERT_TRUE(ipv6.has_value()) << ipv6.error();
  EXPECT_EQ(ipv6->host, "::1");
  EXPECT_EQ(ipv6->port, 9000u);
  EXPECT_TRUE(ipv6->isLoopback);

  const auto wssRemote = ParseWebSocketUrl("wss://example.com/ws");
  ASSERT_TRUE(wssRemote.has_value()) << wssRemote.error();
  EXPECT_TRUE(wssRemote->secure);
  EXPECT_EQ(wssRemote->port, 443u);
  EXPECT_FALSE(wssRemote->isLoopback);

  EXPECT_FALSE(ParseWebSocketUrl("http://127.0.0.1:8080/ws").has_value());
  EXPECT_FALSE(ParseWebSocketUrl("ws://127.0.0.1:99999/ws").has_value());
  EXPECT_FALSE(ParseWebSocketUrl("ws://127.0.0.1/ws\r\nX-Bad: 1").has_value());
}

TEST(NativeWebSocketClientTests, RejectsTlsAndNonLoopbackPlaintextByDefault) {
  NativeWebSocketClient client;

  WebSocketConfig wssConfig;
  wssConfig.url = "wss://127.0.0.1:8443/ws";
  const auto wssRes = client.connect(wssConfig);
  ASSERT_FALSE(wssRes.has_value());
  EXPECT_EQ(wssRes.error().code, NetErrorCode::TlsNotSupported);

  WebSocketConfig remotePlainConfig;
  remotePlainConfig.url = "ws://example.com:8080/ws";
  const auto remoteRes = client.connect(remotePlainConfig);
  ASSERT_FALSE(remoteRes.has_value());
  EXPECT_EQ(remoteRes.error().code, NetErrorCode::TlsNotSupported);

  WebSocketConfig injectionConfig;
  injectionConfig.url = "ws://127.0.0.1:8080/ws";
  injectionConfig.origin = "http://localhost\r\nX-Evil: true";
  const auto injRes = client.connect(injectionConfig);
  ASSERT_FALSE(injRes.has_value());
  EXPECT_EQ(injRes.error().code, NetErrorCode::InvalidArgument);
}

TEST(NativeWebSocketClientTests, EchoPingHeadersAndCloseOverLoopback) {
  LocalLoopbackWsServer server(LocalLoopbackWsServer::Mode::Echo);

  auto client = CreateWebSocketClient();
  WebSocketConfig config;
  config.url = "ws://127.0.0.1:" + std::to_string(server.port()) + "/ws?room=ABCD12";
  config.origin = "http://127.0.0.1:" + std::to_string(server.port());
  config.cookie = "relay_session=test_token";
  ASSERT_TRUE(client->connect(config).has_value());

  std::optional<WebSocketEvent> openEvent;
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    client->poll();
    if (auto ev = client->nextEvent()) {
      openEvent = std::move(*ev);
      return true;
    }
    return false;
  }));
  ASSERT_EQ(openEvent->kind, WebSocketEvent::Kind::Opened);
  EXPECT_NE(server.capturedRequest().find("Origin: http://127.0.0.1:"), std::string::npos);
  EXPECT_NE(server.capturedRequest().find("Cookie: relay_session=test_token"), std::string::npos);

  const std::vector<std::uint8_t> msg = {1u, 2u, 3u, 4u, 5u};
  ASSERT_TRUE(client->sendBinary(msg).has_value());

  std::optional<WebSocketEvent> msgEvent;
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    client->poll();
    if (auto ev = client->nextEvent()) {
      msgEvent = std::move(*ev);
      return true;
    }
    return false;
  }));
  ASSERT_EQ(msgEvent->kind, WebSocketEvent::Kind::Message);
  EXPECT_THAT(msgEvent->data, ElementsAre(1u, 2u, 3u, 4u, 5u));

  const std::vector<std::uint8_t> pingPayload = {9u, 8u};
  ASSERT_TRUE(client->sendPing(pingPayload).has_value());
  std::optional<WebSocketEvent> pongEvent;
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    client->poll();
    if (auto ev = client->nextEvent()) {
      pongEvent = std::move(*ev);
      return true;
    }
    return false;
  }));
  ASSERT_EQ(pongEvent->kind, WebSocketEvent::Kind::Pong);
  EXPECT_THAT(pongEvent->data, ElementsAre(9u, 8u));

  client->close(1000u, "done");
  std::optional<WebSocketEvent> closeEvent;
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    client->poll();
    if (auto ev = client->nextEvent()) {
      closeEvent = std::move(*ev);
      return true;
    }
    return false;
  }));
  EXPECT_EQ(closeEvent->kind, WebSocketEvent::Kind::Closed);
  EXPECT_EQ(closeEvent->closeCode, 1000u);
}

TEST(NativeWebSocketClientTests, ReassemblesFragmentedServerMessage) {
  LocalLoopbackWsServer server(LocalLoopbackWsServer::Mode::SendFragmented);

  NativeWebSocketClient client;
  WebSocketConfig config;
  config.url = "ws://127.0.0.1:" + std::to_string(server.port()) + "/ws";
  ASSERT_TRUE(client.connect(config).has_value());

  std::vector<WebSocketEvent> events;
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    client.poll();
    while (auto ev = client.nextEvent()) {
      events.push_back(std::move(*ev));
    }
    return events.size() >= 3u;
  }));

  EXPECT_EQ(events[0].kind, WebSocketEvent::Kind::Opened);
  EXPECT_EQ(events[1].kind, WebSocketEvent::Kind::Message);
  EXPECT_THAT(events[1].data, ElementsAre(10u, 20u, 30u, 40u));
  EXPECT_EQ(events[2].kind, WebSocketEvent::Kind::Closed);
}

TEST(NativeWebSocketClientTests, ReportsForbiddenUpgradeAndOversizedFrame) {
  {
    LocalLoopbackWsServer server(LocalLoopbackWsServer::Mode::RejectForbidden);
    NativeWebSocketClient client;
    WebSocketConfig config;
    config.url = "ws://127.0.0.1:" + std::to_string(server.port()) + "/ws";
    ASSERT_TRUE(client.connect(config).has_value());

    std::optional<WebSocketEvent> errEvent;
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      client.poll();
      if (auto ev = client.nextEvent()) {
        errEvent = std::move(*ev);
        return true;
      }
      return false;
    }));
    ASSERT_EQ(errEvent->kind, WebSocketEvent::Kind::Error);
    EXPECT_THAT(errEvent->error.code, Eq(NetErrorCode::NotAuthorized));
  }

  {
    LocalLoopbackWsServer server(LocalLoopbackWsServer::Mode::SendOversizedFrame);
    NativeWebSocketClient client;
    WebSocketConfig config;
    config.url = "ws://127.0.0.1:" + std::to_string(server.port()) + "/ws";
    config.maxMessageBytes = 128u;
    ASSERT_TRUE(client.connect(config).has_value());

    std::vector<WebSocketEvent> events;
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      client.poll();
      while (auto ev = client.nextEvent()) {
        events.push_back(std::move(*ev));
      }
      return events.size() >= 2u;
    }));
    EXPECT_EQ(events[0].kind, WebSocketEvent::Kind::Opened);
    EXPECT_EQ(events[1].kind, WebSocketEvent::Kind::Error);
    EXPECT_EQ(events[1].error.code, NetErrorCode::MessageTooLarge);
  }
}

TEST(BrowserWebSocketClientTests, ReturnsUnsupportedOnNativeHost) {
  BrowserWebSocketClient browser;
  WebSocketConfig config;
  config.url = "wss://example.com/ws";
  const auto res = browser.connect(config);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, NetErrorCode::UnsupportedPlatform);
}

}  // namespace
}  // namespace donner::engine
