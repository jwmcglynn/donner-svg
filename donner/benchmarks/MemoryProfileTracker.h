#pragma once
/// @file
/// Isolated test-only global allocator profiler with size histogram and per-stage attribution.
///
/// Linking `//donner/benchmarks:memory_profile_tracker` replaces global C++ `operator new` and
/// `operator delete` for the entire binary, so only dedicated test/benchmark targets listed in
/// `//tools/ci:sanitizer_allocator_exclusions` may depend on it. Production libraries, ordinary
/// correctness tests, sanitizer lanes, and timed wall-clock benchmarks must not link it.
///
/// C++ exceptions are not used; overlapping root scopes or allocation failures abort immediately.

#include "donner/benchmarks/MemoryProfileTypes.h"

namespace donner::benchmarks::memory_profile {

/// Maximum nesting depth of thread-local \ref PipelineStageScope guards.
inline constexpr std::size_t kMaxStageStackDepth = 16;

/// Opens the single process-global profiling window and captures totals, histograms, per-stage
/// attribution, and OS RSS/VmHWM deltas until \ref stop() or destruction.
///
/// Overlapping root scopes abort the process because frees have no unambiguous owning scope.
class MemoryProfileScope {
public:
  MemoryProfileScope() noexcept;
  ~MemoryProfileScope() noexcept;

  MemoryProfileScope(const MemoryProfileScope&) = delete;
  MemoryProfileScope& operator=(const MemoryProfileScope&) = delete;
  MemoryProfileScope(MemoryProfileScope&&) = delete;
  MemoryProfileScope& operator=(MemoryProfileScope&&) = delete;

  /// Closes the window (idempotent) and returns the captured snapshot.
  [[nodiscard]] MemoryProfileSnapshot stop() noexcept;

private:
  bool stopped_ = false;
  MemoryProfileSnapshot snapshot_{};
};

/// Pushes a \ref PipelineStage onto the calling thread's stage stack for the lifetime of this
/// scope.
///
/// Innermost stage wins for new allocations so per-stage counts and bytes sum to the root scope
/// totals without double-counting. Frees always decrement the stage that originally allocated the
/// block. When nesting reaches \ref kMaxStageStackDepth, further entries keep attributing to the
/// deepest slot and increment \ref MemoryProfileSnapshot::stageStackOverflows.
class PipelineStageScope {
public:
  explicit PipelineStageScope(PipelineStage stage) noexcept;
  ~PipelineStageScope() noexcept;

  PipelineStageScope(const PipelineStageScope&) = delete;
  PipelineStageScope& operator=(const PipelineStageScope&) = delete;
  PipelineStageScope(PipelineStageScope&&) = delete;
  PipelineStageScope& operator=(PipelineStageScope&&) = delete;

private:
  bool pushed_ = false;
};

}  // namespace donner::benchmarks::memory_profile
