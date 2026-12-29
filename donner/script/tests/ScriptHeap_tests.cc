#include "donner/script/ScriptHeap.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace donner::script {
namespace {

using testing::Each;
using testing::Eq;
using testing::Gt;
using testing::IsNull;
using testing::Lt;
using testing::NotNull;

TEST(ScriptHeap, CountsAndReleasesBlocks) {
  ScriptHeap heap(1024);
  void* first = heap.allocate(100);
  void* second = heap.allocate(50);
  ASSERT_THAT(first, NotNull());
  ASSERT_THAT(second, NotNull());
  EXPECT_THAT(ScriptHeap::SizeOf(first), Eq(100u));
  EXPECT_THAT(ScriptHeap::SizeOf(nullptr), Eq(0u));
  EXPECT_THAT(heap.used(), Gt(150u));

  heap.release(first);
  heap.release(second);
  heap.release(nullptr);

  EXPECT_THAT(heap.used(), Eq(0u));
  EXPECT_FALSE(heap.limitReached());
}

TEST(ScriptHeap, GoesPastTheLimitAndSaysSoOnce) {
  int calls = 0;
  ScriptHeap heap(1024, [&calls] { ++calls; });
  EXPECT_THAT(heap.allocate(900), NotNull());
  EXPECT_FALSE(heap.limitReached());
  EXPECT_THAT(calls, Eq(0));

  void* block = heap.allocate(900);
  EXPECT_THAT(block, NotNull());
  EXPECT_TRUE(heap.limitReached());
  EXPECT_THAT(heap.used(), Gt(1800u));
  EXPECT_THAT(calls, Eq(1));

  EXPECT_THAT(heap.reallocate(block, 1000), NotNull());
  EXPECT_THAT(heap.allocateZeroed(10, 10), NotNull());
  EXPECT_THAT(calls, Eq(1));
}

/// @test The compiler of the engine grows lists by half of their size and does not check each step.
TEST(ScriptHeap, LetsABlockThatIsLargerThanTheLimitGrow) {
  ScriptHeap heap(1024);
  void* block = heap.allocate(1000);
  for (std::size_t size = 1500; size < 1'000'000; size += size / 2) {
    block = heap.reallocate(block, size);
    ASSERT_THAT(block, NotNull()) << size;
  }
}

TEST(ScriptHeap, RefusesABlockThatIsLargerThanTheLimit) {
  ScriptHeap heap(1024);
  EXPECT_THAT(heap.allocate(1025), IsNull());
  EXPECT_TRUE(heap.limitReached());
  EXPECT_THAT(heap.used(), Eq(0u));

  EXPECT_THAT(heap.allocate(100), NotNull());
  EXPECT_TRUE(heap.limitReached()) << "The limit must stay reached after a later success";
}

TEST(ScriptHeap, RefusesSizesThatOverflow) {
  constexpr std::size_t kMaximum = std::numeric_limits<std::size_t>::max();
  ScriptHeap heap(kMaximum);
  EXPECT_THAT(heap.allocate(kMaximum), IsNull());
  EXPECT_THAT(heap.allocateZeroed(kMaximum / 2, 3), IsNull());
  EXPECT_THAT(heap.used(), Eq(0u));

  void* block = heap.allocate(8);
  ASSERT_THAT(block, NotNull());
  const std::size_t used = heap.used();
  EXPECT_THAT(heap.reallocate(block, kMaximum), IsNull());
  EXPECT_THAT(heap.used(), Eq(used));
}

TEST(ScriptHeap, ZeroesArrays) {
  ScriptHeap heap(1024);
  auto* values = static_cast<std::uint8_t*>(heap.allocateZeroed(8, 4));
  ASSERT_THAT(values, NotNull());
  EXPECT_THAT(std::vector<std::uint8_t>(values, values + 32), Each(Eq(0)));
}

TEST(ScriptHeap, ReallocateKeepsTheContentAndTheOtherBlocks) {
  ScriptHeap heap(4096);
  void* before = heap.allocate(16);
  auto* block = static_cast<char*>(heap.reallocate(nullptr, 6));
  void* after = heap.allocate(16);
  std::memcpy(block, "hello", 6);
  const std::size_t used = heap.used();

  block = static_cast<char*>(heap.reallocate(block, 1000));
  ASSERT_THAT(block, NotNull());
  EXPECT_STREQ(block, "hello");
  EXPECT_THAT(heap.used(), Eq(used + 994));

  block = static_cast<char*>(heap.reallocate(block, 6));
  EXPECT_STREQ(block, "hello");
  EXPECT_THAT(heap.used(), Eq(used));

  heap.release(before);
  heap.release(after);
  heap.release(block);
  EXPECT_THAT(heap.used(), Eq(0u));
}

TEST(ScriptHeap, ReallocateThatIsRefusedKeepsTheBlock) {
  ScriptHeap heap(1024);
  auto* block = static_cast<char*>(heap.allocate(6));
  std::memcpy(block, "hello", 6);
  const std::size_t used = heap.used();

  EXPECT_THAT(heap.reallocate(block, 2000), IsNull());

  EXPECT_STREQ(block, "hello");
  EXPECT_THAT(heap.used(), Eq(used));
  EXPECT_TRUE(heap.limitReached());
}

TEST(ScriptHeap, ReleaseAllReleasesEveryBlock) {
  ScriptHeap heap(4096);
  for (int i = 0; i < 10; ++i) {
    EXPECT_THAT(heap.allocate(10), NotNull());
  }
  heap.releaseAll();
  EXPECT_THAT(heap.used(), Eq(0u));
  EXPECT_THAT(heap.allocate(10), NotNull());
  EXPECT_THAT(heap.used(), Lt(100u));
}

}  // namespace
}  // namespace donner::script
