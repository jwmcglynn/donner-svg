#include <cstddef>
#include <cstdint>
#include <span>

#include "donner/engine/net/Session.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::uint8_t> bytes(data, size);
  donner::engine::SessionLimits limits;
  limits.maxTurnInputBytes = 1024u;
  limits.maxFullStateBytes = 4096u;
  limits.maxChatBytes = 128u;
  auto decoded = donner::engine::DecodeSessionMessage(bytes, limits);
  if (decoded.has_value()) {
    (void)donner::engine::EncodeSessionMessage(*decoded, limits);
  }
  return 0;
}
