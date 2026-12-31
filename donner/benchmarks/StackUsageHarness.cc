#include "donner/benchmarks/StackUsageHarness.h"

#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

#include "donner/base/tasks/WorkerStack.h"

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define DONNER_STACK_HARNESS_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
    __has_feature(memory_sanitizer)
#define DONNER_STACK_HARNESS_SANITIZED 1
#else
#define DONNER_STACK_HARNESS_SANITIZED 0
#endif
#else
#define DONNER_STACK_HARNESS_SANITIZED 0
#endif

#if defined(__SANITIZE_ADDRESS__)
#define DONNER_STACK_HARNESS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define DONNER_STACK_HARNESS_ASAN 1
#else
#define DONNER_STACK_HARNESS_ASAN 0
#endif
#else
#define DONNER_STACK_HARNESS_ASAN 0
#endif

namespace donner::benchmarks::stack_usage {
namespace {

constexpr std::uint8_t kStackCanaryByte = 0xA5;

struct ThreadPayload {
  std::function<void()> fn;
};

void* ThreadEntry(void* arg) {
  auto* payload = static_cast<ThreadPayload*>(arg);
  if (payload->fn) {
    payload->fn();
  }
  return nullptr;
}

std::size_t ComputeUsableStackBytes(std::size_t requestedStackBytes) {
  const auto minStack = static_cast<std::size_t>(std::max<long>(sysconf(_SC_THREAD_STACK_MIN), 0));
  const std::size_t floorBytes = std::max<std::size_t>(minStack, 64u * 1024u);
  const std::size_t clamped = std::max(requestedStackBytes, floorBytes);
  return tasks::WorkerStackSize(clamped);
}

std::size_t MeasureCanaryHighWater(const std::uint8_t* stackBottom, std::size_t usableBytes) {
  // INVARIANT: Stacks grow downward, so the lowest modified byte bounds peak stack usage.
  for (std::size_t offset = 0; offset < usableBytes; ++offset) {
    if (stackBottom[offset] != kStackCanaryByte) {
      return usableBytes - offset;
    }
  }
  return 0;
}

}  // namespace

bool IsAddressSanitizerBuild() noexcept {
  return DONNER_STACK_HARNESS_ASAN != 0;
}

StackRunResult RunOnConstrainedStack(std::size_t requestedStackBytes, std::function<void()> fn) {
  StackRunResult result;
  result.asanBuild = IsAddressSanitizerBuild();
  const std::size_t pageSize = static_cast<std::size_t>(std::max<long>(sysconf(_SC_PAGESIZE), 1));
  const std::size_t usableBytes = ComputeUsableStackBytes(requestedStackBytes);
  result.usableStackBytes = usableBytes;

  ThreadPayload payload{.fn = std::move(fn)};
  pthread_attr_t attr;
  if (pthread_attr_init(&attr) != 0) {
    return result;
  }

#if DONNER_STACK_HARNESS_SANITIZED
  // INVARIANT: Sanitizer runtimes manage pthread stack mappings and shadow metadata directly.
  if (pthread_attr_setstacksize(&attr, usableBytes) != 0) {
    pthread_attr_destroy(&attr);
    return result;
  }
  pthread_t thread{};
  const int createStatus = pthread_create(&thread, &attr, &ThreadEntry, &payload);
  pthread_attr_destroy(&attr);
  if (createStatus != 0) {
    return result;
  }
  pthread_join(thread, nullptr);
  result.started = true;
  return result;
#else
  if (usableBytes > std::numeric_limits<std::size_t>::max() - pageSize) {
    pthread_attr_destroy(&attr);
    return result;
  }
  const std::size_t totalBytes = pageSize + usableBytes;
  void* mapping =
      mmap(nullptr, totalBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) {
    pthread_attr_destroy(&attr);
    return result;
  }
  auto* base = static_cast<std::uint8_t*>(mapping);
  if (mprotect(base, pageSize, PROT_NONE) != 0) {
    munmap(mapping, totalBytes);
    pthread_attr_destroy(&attr);
    return result;
  }

  std::uint8_t* stackBottom = base + pageSize;
  std::memset(stackBottom, kStackCanaryByte, usableBytes);

  if (pthread_attr_setstack(&attr, stackBottom, usableBytes) != 0) {
    munmap(mapping, totalBytes);
    pthread_attr_destroy(&attr);
    return result;
  }

  pthread_t thread{};
  const int createStatus = pthread_create(&thread, &attr, &ThreadEntry, &payload);
  pthread_attr_destroy(&attr);
  if (createStatus != 0) {
    munmap(mapping, totalBytes);
    return result;
  }

  pthread_join(thread, nullptr);
  result.started = true;
  result.canaryUsed = true;
  result.guardPageBytes = pageSize;
  result.peakStackBytes = MeasureCanaryHighWater(stackBottom, usableBytes);

  munmap(mapping, totalBytes);
  return result;
#endif
}

}  // namespace donner::benchmarks::stack_usage
