#include <arpa/inet.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/tests/StallGuard.h"
#include "donner/engine/net/NativeWebSocketClient.h"
#include "donner/engine/net/Session.h"

namespace donner::engine {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

std::uint64_t NowMonotonicMs() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
}

std::uint16_t ReserveLoopbackPort() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  int opt = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
  socklen_t len = sizeof(addr);
  ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
  const std::uint16_t port = ntohs(addr.sin_port);
  ::close(fd);
  return port;
}

std::optional<std::string> SendHttpRequest(std::uint16_t port, std::string_view request) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return std::nullopt;
  }
  timeval tv{};
  tv.tv_sec = 5;
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    ::close(fd);
    return std::nullopt;
  }

  std::size_t sent = 0;
  while (sent < request.size()) {
    const ssize_t n = ::send(fd, request.data() + sent, request.size() - sent, 0);
    if (n <= 0) {
      ::close(fd);
      return std::nullopt;
    }
    sent += static_cast<std::size_t>(n);
  }

  std::string response;
  char buf[2048];
  while (true) {
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) {
      break;
    }
    response.append(buf, static_cast<std::size_t>(n));
  }
  ::close(fd);
  return response;
}

std::optional<std::string> ExtractHeaderValue(std::string_view response,
                                              std::string_view headerName) {
  std::size_t pos = 0;
  while (pos < response.size()) {
    const std::size_t lineEnd = response.find("\r\n", pos);
    const std::string_view line = lineEnd == std::string_view::npos
                                      ? response.substr(pos)
                                      : response.substr(pos, lineEnd - pos);
    if (line.empty()) {
      break;
    }
    const std::size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
      std::string_view name = line.substr(0, colon);
      if (name.size() == headerName.size()) {
        bool match = true;
        for (std::size_t i = 0; i < name.size(); ++i) {
          if (std::tolower(static_cast<unsigned char>(name[i])) !=
              std::tolower(static_cast<unsigned char>(headerName[i]))) {
            match = false;
            break;
          }
        }
        if (match) {
          std::string_view val = line.substr(colon + 1);
          while (!val.empty() && val.front() == ' ') {
            val.remove_prefix(1);
          }
          return std::string(val);
        }
      }
    }
    if (lineEnd == std::string_view::npos) {
      break;
    }
    pos = lineEnd + 2u;
  }
  return std::nullopt;
}

std::string RunHashPassword(const std::string& relayBin, const std::string& password) {
  int inPipe[2];
  int outPipe[2];
  if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0) {
    return {};
  }
  const pid_t pid = ::fork();
  if (pid == 0) {
    ::dup2(inPipe[0], STDIN_FILENO);
    ::dup2(outPipe[1], STDOUT_FILENO);
    ::close(inPipe[0]);
    ::close(inPipe[1]);
    ::close(outPipe[0]);
    ::close(outPipe[1]);
    ::execl(relayBin.c_str(), relayBin.c_str(), "--hash-password", nullptr);
    ::_exit(127);
  }
  ::close(inPipe[0]);
  ::close(outPipe[1]);
  (void)::write(inPipe[1], password.data(), password.size());
  ::close(inPipe[1]);

  std::string out;
  char buf[256];
  while (true) {
    const ssize_t n = ::read(outPipe[0], buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    out.append(buf, static_cast<std::size_t>(n));
  }
  ::close(outPipe[0]);
  int status = 0;
  ::waitpid(pid, &status, 0);
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
    out.pop_back();
  }
  return out;
}

struct RelayProcessConfig {
  std::uint32_t maxMessageBytes = 4096u;
  std::uint32_t maxClientQueueBytes = 16384u;
  std::uint32_t maxTotalQueuedBytes = 65536u;
  std::uint32_t maxMessagesPerSec = 5000u;
  std::uint32_t rateBurst = 10000u;
};

class ScopedRelayProcess {
public:
  bool start(const std::string& relayBin, const RelayProcessConfig& cfg = {}) {
    listenPort_ = ReserveLoopbackPort();
    healthPort_ = ReserveLoopbackPort();
    origin_ = "http://127.0.0.1:" + std::to_string(listenPort_);
    password_ = "integration-secret-pass";

    const char* tmpEnv = std::getenv("TEST_TMPDIR");
    const std::filesystem::path baseDir = (tmpEnv != nullptr && tmpEnv[0] != '\0')
                                              ? std::filesystem::path(tmpEnv)
                                              : std::filesystem::temp_directory_path();
    workDir_ = baseDir / ("donner_relay_e2e_" + std::to_string(::getpid()) + "_" +
                          std::to_string(listenPort_));
    const std::filesystem::path staticDir = workDir_ / "static";
    std::filesystem::create_directories(staticDir);

    {
      std::ofstream idx(staticDir / "index.html");
      idx << "<!doctype html><html><body>ready</body></html>\n";
    }
    const std::string phc = RunHashPassword(relayBin, password_);
    if (phc.empty()) {
      return false;
    }
    const std::filesystem::path hashPath = workDir_ / "password.hash";
    {
      std::ofstream hf(hashPath);
      hf << phc << "\n";
    }
    const std::filesystem::path confPath = workDir_ / "relay.conf";
    {
      std::ofstream cf(confPath);
      cf << "listen_addr = 127.0.0.1:" << listenPort_ << "\n"
         << "health_addr = 127.0.0.1:" << healthPort_ << "\n"
         << "public_origin = " << origin_ << "\n"
         << "static_dir = " << staticDir.string() << "\n"
         << "password_hash_file = " << hashPath.string() << "\n"
         << "cookie_secure = true\n"
         << "session_ttl_secs = 3600\n"
         << "max_connections = 64\n"
         << "max_rooms = 16\n"
         << "max_message_bytes = " << cfg.maxMessageBytes << "\n"
         << "max_messages_per_sec = " << cfg.maxMessagesPerSec << "\n"
         << "rate_burst = " << cfg.rateBurst << "\n"
         << "max_client_queue_bytes = " << cfg.maxClientQueueBytes << "\n"
         << "max_total_queued_bytes = " << cfg.maxTotalQueuedBytes << "\n"
         << "idle_timeout_secs = 30\n"
         << "login_fail_delay_ms = 50\n"
         << "login_backoff_base_ms = 500\n"
         << "login_backoff_max_ms = 2000\n";
    }
    ::chmod(hashPath.c_str(), 0400);
    ::chmod(confPath.c_str(), 0444);

    pid_ = ::fork();
    if (pid_ == 0) {
      const std::string confStr = confPath.string();
      ::execl(relayBin.c_str(), relayBin.c_str(), "--config", confStr.c_str(), nullptr);
      ::_exit(127);
    }
    if (pid_ < 0) {
      return false;
    }

    return donner::tests::WaitUntil([&]() {
      const auto resp =
          SendHttpRequest(healthPort_, "GET /healthz HTTP/1.1\r\nHost: localhost\r\n\r\n");
      return resp.has_value() && resp->starts_with("HTTP/1.1 200 OK");
    });
  }

  ~ScopedRelayProcess() {
    if (pid_ > 0) {
      ::kill(pid_, SIGTERM);
      int status = 0;
      ::waitpid(pid_, &status, 0);
    }
    if (!workDir_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(workDir_, ec);
    }
  }

  std::uint16_t listenPort() const { return listenPort_; }
  const std::string& origin() const { return origin_; }
  const std::string& password() const { return password_; }
  std::string wsUrl() const { return "ws://127.0.0.1:" + std::to_string(listenPort_) + "/ws"; }

  std::pair<std::string, std::string> fetchCsrf() const {
    const auto resp =
        SendHttpRequest(listenPort_, "GET /login HTTP/1.1\r\nHost: localhost\r\n\r\n");
    if (!resp.has_value()) {
      return {};
    }
    const auto setCookie = ExtractHeaderValue(*resp, "Set-Cookie");
    if (!setCookie.has_value()) {
      return {};
    }
    const std::string cookiePair = setCookie->substr(0, setCookie->find(';'));
    const std::string marker = "name=\"csrf_token\" value=\"";
    const std::size_t start = resp->find(marker);
    if (start == std::string::npos) {
      return {};
    }
    const std::size_t tokenStart = start + marker.size();
    const std::size_t tokenEnd = resp->find('"', tokenStart);
    return {cookiePair, resp->substr(tokenStart, tokenEnd - tokenStart)};
  }

  std::string loginForCookie() const {
    const auto [csrfCookie, csrfToken] = fetchCsrf();
    const std::string body = "csrf_token=" + csrfToken + "&password=" + password_;
    const std::string req = "POST /login HTTP/1.1\r\nHost: localhost\r\nOrigin: " + origin_ +
                            "\r\nCookie: " + csrfCookie +
                            "\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                            "Content-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto resp = SendHttpRequest(listenPort_, req);
    if (!resp.has_value() || !resp->starts_with("HTTP/1.1 303 See Other")) {
      return {};
    }
    const auto setCookie = ExtractHeaderValue(*resp, "Set-Cookie");
    if (!setCookie.has_value()) {
      return {};
    }
    EXPECT_THAT(*setCookie, HasSubstr("HttpOnly"));
    EXPECT_THAT(*setCookie, HasSubstr("SameSite=Strict"));
    EXPECT_THAT(*setCookie, HasSubstr("Secure"));
    return setCookie->substr(0, setCookie->find(';'));
  }

private:
  std::uint16_t listenPort_ = 0;
  std::uint16_t healthPort_ = 0;
  std::string origin_;
  std::string password_;
  std::filesystem::path workDir_;
  pid_t pid_ = -1;
};

std::optional<std::string> GetRelayBinaryPath() {
  const char* env = std::getenv("DONNER_NET_RELAY_BIN");
  if (env == nullptr || env[0] == '\0') {
    return std::nullopt;
  }
  return std::string(env);
}

TEST(RelayEndToEndTests, FullTwoPlayerSessionOverRealRelay) {
  const auto relayBin = GetRelayBinaryPath();
  if (!relayBin.has_value()) {
    GTEST_SKIP() << "Set DONNER_NET_RELAY_BIN to run live localhost relay tests";
  }

  ScopedRelayProcess relay;
  ASSERT_TRUE(relay.start(*relayBin));
  const std::string cookie = relay.loginForCookie();
  ASSERT_FALSE(cookie.empty());

  Session host;
  Session guest;

  auto makeCfg = [&](PeerRole role) {
    SessionConfig cfg;
    cfg.roomCode = "LIVE01";
    cfg.role = role;
    cfg.matchSeed = UINT64_C(0x424242);
    cfg.peerTimeoutMs = 15000u;
    cfg.turnTimeoutMs = 15000u;
    cfg.connection.ws.url = relay.wsUrl();
    cfg.connection.ws.origin = relay.origin();
    cfg.connection.ws.cookie = cookie;
    cfg.connection.sessionToken = (role == PeerRole::Host) ? 1u : 2u;
    cfg.connection.retransmitIntervalMs = 50u;
    cfg.connection.pingIntervalMs = 2000u;
    return cfg;
  };

  ASSERT_TRUE(host.join(makeCfg(PeerRole::Host), NowMonotonicMs()).has_value());
  ASSERT_TRUE(guest.join(makeCfg(PeerRole::Guest), NowMonotonicMs()).has_value());

  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    const std::uint64_t now = NowMonotonicMs();
    host.tick(now);
    guest.tick(now);
    return host.peerJoined() && guest.peerJoined();
  }));

  ASSERT_TRUE(host.setReady(true).has_value());
  ASSERT_TRUE(guest.setReady(true).has_value());
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    const std::uint64_t now = NowMonotonicMs();
    host.tick(now);
    guest.tick(now);
    return host.state() == SessionState::Playing && guest.state() == SessionState::Playing;
  }));

  while (host.nextEvent().has_value()) {}
  while (guest.nextEvent().has_value()) {}

  // Turn 1: matching hashes.
  const std::vector<std::uint8_t> t1Input = {1u, 3u, 5u, 7u};
  ASSERT_TRUE(host.submitTurnInput(1u, t1Input).has_value());
  bool guestGotT1 = false;
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    const std::uint64_t now = NowMonotonicMs();
    host.tick(now);
    guest.tick(now);
    while (auto ev = guest.nextEvent()) {
      if (ev->kind == SessionEvent::Kind::TurnInputReceived && ev->turnNumber == 1u) {
        EXPECT_THAT(ev->data, ElementsAre(1u, 3u, 5u, 7u));
        guestGotT1 = true;
      }
    }
    return guestGotT1;
  }));

  ASSERT_TRUE(host.submitTurnStateHash(1u, UINT64_C(0x9999)).has_value());
  ASSERT_TRUE(guest.submitTurnStateHash(1u, UINT64_C(0x9999)).has_value());
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    const std::uint64_t now = NowMonotonicMs();
    host.tick(now);
    guest.tick(now);
    return host.currentTurn() == 2u && guest.currentTurn() == 2u;
  }));

  // Turn 2: diverging hashes reconciled via authoritative full state sync.
  const std::vector<std::uint8_t> t2Input = {9u, 8u};
  const std::vector<std::uint8_t> snapshot = {0xCAu, 0xFEu, 0xBAu, 0xBEu};
  ASSERT_TRUE(guest.submitTurnInput(2u, t2Input).has_value());
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    const std::uint64_t now = NowMonotonicMs();
    host.tick(now);
    guest.tick(now);
    while (auto ev = host.nextEvent()) {
      if (ev->kind == SessionEvent::Kind::TurnInputReceived && ev->turnNumber == 2u) {
        return true;
      }
    }
    return false;
  }));

  ASSERT_TRUE(guest.submitTurnStateHash(2u, UINT64_C(0xAAAA), snapshot).has_value());
  ASSERT_TRUE(host.submitTurnStateHash(2u, UINT64_C(0xBBBB)).has_value());
  bool hostSynced = false;
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    const std::uint64_t now = NowMonotonicMs();
    host.tick(now);
    guest.tick(now);
    while (auto ev = host.nextEvent()) {
      if (ev->kind == SessionEvent::Kind::FullStateReceived && ev->turnNumber == 2u) {
        EXPECT_THAT(ev->data, ElementsAre(0xCAu, 0xFEu, 0xBAu, 0xBEu));
        hostSynced = true;
      }
    }
    return hostSynced && host.currentTurn() == 3u && guest.currentTurn() == 3u;
  }));

  // Chat + clean leave.
  ASSERT_TRUE(host.sendChat("hello over relay").has_value());
  bool gotChat = false;
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    const std::uint64_t now = NowMonotonicMs();
    host.tick(now);
    guest.tick(now);
    while (auto ev = guest.nextEvent()) {
      if (ev->kind == SessionEvent::Kind::ChatReceived && ev->text == "hello over relay") {
        gotChat = true;
      }
    }
    return gotChat;
  }));

  guest.leave("gg");
  ASSERT_TRUE(donner::tests::WaitUntil([&]() {
    const std::uint64_t now = NowMonotonicMs();
    host.tick(now);
    guest.tick(now);
    return host.state() == SessionState::Ended;
  }));
}

TEST(RelayEndToEndTests, WrongPasswordOriginOversizedThirdPlayerAndSlowClient) {
  const auto relayBin = GetRelayBinaryPath();
  if (!relayBin.has_value()) {
    GTEST_SKIP() << "Set DONNER_NET_RELAY_BIN to run live localhost relay tests";
  }

  RelayProcessConfig cfg;
  cfg.maxMessageBytes = 16384u;
  cfg.maxClientQueueBytes = 32768u;
  cfg.maxTotalQueuedBytes = 65536u;
  ScopedRelayProcess relay;
  ASSERT_TRUE(relay.start(*relayBin, cfg));

  // 1. Wrong password -> 401, immediate retry -> 429 slowdown.
  {
    const auto [csrfCookie, csrfToken] = relay.fetchCsrf();
    ASSERT_FALSE(csrfToken.empty());
    const std::string body = "csrf_token=" + csrfToken + "&password=wrong-password";
    const std::string req = "POST /login HTTP/1.1\r\nHost: localhost\r\nOrigin: " + relay.origin() +
                            "\r\nCookie: " + csrfCookie +
                            "\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                            "Content-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto resp1 = SendHttpRequest(relay.listenPort(), req);
    ASSERT_TRUE(resp1.has_value());
    EXPECT_THAT(*resp1, HasSubstr("HTTP/1.1 401 Unauthorized"));

    const auto resp2 = SendHttpRequest(relay.listenPort(), req);
    ASSERT_TRUE(resp2.has_value());
    EXPECT_THAT(*resp2, HasSubstr("HTTP/1.1 429 Too Many Requests"));
  }

  // Fresh relay instance so IP throttle does not block subsequent valid login.
  ScopedRelayProcess relay2;
  ASSERT_TRUE(relay2.start(*relayBin, cfg));
  const std::string cookie = relay2.loginForCookie();
  ASSERT_FALSE(cookie.empty());

  // 2. Wrong Origin -> rejected with NotAuthorized (HTTP 403).
  {
    NativeWebSocketClient badOrigin;
    WebSocketConfig wsCfg;
    wsCfg.url = relay2.wsUrl() + "?room=ORIG01";
    wsCfg.origin = "http://evil.example";
    wsCfg.cookie = cookie;
    ASSERT_TRUE(badOrigin.connect(wsCfg).has_value());
    std::optional<WebSocketEvent> ev;
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      badOrigin.poll();
      ev = badOrigin.nextEvent();
      return ev.has_value();
    }));
    EXPECT_EQ(ev->kind, WebSocketEvent::Kind::Error);
    EXPECT_EQ(ev->error.code, NetErrorCode::NotAuthorized);
  }

  // 3. Third player rejected with RoomFull (HTTP 409).
  {
    WebSocketConfig wsCfg;
    wsCfg.url = relay2.wsUrl() + "?room=FULL03";
    wsCfg.origin = relay2.origin();
    wsCfg.cookie = cookie;

    NativeWebSocketClient p1;
    NativeWebSocketClient p2;
    ASSERT_TRUE(p1.connect(wsCfg).has_value());
    ASSERT_TRUE(p2.connect(wsCfg).has_value());
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      p1.poll();
      p2.poll();
      return p1.state() == WebSocketState::Open && p2.state() == WebSocketState::Open;
    }));

    NativeWebSocketClient p3;
    ASSERT_TRUE(p3.connect(wsCfg).has_value());
    std::optional<WebSocketEvent> ev;
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      p3.poll();
      ev = p3.nextEvent();
      return ev.has_value();
    }));
    EXPECT_EQ(ev->kind, WebSocketEvent::Kind::Error);
    EXPECT_EQ(ev->error.code, NetErrorCode::RoomFull);
  }

  // 4. Oversized message (> 16384 bytes) triggers relay Close 1009.
  {
    WebSocketConfig wsCfg;
    wsCfg.url = relay2.wsUrl() + "?room=SIZE04";
    wsCfg.origin = relay2.origin();
    wsCfg.cookie = cookie;
    wsCfg.maxMessageBytes = 32768u;

    NativeWebSocketClient client;
    ASSERT_TRUE(client.connect(wsCfg).has_value());
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      client.poll();
      return client.state() == WebSocketState::Open;
    }));
    while (client.nextEvent().has_value()) {}

    const std::vector<std::uint8_t> oversized(20000u, 0xEEu);
    ASSERT_TRUE(client.sendBinary(oversized).has_value());
    std::optional<WebSocketEvent> closeEv;
    std::optional<NetError> err;
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      client.poll();
      while (auto ev = client.nextEvent()) {
        if (ev->kind == WebSocketEvent::Kind::Closed) {
          closeEv = std::move(*ev);
          return true;
        }
        if (ev->kind == WebSocketEvent::Kind::Error) {
          err = ev->error;
          return true;
        }
      }
      return false;
    }));
    ASSERT_FALSE(err.has_value()) << *err;
    ASSERT_TRUE(closeEv.has_value());
    EXPECT_EQ(closeEv->closeCode, 1009u);
  }

  // 5. Slow client is evicted without blocking the fast sender.
  {
    WebSocketConfig wsCfg;
    wsCfg.url = relay2.wsUrl() + "?room=SLOW05";
    wsCfg.origin = relay2.origin();
    wsCfg.cookie = cookie;
    wsCfg.maxMessageBytes = 32768u;

    NativeWebSocketClient fast;
    NativeWebSocketClient slow;
    ASSERT_TRUE(fast.connect(wsCfg).has_value());
    ASSERT_TRUE(slow.connect(wsCfg).has_value());
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      fast.poll();
      slow.poll();
      return fast.state() == WebSocketState::Open && slow.state() == WebSocketState::Open;
    }));
    while (fast.nextEvent().has_value()) {}

    // Stop polling `slow` while `fast` sends bursts of 16000-byte frames until `slow` is evicted.
    const std::vector<std::uint8_t> chunk(16000u, 0x5Au);
    for (int i = 0; i < 600; ++i) {
      if (!fast.sendBinary(chunk).has_value()) {
        break;
      }
      fast.poll();
    }

    // Confirm `slow` was evicted by verifying a replacement peer can join the 2-player room.
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      fast.poll();
      NativeWebSocketClient replacement;
      if (!replacement.connect(wsCfg).has_value()) {
        return false;
      }
      bool opened = false;
      donner::tests::WaitUntil([&]() {
        replacement.poll();
        if (auto ev = replacement.nextEvent()) {
          opened = (ev->kind == WebSocketEvent::Kind::Opened);
          return true;
        }
        return false;
      });
      return opened;
    }));

    // Fast sender remains open and gets Pong back from the relay.
    ASSERT_TRUE(fast.sendPing(std::vector<std::uint8_t>{1u, 2u}).has_value());
    bool gotPong = false;
    ASSERT_TRUE(donner::tests::WaitUntil([&]() {
      fast.poll();
      while (auto ev = fast.nextEvent()) {
        if (ev->kind == WebSocketEvent::Kind::Pong) {
          gotPong = true;
        }
      }
      return gotPong;
    }));
    EXPECT_EQ(fast.state(), WebSocketState::Open);
  }
}

}  // namespace
}  // namespace donner::engine
