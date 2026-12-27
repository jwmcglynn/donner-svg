/**
 * Tests for \ref donner::svg::WritingMode enum, its ostream output operator, and
 * \ref donner::svg::isVertical.
 */

#include "donner/svg/core/WritingMode.h"

#include <gtest/gtest.h>

#include "donner/base/tests/BaseTestUtils.h"

namespace donner::svg {

/// @test Ostream output \c operator<< for all \ref WritingMode values.
TEST(WritingModeTest, OstreamOutput) {
  EXPECT_THAT(WritingMode::HorizontalTb, ToStringIs("horizontal-tb"));
  EXPECT_THAT(WritingMode::VerticalRl, ToStringIs("vertical-rl"));
  EXPECT_THAT(WritingMode::VerticalLr, ToStringIs("vertical-lr"));
  EXPECT_THAT(WritingMode::SidewaysRl, ToStringIs("sideways-rl"));
  EXPECT_THAT(WritingMode::SidewaysLr, ToStringIs("sideways-lr"));
}

/// @test \ref isVertical and sideways writing-mode predicates return correct results.
TEST(WritingModeTest, IsVertical) {
  EXPECT_FALSE(isVertical(WritingMode::HorizontalTb));
  EXPECT_TRUE(isVertical(WritingMode::VerticalRl));
  EXPECT_TRUE(isVertical(WritingMode::VerticalLr));
  EXPECT_TRUE(isVertical(WritingMode::SidewaysRl));
  EXPECT_TRUE(isVertical(WritingMode::SidewaysLr));

  EXPECT_FALSE(isSidewaysWritingMode(WritingMode::HorizontalTb));
  EXPECT_FALSE(isSidewaysWritingMode(WritingMode::VerticalRl));
  EXPECT_FALSE(isSidewaysWritingMode(WritingMode::VerticalLr));
  EXPECT_TRUE(isSidewaysWritingMode(WritingMode::SidewaysRl));
  EXPECT_TRUE(isSidewaysWritingMode(WritingMode::SidewaysLr));

  EXPECT_FALSE(isBlockFlowRightToLeft(WritingMode::HorizontalTb));
  EXPECT_TRUE(isBlockFlowRightToLeft(WritingMode::VerticalRl));
  EXPECT_FALSE(isBlockFlowRightToLeft(WritingMode::VerticalLr));
  EXPECT_TRUE(isBlockFlowRightToLeft(WritingMode::SidewaysRl));
  EXPECT_FALSE(isBlockFlowRightToLeft(WritingMode::SidewaysLr));
}

}  // namespace donner::svg
