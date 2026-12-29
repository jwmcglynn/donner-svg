#include "donner/base/VectorUtils.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <vector>

using testing::ElementsAre;
using testing::Eq;
using testing::IsEmpty;
using testing::Le;
using testing::Pointee;

namespace donner {

TEST(ReleaseSpareCapacity, KeepsTheElements) {
  std::vector<std::unique_ptr<int>> values;
  values.reserve(100);
  values.push_back(std::make_unique<int>(1));
  values.push_back(std::make_unique<int>(2));
  ReleaseSpareCapacity(values);
  EXPECT_THAT(values, ElementsAre(Pointee(1), Pointee(2)));
  EXPECT_THAT(values.capacity(), Le(4u));
}

TEST(ReleaseSpareCapacity, EmptyVectorKeepsNoMemory) {
  std::vector<int> values;
  ReleaseSpareCapacity(values);
  values.push_back(1);
  values.pop_back();
  ReleaseSpareCapacity(values);
  EXPECT_THAT(values, IsEmpty());
  EXPECT_THAT(values.capacity(), Eq(0u));
}

TEST(ReleaseSpareCapacity, RemovingOneByOneMovesFewElements) {
  constexpr std::size_t kCount = 4096;
  std::vector<int> values(kCount);
  std::size_t moved = 0;
  while (!values.empty()) {
    values.pop_back();
    const std::size_t before = values.capacity();
    ReleaseSpareCapacity(values);
    EXPECT_THAT(values.capacity(), Le(4 * values.size() + 3));
    moved += values.capacity() != before ? values.size() : 0;
  }
  EXPECT_THAT(moved, Le(kCount));
}

}  // namespace donner
