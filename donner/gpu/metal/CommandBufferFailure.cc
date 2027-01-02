#include "donner/gpu/metal/CommandBufferFailure.h"

#include <cmath>
#include <format>

namespace donner::gpu::metal {

namespace {

/// Describes the time from \p startSeconds to \p endSeconds, or why it is unknown.
/// @param startSeconds Start on the host clock. @param endSeconds End on the host clock.
std::string DescribeDuration(double startSeconds, double endSeconds) {
  if (startSeconds == 0.0 && endSeconds == 0.0) {
    return "unknown (Metal gave no times)";
  }
  if (startSeconds > 0.0 && endSeconds >= startSeconds && std::isfinite(endSeconds)) {
    return std::format("{:.3f} ms", (endSeconds - startSeconds) * 1000.0);
  }
  return std::format("unknown (Metal gave start {} s and end {} s)", startSeconds, endSeconds);
}

}  // namespace

void AppendCommandBufferFailure(std::string& failures, const CommandBufferFailure& failure) {
  if (!failures.empty()) {
    failures += "; ";
  }
  failures += std::format(
      "submission {}, command buffer {}: {} [GPU time {}, kernel scheduling time {}, encoders: {} "
      "render, {} compute, {} blit]",
      failure.serial, failure.bufferIndex, failure.error,
      DescribeDuration(failure.gpuStartSeconds, failure.gpuEndSeconds),
      DescribeDuration(failure.kernelStartSeconds, failure.kernelEndSeconds),
      failure.encoders.render, failure.encoders.compute, failure.encoders.blit);
}

}  // namespace donner::gpu::metal
