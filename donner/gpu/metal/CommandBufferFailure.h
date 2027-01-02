#pragma once
/// @file
/// The message of a Metal command buffer that failed on the GPU. Free of Metal types, so its tests
/// run on every platform.

#include <cstddef>
#include <cstdint>
#include <string>

namespace donner::gpu::metal {

/// Encoders opened in one command buffer, by kind. Each render or compute pass is one encoder.
/// Copies, host synchronization and uploads into resources that earlier work still uses are blit
/// encoders. An upload into an unused resource is a copy on the CPU and has no encoder.
struct EncoderCounts {
  uint32_t render = 0;   //!< Render encoders.
  uint32_t compute = 0;  //!< Compute encoders.
  uint32_t blit = 0;     //!< Blit encoders.
};

/// What is known of one failed command buffer. The times are seconds on the host clock, as Metal
/// reports them. Metal documents 0 for a time it has not recorded and does not say what a failed
/// buffer holds.
struct CommandBufferFailure {
  uint64_t serial = 0;              //!< Serial of the buffer's submission.
  size_t bufferIndex = 0;           //!< Zero-based position in the submission.
  std::string error;                //!< Metal's description of the error.
  double gpuStartSeconds = 0.0;     //!< When the GPU started the buffer.
  double gpuEndSeconds = 0.0;       //!< When the GPU finished the buffer.
  double kernelStartSeconds = 0.0;  //!< When the kernel began to schedule the buffer.
  double kernelEndSeconds = 0.0;    //!< When the kernel finished scheduling the buffer.
  EncoderCounts encoders;           //!< Encoders the buffer holds.
};

/**
 * Appends the description of \p failure to \p failures, after a separator when \p failures already
 * describes another buffer of the submission.
 *
 * A duration is given only when both of its times are recorded and in order. Otherwise the text
 * says that it is unknown and gives the two times.
 *
 * @param failures Descriptions of the submission's failed buffers so far.
 * @param failure The buffer to describe.
 */
void AppendCommandBufferFailure(std::string& failures, const CommandBufferFailure& failure);

}  // namespace donner::gpu::metal
