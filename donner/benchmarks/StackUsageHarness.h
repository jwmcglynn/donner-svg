#pragma once
/// @file
/// Constrained-stack pthread runner with canary high-water-mark measurement.
///
/// Uses a dedicated `mmap` stack with a `PROT_NONE` guard page and `0xA5` canary fill on non-ASan
/// builds so peak stack consumption is measured accurately without modifying production code.
/// Under AddressSanitizer, falls back to `pthread_attr_setstacksize` and reports whether ASan was
/// active so tests apply separate non-ASan and ASan stack budgets.
///
/// Uses no C++ exceptions, no `std::any`, and no global allocator overrides.

#include <cstddef>
#include <functional>

namespace donner::benchmarks::stack_usage {

/// Result of running one callable on a constrained-stack thread.
struct StackRunResult {
  bool started = false;              //!< True if the worker thread started and completed.
  bool asanBuild = false;            //!< True when compiled with AddressSanitizer.
  bool canaryUsed = false;           //!< True when byte-level canary scanning ran.
  std::size_t guardPageBytes = 0;    //!< Size of the `PROT_NONE` guard page below the stack.
  std::size_t usableStackBytes = 0;  //!< Usable stack size granted to the thread.
  std::size_t peakStackBytes = 0;    //!< Measured peak stack bytes consumed (0 if unavailable).
};

/// Returns true if the current translation unit was compiled with AddressSanitizer.
[[nodiscard]] bool IsAddressSanitizerBuild() noexcept;

/// Runs \p fn on a fresh pthread with a constrained stack of at least \p requestedStackBytes
/// (rounded up to whole pages and clamped to the platform minimum and 64 KiB floor).
///
/// @param requestedStackBytes Desired usable stack size in bytes (for example 256 KiB or 512 KiB).
/// @param fn Callable to invoke on the constrained-stack thread. Must not throw.
/// @return Measurement record describing whether the thread ran and its peak stack usage.
[[nodiscard]] StackRunResult RunOnConstrainedStack(std::size_t requestedStackBytes,
                                                   std::function<void()> fn);

}  // namespace donner::benchmarks::stack_usage
