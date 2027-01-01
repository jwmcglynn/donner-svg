/**
 * Tests for \ref donner::svg::TextDecoration enum and its ostream output operator.
 */

#include "donner/svg/core/TextDecoration.h"

#include <gtest/gtest.h>

#include "donner/base/tests/BaseTestUtils.h"

namespace donner::svg {

/// @test Ostream output \c operator<< for all \ref TextDecoration values.
TEST(TextDecorationTest, OstreamOutput) {
  EXPECT_THAT(TextDecoration::None, ToStringIs("none"));
  EXPECT_THAT(TextDecoration::Underline, ToStringIs("underline"));
  EXPECT_THAT(TextDecoration::Overline, ToStringIs("overline"));
  EXPECT_THAT(TextDecoration::LineThrough, ToStringIs("line-through"));
  EXPECT_THAT(TextDecoration::Blink, ToStringIs("blink"));
  EXPECT_THAT(TextDecoration::SpellingError, ToStringIs("spelling-error"));
  EXPECT_THAT(TextDecoration::GrammarError, ToStringIs("grammar-error"));
  EXPECT_THAT(TextDecoration::Underline | TextDecoration::Blink, ToStringIs("underline blink"));
  EXPECT_FALSE(hasDrawableDecoration(TextDecoration::None));
  EXPECT_FALSE(hasDrawableDecoration(TextDecoration::Blink));
  EXPECT_TRUE(hasDrawableDecoration(TextDecoration::Underline | TextDecoration::Blink));
}

}  // namespace donner::svg
