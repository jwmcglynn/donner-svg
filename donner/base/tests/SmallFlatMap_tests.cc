#include "donner/base/SmallFlatMap.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>

#include "donner/base/RcString.h"

namespace donner {
namespace {

using testing::Eq;
using testing::IsNull;
using testing::NotNull;

struct alignas(64) OverAlignedPairValue {
  std::uint64_t a = 0;
  std::uint64_t b = 0;
};

struct LifetimeCounter {
  int value = 0;
  static inline int liveCount = 0;

  explicit LifetimeCounter(int v = 0) : value(v) { ++liveCount; }
  LifetimeCounter(const LifetimeCounter& other) : value(other.value) { ++liveCount; }
  LifetimeCounter(LifetimeCounter&& other) noexcept : value(other.value) { ++liveCount; }
  LifetimeCounter& operator=(const LifetimeCounter& other) {
    value = other.value;
    return *this;
  }
  LifetimeCounter& operator=(LifetimeCounter&& other) noexcept {
    value = other.value;
    return *this;
  }
  ~LifetimeCounter() { --liveCount; }
};

TEST(SmallFlatMapTest, InlineAndSpillTransitions) {
  SmallFlatMap<int, int, 4> map;
  EXPECT_TRUE(map.empty());
  EXPECT_FALSE(map.isHeapAllocated());
  EXPECT_THAT(map.capacity(), Eq(4u));

  for (int i = 0; i < 4; ++i) {
    auto [it, inserted] = map.tryEmplace(i, i * 10);
    EXPECT_TRUE(inserted);
    EXPECT_THAT(it->second, Eq(i * 10));
  }
  EXPECT_FALSE(map.isHeapAllocated());

  auto [it5, inserted5] = map.tryEmplace(4, 40);
  EXPECT_TRUE(inserted5);
  EXPECT_TRUE(map.isHeapAllocated());
  EXPECT_THAT(it5->second, Eq(40));
  EXPECT_THAT(map.size(), Eq(5u));

  for (int i = 0; i < 5; ++i) {
    ASSERT_THAT(map.findValue(i), NotNull());
    EXPECT_THAT(*map.findValue(i), Eq(i * 10));
  }
  EXPECT_THAT(map.findValue(99), IsNull());
}

TEST(SmallFlatMapTest, HeterogeneousLookupAndMoveOnlyValues) {
  SmallFlatMap<RcString, std::unique_ptr<int>, 2> map;
  map.tryEmplace(RcString("one"), std::make_unique<int>(1));
  map.tryEmplace(RcString("two"), std::make_unique<int>(2));
  EXPECT_FALSE(map.isHeapAllocated());
  map.tryEmplace(RcString("three"), std::make_unique<int>(3));
  EXPECT_TRUE(map.isHeapAllocated());

  ASSERT_THAT(map.findValue(std::string_view("two")), NotNull());
  EXPECT_THAT(**map.findValue(std::string_view("two")), Eq(2));
  EXPECT_TRUE(map.eraseOrdered(std::string_view("one")));
  EXPECT_FALSE(map.contains(std::string_view("one")));

  SmallFlatMap<RcString, std::unique_ptr<int>, 2> moved(std::move(map));
  EXPECT_TRUE(map.empty());
  const auto* three = moved.findValue(std::string_view("three"));
  ASSERT_THAT(three, NotNull());
  EXPECT_THAT(**three, Eq(3));
}

TEST(SmallFlatMapTest, TracksNonTrivialDestructionAndOverAlignedStorage) {
  LifetimeCounter::liveCount = 0;
  {
    SmallFlatMap<int, LifetimeCounter, 2> map;
    map.tryEmplace(1, 10);
    map.tryEmplace(2, 20);
    map.tryEmplace(3, 30);
    map.erase(2);
    map.insertOrAssign(3, LifetimeCounter(300));
    SmallFlatMap<int, LifetimeCounter, 2> copy(map);
    SmallFlatMap<int, LifetimeCounter, 2>& selfRef = copy;
    copy = selfRef;
    const auto* entry = copy.findValue(3);
    ASSERT_THAT(entry, NotNull());
    EXPECT_THAT(entry->value, Eq(300));
  }
  EXPECT_THAT(LifetimeCounter::liveCount, Eq(0));

  SmallFlatMap<int, OverAlignedPairValue, 2> aligned;
  for (int i = 0; i < 6; ++i) {
    auto [it, inserted] =
        aligned.tryEmplace(i, OverAlignedPairValue{static_cast<std::uint64_t>(i), 7});
    ASSERT_TRUE(inserted);
    EXPECT_THAT(reinterpret_cast<std::uintptr_t>(&it->second) % 64u, Eq(0u));
  }
}

TEST(SmallFlatMapTest, DifferentialAgainstUnorderedMap) {
  SmallFlatMap<int, int, 4> flat;
  std::unordered_map<int, int> ref;
  std::mt19937 rng(0xC0FFEEu);

  for (int step = 0; step < 500; ++step) {
    const int key = static_cast<int>(rng() % 24u);
    const int op = static_cast<int>(rng() % 4u);
    if (op == 0) {
      const int val = static_cast<int>(rng());
      EXPECT_THAT(flat.tryEmplace(key, val).second, Eq(ref.try_emplace(key, val).second));
    } else if (op == 1) {
      const int val = static_cast<int>(rng());
      EXPECT_THAT(flat.insertOrAssign(key, val).second, Eq(ref.insert_or_assign(key, val).second));
    } else if (op == 2) {
      EXPECT_THAT(flat.erase(key), Eq(ref.erase(key) > 0));
    } else {
      const auto it = ref.find(key);
      if (it == ref.end()) {
        EXPECT_THAT(flat.findValue(key), IsNull());
      } else {
        ASSERT_THAT(flat.findValue(key), NotNull());
        EXPECT_THAT(*flat.findValue(key), Eq(it->second));
      }
    }
    EXPECT_THAT(flat.size(), Eq(ref.size()));
  }
}

TEST(SmallFlatMapTest, MoveAssignmentAndHelpersAcrossInlineAndHeap) {
  SmallFlatMap<int, int, 2> inlineSrc;
  inlineSrc[1] = 11;
  EXPECT_THAT(inlineSrc.valueOr(1, -1), Eq(11));
  EXPECT_THAT(inlineSrc.valueOr(2, -1), Eq(-1));
  EXPECT_FALSE(inlineSrc.erase(99));

  SmallFlatMap<int, int, 2> heapDst;
  heapDst.reserve(6);
  heapDst[10] = 100;
  heapDst = std::move(inlineSrc);
  EXPECT_FALSE(heapDst.isHeapAllocated());
  EXPECT_THAT(heapDst.valueOr(1), Eq(11));
  EXPECT_FALSE(heapDst.contains(10));

  SmallFlatMap<int, int, 2> heapSrc;
  heapSrc[1] = 1;
  heapSrc[2] = 2;
  heapSrc[3] = 3;
  EXPECT_TRUE(heapSrc.isHeapAllocated());
  heapDst = std::move(heapSrc);
  EXPECT_TRUE(heapDst.isHeapAllocated());
  EXPECT_THAT(heapDst.eraseIf([](const auto& entry) { return entry.first % 2 == 1; }), Eq(2u));
  EXPECT_THAT(heapDst.entries().size(), Eq(1u));
  EXPECT_THAT(heapDst.valueOr(2), Eq(2));
  heapDst.clear();
  EXPECT_TRUE(heapDst.empty());
}

}  // namespace
}  // namespace donner
