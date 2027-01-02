# donner/engine/net

Platform-independent WebSocket client, reliable framed binary channel, and two-player turn-based room session in `namespace donner::engine`.

## Components

- `WebSocketClient`: single binary WebSocket interface with two backends:
  - `NativeWebSocketClient`: minimal RFC 6455 client over non-blocking POSIX sockets. Because Donner bundles no TLS library, `wss://` returns `NetErrorCode::TlsNotSupported` and plain `ws://` is restricted to loopback (`localhost`, `127.0.0.1`, `::1`) unless `allowNonLoopbackPlaintext` is set. Use a local TLS proxy or the browser build for `wss://`.
  - `BrowserWebSocketClient`: Emscripten `<emscripten/websocket.h>` client inheriting browser TLS and cookies.
- `Frame` / `FramedConnection`: versioned 12-byte big-endian binary frames (`version`, `type`, `flags`, `sequence`, `length`), pre-allocation size limits, ordered delivery with bounded retransmission/reordering, application-level Ping/Pong keepalive, and automatic reconnect with `Resume`/`ResumeAck`.
- `Session`: two-player room (`Host`/`Guest`) with a 4-8 character uppercase room code, lobby ready state, alternating turn inputs, post-turn state hash reconciliation, authoritative full-state sync on mismatch, rate-limited UTF-8 chat, leaves, and peer/turn timeouts.

## Example

```cpp
#include "donner/engine/net/Session.h"

using namespace donner::engine;

Session session;
SessionConfig cfg;
cfg.roomCode = GenerateRoomCode(42);
cfg.role = PeerRole::Host;
cfg.connection.ws.url = "ws://127.0.0.1:8080/ws";
cfg.connection.ws.origin = "http://127.0.0.1:8080";
cfg.connection.ws.cookie = "relay_session=<cookie>";

if (auto res = session.join(cfg, nowMs); !res.has_value()) {
  return;
}
// Drive each tick with a monotonic clock in milliseconds:
session.tick(nowMs);
while (auto ev = session.nextEvent()) {
  if (ev->kind == SessionEvent::Kind::PeerJoined) {
    (void)session.setReady(true);
  }
}
```

## Threat List

- **Oversized / malformed wire frames**: `DecodeFrame`, `DecodeSessionMessage`, and `NativeWebSocketClient` check declared lengths against `FrameLimits`/`SessionLimits`/`maxMessageBytes` before allocating memory and refuse rather than repair.
- **Header injection**: `NativeWebSocketClient` rejects CR/LF and ASCII control characters in URLs, `Origin`, `Cookie`, and subprotocols.
- **Plaintext exposure**: Native clients reject `ws://` to non-loopback hosts by default and reject `wss://` loudly instead of downgrading.
- **Queue / reorder memory amplification**: Outgoing, incoming, resume, and reorder buffers are strictly bounded (`FrameLimits::max*`).
- **Chat abuse and control injection**: Chat enforces UTF-8 validity, rejects ASCII control characters, caps byte length, and applies `chatMinIntervalMs`.
- **Desync / spoofing**: Turn inputs and full-state snapshots are validated against the active turn number and role; fuzz targets cover both binary decoders.

## Running Locally

```sh
# Unit tests, fake-transport loss/delay/reorder simulation, and fuzzers:
bazel test //donner/engine/net/...

# Live localhost integration tests against a compatible relay binary:
bazel test --strategy=TestRunner=local --nocache_test_results \
  --test_env=DONNER_NET_RELAY_BIN=/path/to/donner-relay \
  //donner/engine/net:relay_e2e_tests
```
