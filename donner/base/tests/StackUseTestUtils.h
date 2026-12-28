#pragma once
/// @file

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <span>
#include <vector>

namespace donner {

/// The stack of the thread that \ref StackBytesUsedBy measures.
class MeasuredStack {
public:
  /// Bytes in a page of the stack. It is at least as large as a memory page on each platform.
  static constexpr std::size_t kPageBytes = 16 * 1024;

  /// Pages in the stack, 32 MiB in total. Work that recurses too often gives a large number instead
  /// of reaching the end.
  static constexpr std::size_t kPages = 2048;

  MeasuredStack() {
    Page unused;
    unused.bytes.fill(kUnused);
    pages_.assign(kPages, unused);
  }

  /**
   * Forget the stack use so far. Call this from the measured thread, after preparation that must
   * not count.
   *
   * It marks the free part of the stack as unused again, except for one page that it can use
   * itself.
   */
  [[gnu::noinline]] void restart() {
    const auto* frame = static_cast<const unsigned char*>(__builtin_frame_address(0));
    const auto freeBytes = static_cast<std::size_t>(frame - bytes().data());
    std::ranges::fill(bytes().first(freeBytes - kPageBytes), kUnused);
  }

  /// All bytes of the stack, the lowest address first.
  std::span<unsigned char> bytes() {
    return {reinterpret_cast<unsigned char*>(pages_.data()), kPages * kPageBytes};
  }

  /// How much of the stack was written. The stack grows down, so the first changed byte is the
  /// deepest one.
  std::size_t usedBytes() {
    const std::span<unsigned char> all = bytes();
    const auto deepest =
        std::ranges::find_if(all, [](unsigned char byte) { return byte != kUnused; });
    return static_cast<std::size_t>(all.end() - deepest);
  }

private:
  static constexpr unsigned char kUnused = 0xA5;

  struct alignas(kPageBytes) Page {
    std::array<unsigned char, kPageBytes> bytes;
  };

  std::vector<Page> pages_;
};

/**
 * Run \p work on a new thread and return how much of the thread's stack was written.
 *
 * A document may only be used on the thread that creates it, so \p work must also parse and destroy
 * the documents it uses. It can leave the parsing out with \ref MeasuredStack::restart.
 *
 * @param work Work to measure. It receives the stack that it runs on.
 */
inline std::size_t StackBytesUsedBy(const std::function<void(MeasuredStack& stack)>& work) {
  struct Run {
    const std::function<void(MeasuredStack&)>& work;
    MeasuredStack stack;
  };
  Run run{.work = work};
  const auto entry = [](void* argument) -> void* {
    auto& state = *static_cast<Run*>(argument);
    state.work(state.stack);
    return nullptr;
  };

  const std::span<unsigned char> bytes = run.stack.bytes();
  pthread_attr_t attributes;
  EXPECT_THAT(pthread_attr_init(&attributes), testing::Eq(0));
  EXPECT_THAT(pthread_attr_setstack(&attributes, bytes.data(), bytes.size()), testing::Eq(0));
  pthread_t thread;
  const int started = pthread_create(&thread, &attributes, entry, &run);
  pthread_attr_destroy(&attributes);
  EXPECT_THAT(started, testing::Eq(0));
  if (started == 0) {
    EXPECT_THAT(pthread_join(thread, nullptr), testing::Eq(0));
  }
  return run.stack.usedBytes();
}

}  // namespace donner
