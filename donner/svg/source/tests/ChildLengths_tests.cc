#include "donner/svg/source/ChildLengths.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#include "donner/base/EcsRegistry.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::Le;
using testing::Optional;

class ChildLengthsTest : public testing::Test {
protected:
  Registry registry_;
  Entity a_ = registry_.create();
  Entity b_ = registry_.create();
  Entity c_ = registry_.create();
  Entity other_ = registry_.create();
  ChildLengths list_;
};

TEST_F(ChildLengthsTest, AnEmptyListHasNoLength) {
  EXPECT_THAT(list_.lengthBefore(a_), Optional(Eq(0u)));
}

TEST_F(ChildLengthsTest, InsertsInFrontOfTheReferenceOrAtTheEnd) {
  list_.append(a_, 1);
  list_.insertBefore(b_, 10, a_);
  list_.insertBefore(c_, 100, other_);

  EXPECT_THAT(list_.lengthBefore(b_), Optional(Eq(0u)));
  EXPECT_THAT(list_.lengthBefore(a_), Optional(Eq(10u)));
  EXPECT_THAT(list_.lengthBefore(c_), Optional(Eq(11u)));
  EXPECT_THAT(list_.lengthBefore(other_), Optional(Eq(111u)));
}

TEST_F(ChildLengthsTest, ARemovedChildCanBeInsertedAgain) {
  list_.append(a_, 1);
  list_.append(b_, 10);
  list_.append(c_, 100);
  list_.remove(a_);
  EXPECT_THAT(list_.lengthBefore(c_), Optional(Eq(10u)));

  list_.insertBefore(a_, 5, c_);

  EXPECT_THAT(list_.lengthBefore(b_), Optional(Eq(0u)));
  EXPECT_THAT(list_.lengthBefore(a_), Optional(Eq(10u)));
  EXPECT_THAT(list_.lengthBefore(c_), Optional(Eq(15u)));
}

TEST_F(ChildLengthsTest, AnUnknownLengthCountsOnlyForThoseBehindIt) {
  list_.append(a_, 1);
  list_.append(b_, std::nullopt);
  list_.append(c_, 100);

  EXPECT_THAT(list_.lengthBefore(b_), Optional(Eq(1u)));
  EXPECT_THAT(list_.lengthBefore(c_), Eq(std::nullopt));
  EXPECT_THAT(list_.lengthBefore(other_), Eq(std::nullopt));

  list_.remove(b_);
  EXPECT_THAT(list_.lengthBefore(c_), Optional(Eq(1u)));
}

TEST_F(ChildLengthsTest, LengthsCanGrowAndShrink) {
  list_.append(a_, 5);
  list_.append(b_, 10);
  list_.addLength(a_, 3);
  EXPECT_THAT(list_.lengthBefore(b_), Optional(Eq(8u)));

  list_.addLength(a_, std::size_t(0) - 6);

  EXPECT_THAT(list_.lengthBefore(b_), Optional(Eq(2u)));
}

/// Compares many changes at arbitrary places with a plain list.
TEST_F(ChildLengthsTest, MatchesAPlainListAfterManyChanges) {
  std::mt19937 random(1);
  std::vector<std::pair<Entity, std::size_t>> expected;
  for (int i = 0; i < 500; ++i) {
    SCOPED_TRACE(i);
    const std::size_t place = random() % (expected.size() + 1);
    if (place < expected.size() && random() % 3 == 0) {
      list_.remove(expected[place].first);
      expected.erase(expected.begin() + static_cast<std::ptrdiff_t>(place));
    } else {
      const Entity child = registry_.create();
      const std::size_t length = random() % 100;
      list_.insertBefore(child, length, place < expected.size() ? expected[place].first : other_);
      expected.insert(expected.begin() + static_cast<std::ptrdiff_t>(place), {child, length});
    }

    const std::size_t checked = random() % (expected.size() + 1);
    std::size_t before = 0;
    for (std::size_t j = 0; j < checked; ++j) {
      before += expected[j].second;
    }
    ASSERT_THAT(list_.lengthBefore(checked < expected.size() ? expected[checked].first : other_),
                Optional(Eq(before)));
  }
}

TEST_F(ChildLengthsTest, TheNumberOfStepsGrowsWithTheNumberOfChanges) {
  const auto stepsFor = [this](std::size_t count) {
    ChildLengths list;
    std::vector<Entity> children;
    for (std::size_t i = 0; i < count; ++i) {
      children.push_back(registry_.create());
      list.append(children.back(), 1);
    }
    std::shuffle(children.begin(), children.end(), std::mt19937(1));
    for (const Entity child : children) {
      (void)list.lengthBefore(child);
      list.insertBefore(registry_.create(), 1, child);
      list.remove(child);
    }
    return list.steps();
  };

  EXPECT_THAT(stepsFor(1600), Le(8 * stepsFor(400)));
}

}  // namespace
}  // namespace donner::svg::source
