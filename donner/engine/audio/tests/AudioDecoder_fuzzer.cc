#include <cstddef>
#include <cstdint>
#include <span>

#include "donner/engine/audio/AudioDecoder.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  donner::engine::AudioLoadLimits limits;
  limits.maxEncodedBytes = 1024u * 1024u;
  limits.maxDecodedFrames = 48000u;
  limits.maxDecodedBytes = 512u * 1024u;
  limits.maxChannels = 8u;
  limits.minSampleRateHz = 4000u;
  limits.maxSampleRateHz = 192000u;

  const std::span<const uint8_t> bytes(data, size);
  (void)donner::engine::DecodeAudioMemory(bytes, limits, donner::engine::AudioFormatHint::Auto);
  return 0;
}
