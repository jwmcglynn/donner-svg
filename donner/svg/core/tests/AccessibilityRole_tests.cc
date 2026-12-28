#include "donner/svg/core/AccessibilityRole.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string_view>

#include "donner/base/tests/BaseTestUtils.h"

using testing::Eq;
using testing::Optional;

namespace donner::svg {

/// @test Every WAI-ARIA role has a token that parses to the same role.
TEST(AccessibilityRoleTests, TokensRoundTrip) {
  for (int i = 0; i < static_cast<int>(AccessibilityRole::StaticText); ++i) {
    const auto role = static_cast<AccessibilityRole>(i);
    EXPECT_THAT(ParseAccessibilityRole(ToString(role)), Optional(role));
  }
}

/// @test The output is the token.
TEST(AccessibilityRoleTests, Output) {
  EXPECT_THAT(AccessibilityRole::GraphicsDocument, ToStringIs("graphics-document"));
  EXPECT_THAT(AccessibilityRole::Alertdialog, ToStringIs("alertdialog"));
  EXPECT_THAT(AccessibilityRole::StaticText, ToStringIs("StaticText"));
}

/// @test Tokens that do not name an exposed role are rejected.
TEST(AccessibilityRoleTests, OtherTokens) {
  for (const std::string_view token :
       {"", "none", "presentation", "widget", "Button", "button ", "StaticText", "zzz"}) {
    EXPECT_THAT(ParseAccessibilityRole(token), Eq(std::nullopt)) << "token: '" << token << "'";
  }
}

}  // namespace donner::svg
