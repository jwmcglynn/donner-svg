#include <cstddef>
#include <cstdint>
#include <span>

#include "donner/engine/net/Frame.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::uint8_t> bytes(data, size);
  donner::engine::FrameLimits limits;
  limits.maxPayloadBytes = 4096u;
  auto decoded = donner::engine::DecodeFrame(bytes, limits);
  if (decoded.has_value()) {
    (void)donner::engine::EncodeFrame(*decoded, limits);
    if (decoded->type == donner::engine::FrameType::Resume ||
        decoded->type == donner::engine::FrameType::ResumeAck) {
      (void)donner::engine::DecodeResumePayload(decoded->payload);
    }
  }
  (void)donner::engine::IsValidUtf8(bytes);
  return 0;
}
