#pragma once
/// @file
/// Pure data types, histogram helpers, and process-memory sampling for opt-in memory profiling.
///
/// This header defines no global allocator replacements and carries no ECS or renderer
/// dependencies, so tests and tools can share snapshot formatting without linking an allocator
/// interceptor.

#include <array>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>

namespace donner::benchmarks::memory_profile {

/// Number of power-of-two allocation-size histogram buckets.
///
/// Bucket 0 holds sizes 0 and 1; bucket `k` (`1 <= k < 31`) holds `[2^k, 2^(k+1))`; bucket 31 holds
/// all sizes at or above `2^31` bytes.
inline constexpr std::size_t kSizeHistogramBuckets = 32;

/// Logical pipeline stages attributed during a profiling run.
enum class PipelineStage : std::uint8_t {
  Other = 0,
  XmlParse = 1,
  CssParse = 2,
  SvgDom = 3,
  Style = 4,
  Layout = 5,
  Shape = 6,
  Text = 7,
  ShadowTree = 8,
  Filter = 9,
  Paint = 10,
  RenderingContext = 11,
  RendererDraw = 12,
  RerenderNoOp = 13,
  RerenderMutate = 14,
};

/// Number of entries in \ref PipelineStage.
inline constexpr std::size_t kPipelineStageCount = 15;

/// Stable lowercase identifier for \p stage.
[[nodiscard]] const char* PipelineStageName(PipelineStage stage) noexcept;

/// Stream insertion operator for \ref PipelineStage.
inline std::ostream& operator<<(std::ostream& os, PipelineStage stage) {
  return os << PipelineStageName(stage);
}

/// Returns the histogram bucket index for \p requestedBytes.
[[nodiscard]] std::size_t BucketForAllocationSize(std::size_t requestedBytes) noexcept;

/// Returns the inclusive lower byte bound of histogram \p bucketIndex.
[[nodiscard]] std::uint64_t BucketLowerBoundBytes(std::size_t bucketIndex) noexcept;

/// Totals for one power-of-two allocation-size bucket.
struct AllocationBucket {
  std::uint64_t allocCount = 0;      //!< Allocations falling into this bucket.
  std::uint64_t requestedBytes = 0;  //!< Sum of requested bytes allocated in this bucket.
  std::uint64_t liveBytes = 0;       //!< Currently live requested bytes in this bucket.
  std::uint64_t peakLiveBytes = 0;   //!< Peak \ref liveBytes observed in this bucket.
};

/// Totals attributed to one \ref PipelineStage.
///
/// Frees decrement the stage that originally performed the allocation, so per-stage live bytes
/// never underflow when ownership outlives the stage scope.
struct StageAllocationStats {
  std::uint64_t allocCount = 0;      //!< Allocations made while this stage was innermost.
  std::uint64_t freeCount = 0;       //!< Frees of blocks originally allocated in this stage.
  std::uint64_t requestedBytes = 0;  //!< Sum of requested bytes allocated in this stage.
  std::uint64_t liveBytes = 0;       //!< Currently live requested bytes owned by this stage.
  std::uint64_t peakLiveBytes = 0;   //!< Peak \ref liveBytes observed for this stage.
  std::uint64_t entryCount = 0;      //!< Number of times this stage scope was entered.
};

/// OS-reported resident memory snapshot for the current process.
struct ProcessMemoryStats {
  bool available = false;        //!< True when the current platform supplied RSS metrics.
  std::uint64_t rssBytes = 0;    //!< Current resident set size in bytes.
  std::uint64_t vmHwmBytes = 0;  //!< Peak resident set size (high-water mark) in bytes.
};

/// Complete snapshot captured by one root profiling scope.
///
/// Requested-byte counters track C++ `operator new`/`operator delete` traffic only; allocator
/// metadata, alignment padding, and direct `malloc` calls (for example inside C libraries) are
/// excluded from the heap counters and reflected only in \ref processStart and \ref processEnd.
struct MemoryProfileSnapshot {
  std::uint64_t allocationCalls = 0;
  std::uint64_t allocationBytes = 0;
  std::uint64_t freeCalls = 0;
  std::uint64_t liveBytes = 0;
  std::uint64_t peakLiveBytes = 0;
  std::uint64_t largestAllocationBytes = 0;
  std::uint64_t ignoredFrees = 0;         //!< Frees belonging to untracked or earlier generations.
  std::uint64_t stageStackOverflows = 0;  //!< Nested stage entries clamped at max depth.
  std::array<AllocationBucket, kSizeHistogramBuckets> histogram{};
  std::array<StageAllocationStats, kPipelineStageCount> stages{};
  ProcessMemoryStats processStart{};
  ProcessMemoryStats processEnd{};
};

/// Reads the current process RSS and peak RSS without allocating on the C++ heap.
[[nodiscard]] ProcessMemoryStats SampleProcessMemory() noexcept;

/// Formats a compact multi-line report containing totals, RSS, active stages, and non-empty
/// histogram buckets.
[[nodiscard]] std::string FormatMemoryProfileReport(std::string_view label,
                                                    const MemoryProfileSnapshot& snapshot);

}  // namespace donner::benchmarks::memory_profile
