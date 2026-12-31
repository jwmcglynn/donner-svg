#include "donner/benchmarks/MemoryProfileTypes.h"

#include <bit>
#include <cerrno>
#include <limits>
#include <sstream>

#include "donner/svg/renderer/benchmarks/ProcStatusParser.h"

#if defined(__linux__)
#include <fcntl.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#endif

namespace donner::benchmarks::memory_profile {

const char* PipelineStageName(PipelineStage stage) noexcept {
  static constexpr std::array<const char*, kPipelineStageCount> kNames = {
      "other",         "xml_parse",     "css_parse",       "svg_dom", "style", "layout",
      "shape",         "text",          "shadow_tree",     "filter",  "paint", "rendering_context",
      "renderer_draw", "rerender_noop", "rerender_mutate",
  };
  const std::size_t index = static_cast<std::size_t>(stage);
  return index < kNames.size() ? kNames[index] : "unknown";
}

std::size_t BucketForAllocationSize(std::size_t requestedBytes) noexcept {
  if (requestedBytes <= 1) {
    return 0;
  }
  const std::size_t bucket = static_cast<std::size_t>(std::bit_width(requestedBytes) - 1);
  return bucket >= kSizeHistogramBuckets ? kSizeHistogramBuckets - 1 : bucket;
}

std::uint64_t BucketLowerBoundBytes(std::size_t bucketIndex) noexcept {
  if (bucketIndex == 0) {
    return 0;
  }
  if (bucketIndex >= kSizeHistogramBuckets) {
    bucketIndex = kSizeHistogramBuckets - 1;
  }
  return std::uint64_t{1} << bucketIndex;
}

namespace {

#if defined(__linux__)
/// Reads `/proc/self/status` into @p buffer using POSIX syscalls to avoid heap allocation.
std::string_view ReadProcStatus(char* buffer, std::size_t capacity) noexcept {
  const int fd = ::open("/proc/self/status", O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return {};
  }

  std::size_t used = 0;
  while (used < capacity) {
    const ssize_t count = ::read(fd, buffer + used, capacity - used);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (count == 0) {
      break;
    }
    used += static_cast<std::size_t>(count);
  }
  ::close(fd);
  return std::string_view(buffer, used);
}

/// Parses `VmRSS:` and `VmHWM:` KiB lines from `/proc/self/status` contents into @p stats.
void ParseProcStatusFields(std::string_view contents, ProcessMemoryStats& stats) noexcept {
  constexpr std::uint64_t kMaxKiB = std::numeric_limits<std::uint64_t>::max() / 1024u;
  std::size_t lineStart = 0;
  while (lineStart < contents.size()) {
    const std::size_t newline = contents.find('\n', lineStart);
    const std::size_t lineEnd = newline == std::string_view::npos ? contents.size() : newline;
    const std::string_view line = contents.substr(lineStart, lineEnd - lineStart);
    if (const auto rssKiB = ParseProcStatusKilobytes(line, "VmRSS:");
        rssKiB && *rssKiB <= kMaxKiB) {
      stats.rssBytes = *rssKiB * 1024u;
      stats.available = true;
    } else if (const auto hwmKiB = ParseProcStatusKilobytes(line, "VmHWM:");
               hwmKiB && *hwmKiB <= kMaxKiB) {
      stats.vmHwmBytes = *hwmKiB * 1024u;
      stats.available = true;
    }
    if (newline == std::string_view::npos) {
      break;
    }
    lineStart = newline + 1;
  }
}
#endif

}  // namespace

ProcessMemoryStats SampleProcessMemory() noexcept {
  ProcessMemoryStats stats;
#if defined(__linux__)
  // INVARIANT: Read into a stack buffer so sampling inside a profiling scope does zero heap allocs.
  char buffer[4096];
  ParseProcStatusFields(ReadProcStatus(buffer, sizeof(buffer)), stats);
#elif defined(__APPLE__)
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                &count) == KERN_SUCCESS) {
    stats.available = true;
    stats.rssBytes = static_cast<std::uint64_t>(info.resident_size);
    stats.vmHwmBytes = static_cast<std::uint64_t>(info.resident_size_max);
  }
#endif
  return stats;
}

std::string FormatMemoryProfileReport(std::string_view label,
                                      const MemoryProfileSnapshot& snapshot) {
  std::ostringstream out;
  out << "MEM_PROFILE label=" << label << " calls=" << snapshot.allocationCalls
      << " bytes=" << snapshot.allocationBytes << " frees=" << snapshot.freeCalls
      << " live_bytes=" << snapshot.liveBytes << " peak_live_bytes=" << snapshot.peakLiveBytes
      << " largest_bytes=" << snapshot.largestAllocationBytes
      << " ignored_frees=" << snapshot.ignoredFrees
      << " stage_overflows=" << snapshot.stageStackOverflows
      << " rss_avail=" << (snapshot.processEnd.available ? 1 : 0)
      << " rss_end=" << snapshot.processEnd.rssBytes
      << " vmhwm_end=" << snapshot.processEnd.vmHwmBytes << '\n';

  for (std::size_t i = 0; i < kPipelineStageCount; ++i) {
    const StageAllocationStats& stage = snapshot.stages[i];
    if (stage.allocCount == 0 && stage.entryCount == 0) {
      continue;
    }
    out << "MEM_STAGE label=" << label
        << " stage=" << PipelineStageName(static_cast<PipelineStage>(i))
        << " entries=" << stage.entryCount << " calls=" << stage.allocCount
        << " frees=" << stage.freeCount << " bytes=" << stage.requestedBytes
        << " live_bytes=" << stage.liveBytes << " peak_live_bytes=" << stage.peakLiveBytes << '\n';
  }

  for (std::size_t i = 0; i < kSizeHistogramBuckets; ++i) {
    const AllocationBucket& bucket = snapshot.histogram[i];
    if (bucket.allocCount == 0) {
      continue;
    }
    out << "MEM_BUCKET label=" << label << " bucket=" << i
        << " min_bytes=" << BucketLowerBoundBytes(i) << " calls=" << bucket.allocCount
        << " bytes=" << bucket.requestedBytes << " live_bytes=" << bucket.liveBytes
        << " peak_live_bytes=" << bucket.peakLiveBytes << '\n';
  }

  return out.str();
}

}  // namespace donner::benchmarks::memory_profile
