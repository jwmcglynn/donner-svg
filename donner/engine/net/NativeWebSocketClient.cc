#include "donner/engine/net/NativeWebSocketClient.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <random>

#include "donner/engine/net/Frame.h"

namespace donner::engine {

namespace {

constexpr std::size_t kMaxHandshakeResponseBytes = 8192;
constexpr std::size_t kMaxQueuedEvents = 256;
constexpr std::size_t kMaxWriteBufferBytes = 2u * 1024u * 1024u;
constexpr std::size_t kMaxControlPayloadBytes = 125;
constexpr std::string_view kWebSocketGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

std::uint32_t RotateLeft(std::uint32_t value, std::uint32_t bits) {
  return (value << bits) | (value >> (32u - bits));
}

void Sha1ProcessBlock(const std::uint8_t block[64], std::array<std::uint32_t, 5>& state) {
  std::uint32_t w[80];
  for (std::size_t i = 0; i < 16; ++i) {
    w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24u) |
           (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16u) |
           (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8u) |
           static_cast<std::uint32_t>(block[i * 4 + 3]);
  }
  for (std::size_t i = 16; i < 80; ++i) {
    w[i] = RotateLeft(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  }

  std::uint32_t a = state[0];
  std::uint32_t b = state[1];
  std::uint32_t c = state[2];
  std::uint32_t d = state[3];
  std::uint32_t e = state[4];

  for (std::size_t i = 0; i < 80; ++i) {
    std::uint32_t f = 0;
    std::uint32_t k = 0;
    if (i < 20) {
      f = (b & c) | ((~b) & d);
      k = 0x5A827999u;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1u;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDCu;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6u;
    }
    const std::uint32_t temp = RotateLeft(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = RotateLeft(b, 30);
    b = a;
    a = temp;
  }

  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
}

std::array<std::uint8_t, 20> ComputeSha1(std::string_view input) {
  std::array<std::uint32_t, 5> state = {
      0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u,
  };

  std::vector<std::uint8_t> padded(input.begin(), input.end());
  const std::uint64_t bitLen = static_cast<std::uint64_t>(input.size()) * 8u;
  padded.push_back(0x80u);
  while ((padded.size() % 64u) != 56u) {
    padded.push_back(0x00u);
  }
  for (int shift = 56; shift >= 0; shift -= 8) {
    padded.push_back(static_cast<std::uint8_t>((bitLen >> static_cast<unsigned>(shift)) & 0xFFu));
  }

  for (std::size_t offset = 0; offset < padded.size(); offset += 64u) {
    Sha1ProcessBlock(padded.data() + offset, state);
  }

  std::array<std::uint8_t, 20> digest{};
  for (std::size_t i = 0; i < 5; ++i) {
    digest[i * 4] = static_cast<std::uint8_t>((state[i] >> 24u) & 0xFFu);
    digest[i * 4 + 1] = static_cast<std::uint8_t>((state[i] >> 16u) & 0xFFu);
    digest[i * 4 + 2] = static_cast<std::uint8_t>((state[i] >> 8u) & 0xFFu);
    digest[i * 4 + 3] = static_cast<std::uint8_t>(state[i] & 0xFFu);
  }
  return digest;
}

std::string Base64Encode(std::span<const std::uint8_t> bytes) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((bytes.size() + 2u) / 3u) * 4u);

  std::size_t i = 0;
  while (i + 3u <= bytes.size()) {
    const std::uint32_t triple = (static_cast<std::uint32_t>(bytes[i]) << 16u) |
                                 (static_cast<std::uint32_t>(bytes[i + 1]) << 8u) |
                                 static_cast<std::uint32_t>(bytes[i + 2]);
    out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 6u) & 0x3Fu]);
    out.push_back(kAlphabet[triple & 0x3Fu]);
    i += 3u;
  }

  const std::size_t rem = bytes.size() - i;
  if (rem == 1u) {
    const std::uint32_t triple = static_cast<std::uint32_t>(bytes[i]) << 16u;
    out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
    out.push_back('=');
    out.push_back('=');
  } else if (rem == 2u) {
    const std::uint32_t triple = (static_cast<std::uint32_t>(bytes[i]) << 16u) |
                                 (static_cast<std::uint32_t>(bytes[i + 1]) << 8u);
    out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 6u) & 0x3Fu]);
    out.push_back('=');
  }
  return out;
}

void FillRandomBytes(std::span<std::uint8_t> out) {
  const int fd = ::open("/dev/urandom", O_RDONLY);
  if (fd >= 0) {
    std::size_t filled = 0;
    while (filled < out.size()) {
      const ssize_t n = ::read(fd, out.data() + filled, out.size() - filled);
      if (n <= 0) {
        if (n < 0 && errno == EINTR) {
          continue;
        }
        break;
      }
      filled += static_cast<std::size_t>(n);
    }
    ::close(fd);
    if (filled == out.size()) {
      return;
    }
  }
  std::random_device rd;
  for (std::uint8_t& byte : out) {
    byte = static_cast<std::uint8_t>(rd() & 0xFFu);
  }
}

bool ContainsControlOrCrlf(std::string_view value) {
  for (const char ch : value) {
    const auto u = static_cast<unsigned char>(ch);
    if (u < 0x20u || u == 0x7Fu) {
      return true;
    }
  }
  return false;
}

bool EqualsAsciiIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

std::string_view TrimAsciiSpace(std::string_view value) {
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
    value.remove_prefix(1);
  }
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
    value.remove_suffix(1);
  }
  return value;
}

bool IsLoopbackHost(std::string_view host) {
  return EqualsAsciiIgnoreCase(host, "localhost") || host == "127.0.0.1" || host == "::1";
}

Expected<std::uint16_t, NetError> ParsePort(std::string_view portText) {
  if (portText.empty() || portText.size() > 5u) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "Invalid URL port"));
  }
  std::uint32_t value = 0;
  for (const char ch : portText) {
    if (ch < '0' || ch > '9') {
      return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "Non-digit port character"));
    }
    value = value * 10u + static_cast<std::uint32_t>(ch - '0');
  }
  if (value == 0 || value > 65535u) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "Port out of range"));
  }
  return static_cast<std::uint16_t>(value);
}

Expected<void, NetError> ParseAuthority(std::string_view authority, ParsedWebSocketUrl& parsed) {
  if (authority.empty()) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "Missing host in URL"));
  }

  std::string_view hostPart;
  std::string_view portPart;
  if (authority.front() == '[') {
    const std::size_t closeBracket = authority.find(']');
    if (closeBracket == std::string_view::npos || closeBracket == 1u) {
      return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "Malformed IPv6 host in URL"));
    }
    hostPart = authority.substr(1, closeBracket - 1);
    const std::string_view rest = authority.substr(closeBracket + 1);
    if (!rest.empty()) {
      if (rest.front() != ':') {
        return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "Unexpected host suffix"));
      }
      portPart = rest.substr(1);
    }
  } else {
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      hostPart = authority.substr(0, colon);
      portPart = authority.substr(colon + 1);
    } else {
      hostPart = authority;
    }
  }

  if (hostPart.empty()) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "Empty host in URL"));
  }
  if (!portPart.empty()) {
    auto port = ParsePort(portPart);
    if (!port.has_value()) {
      return Unexpected(port.error());
    }
    parsed.port = *port;
  }

  parsed.host = std::string(hostPart);
  parsed.isLoopback = IsLoopbackHost(parsed.host);
  return {};
}

std::string BuildHostHeaderValue(const ParsedWebSocketUrl& parsed) {
  const bool isIpv6 = parsed.host.find(':') != std::string::npos;
  std::string host = isIpv6 ? ("[" + parsed.host + "]") : parsed.host;
  const std::uint16_t defaultPort = parsed.secure ? 443u : 80u;
  if (parsed.port != defaultPort) {
    host += ":" + std::to_string(parsed.port);
  }
  return host;
}

bool HeaderValueContainsToken(std::string_view headerValue, std::string_view token) {
  std::size_t start = 0;
  while (start <= headerValue.size()) {
    const std::size_t comma = headerValue.find(',', start);
    const std::string_view part = comma == std::string_view::npos
                                      ? headerValue.substr(start)
                                      : headerValue.substr(start, comma - start);
    if (EqualsAsciiIgnoreCase(TrimAsciiSpace(part), token)) {
      return true;
    }
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  return false;
}

struct HandshakeParseResult {
  int statusCode = 0;
  bool hasUpgradeWebsocket = false;
  bool hasConnectionUpgrade = false;
  std::string acceptKey;
};

Expected<HandshakeParseResult, NetError> ParseHandshakeResponse(std::string_view headers) {
  const std::size_t firstLineEnd = headers.find("\r\n");
  if (firstLineEnd == std::string_view::npos) {
    return Unexpected(MakeNetError(NetErrorCode::HandshakeFailed, "Malformed HTTP status line"));
  }
  const std::string_view statusLine = headers.substr(0, firstLineEnd);
  if (!statusLine.starts_with("HTTP/1.1 ") || statusLine.size() < 12u) {
    return Unexpected(MakeNetError(NetErrorCode::HandshakeFailed, "Unsupported HTTP version"));
  }

  const std::string_view codeStr = statusLine.substr(9, 3);
  int statusCode = 0;
  for (const char ch : codeStr) {
    if (ch < '0' || ch > '9') {
      return Unexpected(MakeNetError(NetErrorCode::HandshakeFailed, "Invalid HTTP status code"));
    }
    statusCode = statusCode * 10 + (ch - '0');
  }

  HandshakeParseResult result;
  result.statusCode = statusCode;

  std::size_t pos = firstLineEnd + 2u;
  while (pos < headers.size()) {
    const std::size_t lineEnd = headers.find("\r\n", pos);
    const std::string_view line = lineEnd == std::string_view::npos
                                      ? headers.substr(pos)
                                      : headers.substr(pos, lineEnd - pos);
    if (line.empty()) {
      break;
    }
    const std::size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
      const std::string_view name = TrimAsciiSpace(line.substr(0, colon));
      const std::string_view value = TrimAsciiSpace(line.substr(colon + 1));
      if (EqualsAsciiIgnoreCase(name, "Upgrade") && EqualsAsciiIgnoreCase(value, "websocket")) {
        result.hasUpgradeWebsocket = true;
      } else if (EqualsAsciiIgnoreCase(name, "Connection") &&
                 HeaderValueContainsToken(value, "upgrade")) {
        result.hasConnectionUpgrade = true;
      } else if (EqualsAsciiIgnoreCase(name, "Sec-WebSocket-Accept")) {
        result.acceptKey = std::string(value);
      }
    }
    if (lineEnd == std::string_view::npos) {
      break;
    }
    pos = lineEnd + 2u;
  }

  return result;
}

NetErrorCode ErrorCodeForHttpStatus(int statusCode) {
  if (statusCode == 401 || statusCode == 403) {
    return NetErrorCode::NotAuthorized;
  }
  if (statusCode == 409) {
    return NetErrorCode::RoomFull;
  }
  if (statusCode == 429) {
    return NetErrorCode::RateLimited;
  }
  return NetErrorCode::HandshakeFailed;
}

int ConnectNonBlockingSocket(const std::string& host, std::uint16_t port, bool& connectedNow) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  const std::string portStr = std::to_string(port);
  addrinfo* results = nullptr;
  if (::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &results) != 0) {
    return -1;
  }

  int fd = -1;
  connectedNow = false;
  for (addrinfo* rp = results; rp != nullptr; rp = rp->ai_next) {
    const int candidate = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
    if (candidate < 0) {
      continue;
    }
    const int flags = ::fcntl(candidate, F_GETFL, 0);
    if (flags < 0 || ::fcntl(candidate, F_SETFL, flags | O_NONBLOCK) < 0) {
      ::close(candidate);
      continue;
    }
#ifdef SO_NOSIGPIPE
    const int one = 1;
    ::setsockopt(candidate, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    const int rc = ::connect(candidate, rp->ai_addr, rp->ai_addrlen);
    if (rc == 0) {
      fd = candidate;
      connectedNow = true;
      break;
    }
    if (errno == EINPROGRESS) {
      fd = candidate;
      connectedNow = false;
      break;
    }
    ::close(candidate);
  }
  ::freeaddrinfo(results);
  return fd;
}

}  // namespace

Expected<ParsedWebSocketUrl, NetError> ParseWebSocketUrl(std::string_view url) {
  if (url.empty() || ContainsControlOrCrlf(url)) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "Empty or invalid WebSocket URL"));
  }

  ParsedWebSocketUrl parsed;
  std::string_view rest;
  if (url.starts_with("ws://")) {
    parsed.secure = false;
    parsed.port = 80u;
    rest = url.substr(5);
  } else if (url.starts_with("wss://")) {
    parsed.secure = true;
    parsed.port = 443u;
    rest = url.substr(6);
  } else {
    return Unexpected(MakeNetError(NetErrorCode::InvalidUrl, "URL scheme must be ws:// or wss://"));
  }

  const std::size_t pathStart = rest.find_first_of("/?");
  const std::string_view authority =
      pathStart == std::string_view::npos ? rest : rest.substr(0, pathStart);
  if (auto authRes = ParseAuthority(authority, parsed); !authRes.has_value()) {
    return Unexpected(authRes.error());
  }

  if (pathStart == std::string_view::npos) {
    parsed.target = "/";
  } else if (rest[pathStart] == '?') {
    parsed.target = "/" + std::string(rest.substr(pathStart));
  } else {
    parsed.target = std::string(rest.substr(pathStart));
  }

  return parsed;
}

std::string ComputeWebSocketAcceptKey(std::string_view clientKey) {
  std::string combined;
  combined.reserve(clientKey.size() + kWebSocketGuid.size());
  combined.append(clientKey);
  combined.append(kWebSocketGuid);
  const auto digest = ComputeSha1(combined);
  return Base64Encode(digest);
}

NativeWebSocketClient::NativeWebSocketClient() = default;

NativeWebSocketClient::~NativeWebSocketClient() {
  resetSocket();
}

void NativeWebSocketClient::resetSocket() {
  if (socketFd_ >= 0) {
    ::close(socketFd_);
    socketFd_ = -1;
  }
  tcpConnected_ = false;
  handshakeSent_ = false;
  readBuffer_.clear();
  writeBuffer_.clear();
  writeOffset_ = 0;
  fragmentActive_ = false;
  fragmentOpcode_ = 0;
  fragmentBuffer_.clear();
}

void NativeWebSocketClient::failWith(NetErrorCode code, std::string_view message) {
  resetSocket();
  state_ = WebSocketState::Failed;
  if (events_.size() < kMaxQueuedEvents) {
    events_.push_back(WebSocketEvent{
        WebSocketEvent::Kind::Error,
        {},
        0,
        {},
        MakeNetError(code, message),
    });
  }
}

Expected<void, NetError> NativeWebSocketClient::connect(const WebSocketConfig& config) {
  auto parsed = ParseWebSocketUrl(config.url);
  if (!parsed.has_value()) {
    return Unexpected(parsed.error());
  }
  if (parsed->secure) {
    return Unexpected(MakeNetError(
        NetErrorCode::TlsNotSupported,
        "Native WebSocket client has no bundled TLS library; use ws:// to localhost or browser"));
  }
  if (!parsed->isLoopback && !config.allowNonLoopbackPlaintext) {
    return Unexpected(MakeNetError(NetErrorCode::TlsNotSupported,
                                   "Plaintext ws:// to non-loopback hosts is disabled by default"));
  }
  if (ContainsControlOrCrlf(config.origin) || ContainsControlOrCrlf(config.cookie)) {
    return Unexpected(
        MakeNetError(NetErrorCode::InvalidArgument, "Invalid control char in header"));
  }
  for (const std::string& proto : config.subprotocols) {
    if (proto.empty() || ContainsControlOrCrlf(proto)) {
      return Unexpected(MakeNetError(NetErrorCode::InvalidArgument, "Invalid subprotocol"));
    }
  }

  resetSocket();
  events_.clear();
  config_ = config;
  if (config_.maxMessageBytes == 0 || config_.maxMessageBytes > kHardMaxFramePayloadBytes) {
    config_.maxMessageBytes = kHardMaxFramePayloadBytes;
  }

  bool connectedNow = false;
  socketFd_ = ConnectNonBlockingSocket(parsed->host, parsed->port, connectedNow);
  if (socketFd_ < 0) {
    state_ = WebSocketState::Failed;
    return Unexpected(MakeNetError(NetErrorCode::ConnectFailed, "Failed to initiate TCP connect"));
  }
  tcpConnected_ = connectedNow;
  state_ = WebSocketState::Connecting;

  std::array<std::uint8_t, 16> nonce{};
  FillRandomBytes(nonce);
  const std::string clientKey = Base64Encode(nonce);
  expectedAcceptKey_ = ComputeWebSocketAcceptKey(clientKey);

  std::string request;
  request.reserve(256);
  request += "GET " + parsed->target + " HTTP/1.1\r\n";
  request += "Host: " + BuildHostHeaderValue(*parsed) + "\r\n";
  request += "Upgrade: websocket\r\n";
  request += "Connection: Upgrade\r\n";
  request += "Sec-WebSocket-Key: " + clientKey + "\r\n";
  request += "Sec-WebSocket-Version: 13\r\n";
  if (!config_.origin.empty()) {
    request += "Origin: " + config_.origin + "\r\n";
  }
  if (!config_.cookie.empty()) {
    request += "Cookie: " + config_.cookie + "\r\n";
  }
  if (!config_.subprotocols.empty()) {
    request += "Sec-WebSocket-Protocol: ";
    for (std::size_t i = 0; i < config_.subprotocols.size(); ++i) {
      if (i > 0) {
        request += ", ";
      }
      request += config_.subprotocols[i];
    }
    request += "\r\n";
  }
  request += "\r\n";

  writeBuffer_.assign(request.begin(), request.end());
  writeOffset_ = 0;
  handshakeSent_ = true;

  if (tcpConnected_) {
    flushWrites();
  }
  return {};
}

Expected<void, NetError> NativeWebSocketClient::queueClientFrame(
    std::uint8_t opcode, std::span<const std::uint8_t> payload) {
  const std::size_t headerMax = 14u;
  if (writeBuffer_.size() - writeOffset_ + headerMax + payload.size() > kMaxWriteBufferBytes) {
    return Unexpected(MakeNetError(NetErrorCode::QueueFull, "Outgoing socket buffer is full"));
  }

  std::array<std::uint8_t, 4> maskKey{};
  FillRandomBytes(maskKey);

  writeBuffer_.push_back(static_cast<std::uint8_t>(0x80u | (opcode & 0x0Fu)));
  // SPEC: RFC 6455 section 5.3 requires every client-to-server frame to set the MASK bit.
  if (payload.size() < 126u) {
    writeBuffer_.push_back(static_cast<std::uint8_t>(0x80u | payload.size()));
  } else if (payload.size() <= 0xFFFFu) {
    writeBuffer_.push_back(0x80u | 126u);
    writeBuffer_.push_back(static_cast<std::uint8_t>((payload.size() >> 8u) & 0xFFu));
    writeBuffer_.push_back(static_cast<std::uint8_t>(payload.size() & 0xFFu));
  } else {
    writeBuffer_.push_back(0x80u | 127u);
    const std::uint64_t len64 = static_cast<std::uint64_t>(payload.size());
    for (int shift = 56; shift >= 0; shift -= 8) {
      writeBuffer_.push_back(
          static_cast<std::uint8_t>((len64 >> static_cast<unsigned>(shift)) & 0xFFu));
    }
  }

  writeBuffer_.insert(writeBuffer_.end(), maskKey.begin(), maskKey.end());
  const std::size_t payloadStart = writeBuffer_.size();
  writeBuffer_.resize(payloadStart + payload.size());
  for (std::size_t i = 0; i < payload.size(); ++i) {
    writeBuffer_[payloadStart + i] = payload[i] ^ maskKey[i & 3u];
  }

  flushWrites();
  return {};
}

Expected<void, NetError> NativeWebSocketClient::sendBinary(std::span<const std::uint8_t> payload) {
  if (state_ != WebSocketState::Open) {
    return Unexpected(MakeNetError(NetErrorCode::Disconnected, "WebSocket is not open"));
  }
  if (payload.size() > config_.maxMessageBytes) {
    return Unexpected(MakeNetError(NetErrorCode::MessageTooLarge, "Outgoing message exceeds cap"));
  }
  return queueClientFrame(0x2u, payload);
}

Expected<void, NetError> NativeWebSocketClient::sendPing(std::span<const std::uint8_t> payload) {
  if (state_ != WebSocketState::Open) {
    return Unexpected(MakeNetError(NetErrorCode::Disconnected, "WebSocket is not open"));
  }
  if (payload.size() > kMaxControlPayloadBytes) {
    return Unexpected(MakeNetError(NetErrorCode::InvalidArgument,
                                   "Ping payload exceeds 125-byte RFC 6455 limit"));
  }
  return queueClientFrame(0x9u, payload);
}

void NativeWebSocketClient::close(std::uint16_t code, std::string_view reason) {
  if (state_ == WebSocketState::Open) {
    std::vector<std::uint8_t> payload;
    payload.push_back(static_cast<std::uint8_t>((code >> 8u) & 0xFFu));
    payload.push_back(static_cast<std::uint8_t>(code & 0xFFu));
    const std::size_t maxReason = kMaxControlPayloadBytes - 2u;
    const std::size_t reasonLen = std::min(reason.size(), maxReason);
    payload.insert(payload.end(), reason.begin(),
                   reason.begin() + static_cast<std::ptrdiff_t>(reasonLen));
    (void)queueClientFrame(0x8u, payload);
    state_ = WebSocketState::Closing;
    return;
  }
  resetSocket();
  state_ = WebSocketState::Closed;
}

void NativeWebSocketClient::flushWrites() {
  if (socketFd_ < 0 || !tcpConnected_) {
    return;
  }
  while (writeOffset_ < writeBuffer_.size()) {
#ifdef MSG_NOSIGNAL
    const int sendFlags = MSG_NOSIGNAL;
#else
    const int sendFlags = 0;
#endif
    const ssize_t sent = ::send(socketFd_, writeBuffer_.data() + writeOffset_,
                                writeBuffer_.size() - writeOffset_, sendFlags);
    if (sent > 0) {
      writeOffset_ += static_cast<std::size_t>(sent);
      continue;
    }
    if (sent < 0 && errno == EINTR) {
      continue;
    }
    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      break;
    }
    failWith(NetErrorCode::IoError, "Socket write failed");
    return;
  }

  if (writeOffset_ == writeBuffer_.size()) {
    writeBuffer_.clear();
    writeOffset_ = 0;
  } else if (writeOffset_ > 4096u) {
    writeBuffer_.erase(writeBuffer_.begin(),
                       writeBuffer_.begin() + static_cast<std::ptrdiff_t>(writeOffset_));
    writeOffset_ = 0;
  }
}

bool NativeWebSocketClient::readAvailable() {
  if (socketFd_ < 0 || !tcpConnected_) {
    return false;
  }
  std::array<std::uint8_t, 4096> chunk{};
  while (socketFd_ >= 0) {
    const ssize_t n = ::recv(socketFd_, chunk.data(), chunk.size(), 0);
    if (n > 0) {
      const std::size_t maxBuffered = std::max<std::size_t>(
          kMaxHandshakeResponseBytes, static_cast<std::size_t>(config_.maxMessageBytes) + 64u);
      if (readBuffer_.size() + static_cast<std::size_t>(n) > maxBuffered * 2u) {
        failWith(NetErrorCode::MessageTooLarge, "Incoming socket buffer exceeded limit");
        return false;
      }
      readBuffer_.insert(readBuffer_.end(), chunk.begin(), chunk.begin() + n);
      continue;
    }
    if (n == 0) {
      // INVARIANT: Preserve readBuffer_ on EOF so buffered handshake or frames parse first.
      ::close(socketFd_);
      socketFd_ = -1;
      tcpConnected_ = false;
      return true;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return false;
    }
    failWith(NetErrorCode::IoError, "Socket read failed");
    return false;
  }
  return false;
}

void NativeWebSocketClient::processHandshakeBuffer() {
  static constexpr std::string_view kHeaderEnd = "\r\n\r\n";
  const std::string_view view(reinterpret_cast<const char*>(readBuffer_.data()),
                              readBuffer_.size());
  const std::size_t endPos = view.find(kHeaderEnd);
  if (endPos == std::string_view::npos) {
    if (readBuffer_.size() > kMaxHandshakeResponseBytes) {
      failWith(NetErrorCode::HandshakeFailed, "HTTP upgrade response header too large");
    }
    return;
  }

  auto parsed = ParseHandshakeResponse(view.substr(0, endPos + 2u));
  if (!parsed.has_value()) {
    failWith(parsed.error().code, parsed.error().message);
    return;
  }
  if (parsed->statusCode != 101) {
    failWith(ErrorCodeForHttpStatus(parsed->statusCode),
             "HTTP upgrade rejected with status " + std::to_string(parsed->statusCode));
    return;
  }
  if (!parsed->hasUpgradeWebsocket || !parsed->hasConnectionUpgrade ||
      parsed->acceptKey != expectedAcceptKey_) {
    failWith(NetErrorCode::HandshakeFailed, "Invalid WebSocket upgrade response headers");
    return;
  }

  readBuffer_.erase(readBuffer_.begin(),
                    readBuffer_.begin() + static_cast<std::ptrdiff_t>(endPos + kHeaderEnd.size()));
  state_ = WebSocketState::Open;
  if (events_.size() < kMaxQueuedEvents) {
    events_.push_back(WebSocketEvent{WebSocketEvent::Kind::Opened});
  }
}

void NativeWebSocketClient::handleCompleteControlFrame(std::uint8_t opcode,
                                                       std::span<const std::uint8_t> payload) {
  if (opcode == 0x9u) {
    (void)queueClientFrame(0xAu, payload);
    return;
  }
  if (opcode == 0xAu) {
    if (events_.size() < kMaxQueuedEvents) {
      WebSocketEvent event;
      event.kind = WebSocketEvent::Kind::Pong;
      event.data.assign(payload.begin(), payload.end());
      events_.push_back(std::move(event));
    }
    return;
  }
  if (opcode == 0x8u) {
    std::uint16_t closeCode = 1005u;
    std::string closeReason;
    if (payload.size() >= 2u) {
      closeCode = static_cast<std::uint16_t>((static_cast<std::uint16_t>(payload[0]) << 8u) |
                                             static_cast<std::uint16_t>(payload[1]));
      const auto reasonSpan = payload.subspan(2);
      if (IsValidUtf8(reasonSpan)) {
        closeReason.assign(reinterpret_cast<const char*>(reasonSpan.data()), reasonSpan.size());
      }
    }
    if (state_ == WebSocketState::Open) {
      (void)queueClientFrame(0x8u, payload);
    }
    resetSocket();
    state_ = WebSocketState::Closed;
    if (events_.size() < kMaxQueuedEvents) {
      events_.push_back(
          WebSocketEvent{WebSocketEvent::Kind::Closed, {}, closeCode, std::move(closeReason), {}});
    }
  }
}

void NativeWebSocketClient::processFrameBuffer() {
  while (state_ == WebSocketState::Open || state_ == WebSocketState::Closing) {
    if (readBuffer_.size() < 2u) {
      return;
    }

    const std::uint8_t b0 = readBuffer_[0];
    const std::uint8_t b1 = readBuffer_[1];
    const bool fin = (b0 & 0x80u) != 0;
    const std::uint8_t rsv = static_cast<std::uint8_t>(b0 & 0x70u);
    const std::uint8_t opcode = static_cast<std::uint8_t>(b0 & 0x0Fu);
    const bool masked = (b1 & 0x80u) != 0;

    if (rsv != 0) {
      failWith(NetErrorCode::ProtocolError, "Non-zero WebSocket RSV bits");
      return;
    }
    if (masked) {
      failWith(NetErrorCode::ProtocolError, "Server WebSocket frames must not be masked");
      return;
    }

    std::size_t headerLen = 2u;
    std::uint64_t payloadLen = static_cast<std::uint64_t>(b1 & 0x7Fu);
    if (payloadLen == 126u) {
      if (readBuffer_.size() < 4u) {
        return;
      }
      payloadLen = (static_cast<std::uint64_t>(readBuffer_[2]) << 8u) |
                   static_cast<std::uint64_t>(readBuffer_[3]);
      headerLen = 4u;
    } else if (payloadLen == 127u) {
      if (readBuffer_.size() < 10u) {
        return;
      }
      if ((readBuffer_[2] & 0x80u) != 0) {
        failWith(NetErrorCode::ProtocolError, "Invalid 64-bit WebSocket payload length");
        return;
      }
      payloadLen = 0;
      for (std::size_t i = 0; i < 8u; ++i) {
        payloadLen = (payloadLen << 8u) | static_cast<std::uint64_t>(readBuffer_[2u + i]);
      }
      headerLen = 10u;
    }

    const bool isControl = (opcode & 0x08u) != 0;
    if (isControl && (!fin || payloadLen > kMaxControlPayloadBytes)) {
      failWith(NetErrorCode::ProtocolError, "Invalid WebSocket control frame");
      return;
    }
    // INVARIANT: Reject oversized payload lengths before allocating or buffering the full message.
    if (payloadLen > config_.maxMessageBytes) {
      failWith(NetErrorCode::MessageTooLarge, "Incoming WebSocket frame exceeds maxMessageBytes");
      return;
    }

    const std::size_t totalFrameLen = headerLen + static_cast<std::size_t>(payloadLen);
    if (readBuffer_.size() < totalFrameLen) {
      return;
    }

    const std::span<const std::uint8_t> payload(readBuffer_.data() + headerLen,
                                                static_cast<std::size_t>(payloadLen));
    if (isControl) {
      handleCompleteControlFrame(opcode, payload);
      if (state_ != WebSocketState::Open && state_ != WebSocketState::Closing) {
        return;
      }
    } else if (opcode == 0x2u || opcode == 0x0u) {
      if (opcode == 0x2u) {
        if (fragmentActive_) {
          failWith(NetErrorCode::ProtocolError, "Unexpected new frame during fragmented message");
          return;
        }
        if (fin) {
          if (events_.size() < kMaxQueuedEvents) {
            WebSocketEvent event;
            event.kind = WebSocketEvent::Kind::Message;
            event.data.assign(payload.begin(), payload.end());
            events_.push_back(std::move(event));
          }
        } else {
          fragmentActive_ = true;
          fragmentOpcode_ = opcode;
          fragmentBuffer_.assign(payload.begin(), payload.end());
        }
      } else {
        if (!fragmentActive_) {
          failWith(NetErrorCode::ProtocolError, "Unexpected WebSocket continuation frame");
          return;
        }
        if (fragmentBuffer_.size() + payload.size() > config_.maxMessageBytes) {
          failWith(NetErrorCode::MessageTooLarge, "Fragmented WebSocket message exceeds limit");
          return;
        }
        fragmentBuffer_.insert(fragmentBuffer_.end(), payload.begin(), payload.end());
        if (fin) {
          fragmentActive_ = false;
          if (events_.size() < kMaxQueuedEvents) {
            WebSocketEvent event;
            event.kind = WebSocketEvent::Kind::Message;
            event.data = std::move(fragmentBuffer_);
            events_.push_back(std::move(event));
          }
          fragmentBuffer_.clear();
        }
      }
    } else {
      failWith(NetErrorCode::ProtocolError, "Unsupported WebSocket opcode");
      return;
    }

    readBuffer_.erase(readBuffer_.begin(),
                      readBuffer_.begin() + static_cast<std::ptrdiff_t>(totalFrameLen));
  }
}

void NativeWebSocketClient::poll() {
  if (socketFd_ < 0) {
    return;
  }

  pollfd pfd{};
  pfd.fd = socketFd_;
  pfd.events = POLLIN;
  if (!tcpConnected_ || writeOffset_ < writeBuffer_.size()) {
    pfd.events |= POLLOUT;
  }

  const int ready = ::poll(&pfd, 1, 0);
  if (ready <= 0) {
    return;
  }

  if (!tcpConnected_) {
    int err = 0;
    socklen_t errLen = sizeof(err);
    if (::getsockopt(socketFd_, SOL_SOCKET, SO_ERROR, &err, &errLen) != 0 || err != 0) {
      failWith(NetErrorCode::ConnectFailed, "TCP connect failed");
      return;
    }
    tcpConnected_ = true;
  }

  if ((pfd.revents & POLLOUT) != 0) {
    flushWrites();
    if (socketFd_ < 0) {
      return;
    }
  }

  bool sawEof = false;
  if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
    sawEof = readAvailable();
    if (state_ == WebSocketState::Failed) {
      return;
    }
  }

  if (state_ == WebSocketState::Connecting) {
    processHandshakeBuffer();
  }
  if (state_ == WebSocketState::Open || state_ == WebSocketState::Closing) {
    processFrameBuffer();
  }

  if (sawEof && state_ != WebSocketState::Closed && state_ != WebSocketState::Failed) {
    const bool wasClosing = (state_ == WebSocketState::Closing);
    resetSocket();
    state_ = WebSocketState::Closed;
    if (events_.size() < kMaxQueuedEvents) {
      events_.push_back(WebSocketEvent{
          WebSocketEvent::Kind::Closed,
          {},
          wasClosing ? static_cast<std::uint16_t>(1000u) : static_cast<std::uint16_t>(1006u),
          wasClosing ? "closed" : "eof",
          {},
      });
    }
  }
}

std::optional<WebSocketEvent> NativeWebSocketClient::nextEvent() {
  if (events_.empty()) {
    return std::nullopt;
  }
  WebSocketEvent event = std::move(events_.front());
  events_.pop_front();
  return event;
}

}  // namespace donner::engine
