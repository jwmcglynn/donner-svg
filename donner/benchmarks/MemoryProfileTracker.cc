#include "donner/benchmarks/MemoryProfileTracker.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

namespace donner::benchmarks::memory_profile {
namespace {

// INVARIANT: Constant-initialized globals prevent dynamic-init guard recursion inside operator new.
constinit std::atomic_flag gTrackerLock = ATOMIC_FLAG_INIT;
constinit bool gEnabled = false;
constinit std::uint64_t gGeneration = 0;
constinit MemoryProfileSnapshot gSnapshot{};

constinit thread_local std::uint8_t tStageStack[kMaxStageStackDepth] = {};
constinit thread_local std::size_t tStageDepth = 0;

class TrackerLock {
public:
  TrackerLock() noexcept {
    while (gTrackerLock.test_and_set(std::memory_order_acquire)) {}
  }

  TrackerLock(const TrackerLock&) = delete;
  TrackerLock& operator=(const TrackerLock&) = delete;

  ~TrackerLock() noexcept { gTrackerLock.clear(std::memory_order_release); }
};

struct AllocationHeader {
  void* rawAllocation = nullptr;
  std::size_t requestedSize = 0;
  std::uint64_t generation = 0;
  std::uint8_t stage = static_cast<std::uint8_t>(PipelineStage::Other);
};

std::uint8_t CurrentStageIndex() noexcept {
  if (tStageDepth == 0) {
    return static_cast<std::uint8_t>(PipelineStage::Other);
  }
  return tStageStack[tStageDepth - 1];
}

AllocationHeader RecordAllocation(std::size_t requestedSize) noexcept {
  const std::uint8_t stage = CurrentStageIndex();
  AllocationHeader meta{};
  meta.requestedSize = requestedSize;
  meta.stage = stage;

  const TrackerLock lock;
  if (!gEnabled) {
    return meta;
  }

  ++gSnapshot.allocationCalls;
  gSnapshot.allocationBytes += requestedSize;
  gSnapshot.liveBytes += requestedSize;
  gSnapshot.peakLiveBytes = std::max(gSnapshot.peakLiveBytes, gSnapshot.liveBytes);
  gSnapshot.largestAllocationBytes =
      std::max(gSnapshot.largestAllocationBytes, static_cast<std::uint64_t>(requestedSize));

  AllocationBucket& bucket = gSnapshot.histogram[BucketForAllocationSize(requestedSize)];
  ++bucket.allocCount;
  bucket.requestedBytes += requestedSize;
  bucket.liveBytes += requestedSize;
  bucket.peakLiveBytes = std::max(bucket.peakLiveBytes, bucket.liveBytes);

  StageAllocationStats& stageStats = gSnapshot.stages[stage];
  ++stageStats.allocCount;
  stageStats.requestedBytes += requestedSize;
  stageStats.liveBytes += requestedSize;
  stageStats.peakLiveBytes = std::max(stageStats.peakLiveBytes, stageStats.liveBytes);

  meta.generation = gGeneration;
  return meta;
}

void RecordFree(const AllocationHeader& header) noexcept {
  const TrackerLock lock;
  if (!gEnabled) {
    return;
  }
  if (header.generation == 0 || header.generation != gGeneration) {
    ++gSnapshot.ignoredFrees;
    return;
  }

  ++gSnapshot.freeCalls;
  gSnapshot.liveBytes -= header.requestedSize;

  AllocationBucket& bucket = gSnapshot.histogram[BucketForAllocationSize(header.requestedSize)];
  bucket.liveBytes -= header.requestedSize;

  const std::size_t stageIndex =
      header.stage < kPipelineStageCount ? header.stage : static_cast<std::size_t>(0);
  StageAllocationStats& stageStats = gSnapshot.stages[stageIndex];
  ++stageStats.freeCount;
  stageStats.liveBytes -= header.requestedSize;
}

void* AllocateAligned(std::size_t size, std::size_t alignment) noexcept {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    return nullptr;
  }
  const std::size_t actualSize = size == 0 ? 1 : size;
  alignment = std::max(alignment, alignof(AllocationHeader));
  if (alignment > std::numeric_limits<std::size_t>::max() - sizeof(AllocationHeader) ||
      actualSize > std::numeric_limits<std::size_t>::max() - sizeof(AllocationHeader) - alignment) {
    return nullptr;
  }

  void* raw = std::malloc(actualSize + sizeof(AllocationHeader) + alignment);
  if (raw == nullptr) {
    return nullptr;
  }

  const std::uintptr_t start = reinterpret_cast<std::uintptr_t>(raw) + sizeof(AllocationHeader);
  const std::uintptr_t aligned = (start + alignment - 1) & ~(alignment - 1);
  auto* header = reinterpret_cast<AllocationHeader*>(aligned) - 1;
  AllocationHeader meta = RecordAllocation(size);
  meta.rawAllocation = raw;
  std::memcpy(header, &meta, sizeof(meta));
  return reinterpret_cast<void*>(aligned);
}

void* Allocate(std::size_t size) noexcept {
  return AllocateAligned(size, alignof(std::max_align_t));
}

void Deallocate(void* ptr) noexcept {
  if (ptr == nullptr) {
    return;
  }
  AllocationHeader header{};
  std::memcpy(&header, static_cast<AllocationHeader*>(ptr) - 1, sizeof(header));
  RecordFree(header);
  std::free(header.rawAllocation);
}

}  // namespace

MemoryProfileScope::MemoryProfileScope() noexcept {
  const ProcessMemoryStats start = SampleProcessMemory();
  const TrackerLock lock;
  if (gEnabled) {
    std::abort();
  }
  ++gGeneration;
  if (gGeneration == 0) {
    ++gGeneration;
  }
  gSnapshot = {};
  gSnapshot.processStart = start;
  gEnabled = true;
}

MemoryProfileScope::~MemoryProfileScope() noexcept {
  (void)stop();
}

MemoryProfileSnapshot MemoryProfileScope::stop() noexcept {
  if (!stopped_) {
    const ProcessMemoryStats end = SampleProcessMemory();
    const TrackerLock lock;
    gSnapshot.processEnd = end;
    gEnabled = false;
    snapshot_ = gSnapshot;
    stopped_ = true;
  }
  return snapshot_;
}

PipelineStageScope::PipelineStageScope(PipelineStage stage) noexcept {
  const std::uint8_t stageIndex = static_cast<std::size_t>(stage) < kPipelineStageCount
                                      ? static_cast<std::uint8_t>(stage)
                                      : static_cast<std::uint8_t>(PipelineStage::Other);
  if (tStageDepth < kMaxStageStackDepth) {
    tStageStack[tStageDepth++] = stageIndex;
    pushed_ = true;
    const TrackerLock lock;
    if (gEnabled) {
      ++gSnapshot.stages[stageIndex].entryCount;
    }
  } else {
    const TrackerLock lock;
    if (gEnabled) {
      ++gSnapshot.stageStackOverflows;
    }
  }
}

PipelineStageScope::~PipelineStageScope() noexcept {
  if (pushed_ && tStageDepth > 0) {
    --tStageDepth;
  }
}

}  // namespace donner::benchmarks::memory_profile

void* operator new(std::size_t size) {
  if (void* ptr = donner::benchmarks::memory_profile::Allocate(size)) {
    return ptr;
  }
  std::abort();
}

void* operator new[](std::size_t size) {
  if (void* ptr = donner::benchmarks::memory_profile::Allocate(size)) {
    return ptr;
  }
  std::abort();
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  return donner::benchmarks::memory_profile::Allocate(size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  return donner::benchmarks::memory_profile::Allocate(size);
}

void* operator new(std::size_t size, std::align_val_t alignment) {
  if (void* ptr = donner::benchmarks::memory_profile::AllocateAligned(
          size, static_cast<std::size_t>(alignment))) {
    return ptr;
  }
  std::abort();
}

void* operator new[](std::size_t size, std::align_val_t alignment) {
  if (void* ptr = donner::benchmarks::memory_profile::AllocateAligned(
          size, static_cast<std::size_t>(alignment))) {
    return ptr;
  }
  std::abort();
}

void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
  return donner::benchmarks::memory_profile::AllocateAligned(size,
                                                             static_cast<std::size_t>(alignment));
}

void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
  return donner::benchmarks::memory_profile::AllocateAligned(size,
                                                             static_cast<std::size_t>(alignment));
}

void operator delete(void* ptr) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete[](void* ptr) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete(void* ptr, const std::nothrow_t&) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete[](void* ptr, const std::nothrow_t&) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete(void* ptr, std::align_val_t) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete[](void* ptr, std::align_val_t) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}

void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept {
  donner::benchmarks::memory_profile::Deallocate(ptr);
}
