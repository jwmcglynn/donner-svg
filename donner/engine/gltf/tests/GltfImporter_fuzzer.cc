#include <cstddef>
#include <cstdint>
#include <span>

#include "donner/engine/gltf/GltfImporter.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  donner::engine::GltfLoadOptions options;
  options.allowExternalFiles = false;
  options.limits.maxInputBytes = 256u * 1024u;
  options.limits.maxJsonBytes = 128u * 1024u;
  options.limits.maxJsonNodes = 4096u;
  options.limits.maxBufferBytes = 256u * 1024u;
  options.limits.maxTotalBufferBytes = 512u * 1024u;
  options.limits.maxVerticesPerPrimitive = 4096u;
  options.limits.maxTotalVertices = 8192u;
  options.limits.maxIndicesPerPrimitive = 16384u;
  options.limits.maxTotalIndices = 32768u;
  options.limits.maxImageDimension = 256u;
  options.limits.maxImageDecodedBytes = 256u * 1024u;
  options.limits.maxTotalImageDecodedBytes = 512u * 1024u;
  options.limits.maxAnimationKeyframes = 1024u;
  options.limits.maxTotalAnimationKeyframes = 4096u;

  const std::span<const std::uint8_t> bytes(data, size);
  const auto result = donner::engine::GltfImporter::LoadFromBytes(bytes, options);
  (void)result;
  return 0;
}
