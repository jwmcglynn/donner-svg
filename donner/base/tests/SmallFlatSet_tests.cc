#include "donner/base/SmallFlatSet.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <random>
#include <string_view>
#include <unordered_set>

#include "donner/base/RcString.h"

namespace donner {
namespace {

using testing::Eq;

TEST(SmallFlatSetTest, InlineSpillAndHeterogeneousLookup) {
  SmallFlatSet<RcString, 3> set;
  EXPECT_TRUE(set.empty());
  EXPECT_FALSE(set.isHeapAllocated());

  EXPECT_TRUE(set.insert(RcString("a")));
  EXPECT_FALSE(set.insert(RcString("a")));
  EXPECT_TRUE(set.insert(RcString("b")));
  EXPECT_TRUE(set.insert(RcString("c")));
  EXPECT_FALSE(set.isHeapAllocated());

  EXPECT_TRUE(set.insert(RcString("d")));
  EXPECT_TRUE(set.isHeapAllocated());
  EXPECT_TRUE(set.contains(std::string_view("b")));
  EXPECT_FALSE(set.contains(std::string_view("z")));
  EXPECT_TRUE(set.eraseOrdered(std::string_view("b")));
  EXPECT_FALSE(set.contains(std::string_view("b")));
  EXPECT_THAT(set.values(), testing::ElementsAre(RcString("a"), RcString("c"), RcString("d")));
  EXPECT_THAT(set.size(), Eq(3u));
}

TEST(SmallFlatSetTest, DifferentialAgainstUnorderedSet) {
  SmallFlatSet<int, 4> flat;
  std::unordered_set<int> ref;
  std::mt19937 rng(0x12345678u);

  for (int step = 0; step < 400; ++step) {
    const int key = static_cast<int>(rng() % 20u);
    const int op = static_cast<int>(rng() % 3u);
    if (op == 0) {
      EXPECT_THAT(flat.insert(key), Eq(ref.insert(key).second));
    } else if (op == 1) {
      EXPECT_THAT(flat.erase(key), Eq(ref.erase(key) > 0));
    } else {
      EXPECT_THAT(flat.contains(key), Eq(ref.contains(key)));
    }
    EXPECT_THAT(flat.size(), Eq(ref.size()));
  }
}

TEST(SmallFlatSetTest, CopyMoveEraseIfAndClear) {
  SmallFlatSet<int, 2> set;
  set.insert(1);
  set.insert(2);
  set.insert(3);
  EXPECT_TRUE(set.isHeapAllocated());
  EXPECT_FALSE(set.erase(99));
  EXPECT_THAT(set.eraseIf([](int v) { return v == 2; }), Eq(1u));

  SmallFlatSet<int, 2> copy(set);
  SmallFlatSet<int, 2> moved;
  moved = std::move(copy);
  EXPECT_THAT(moved.values(), testing::UnorderedElementsAre(1, 3));
  moved.clear();
  EXPECT_TRUE(moved.empty());
  EXPECT_THAT(moved.find(1), Eq(moved.end()));
}

}  // namespace
}  // namespace donner
