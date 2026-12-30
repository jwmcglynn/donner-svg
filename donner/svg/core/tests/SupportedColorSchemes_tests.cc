/**
 * Tests for \ref donner::svg::SupportedColorSchemes.
 */

#include "donner/svg/core/SupportedColorSchemes.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <utility>
#include <vector>

#include "donner/base/tests/BaseTestUtils.h"

namespace donner::svg {

using css::ColorScheme;
using testing::ElementsAre;
using testing::Eq;
using testing::IsNull;
using testing::Ne;
using testing::Pointee;

namespace {

SupportedColorSchemes Schemes(std::vector<RcString> names, bool only = false) {
  return SupportedColorSchemes::FromNames(std::move(names), only);
}

}  // namespace

/// @test Ostream output \c operator<<.
TEST(SupportedColorSchemesTest, OstreamOutput) {
  EXPECT_THAT(SupportedColorSchemes(), ToStringIs("normal"));
  EXPECT_THAT(Schemes({"light"}), ToStringIs("light"));
  EXPECT_THAT(Schemes({"DARK"}), ToStringIs("dark"));
  EXPECT_THAT(Schemes({"light", "dark"}), ToStringIs("light dark"));
  EXPECT_THAT(Schemes({"dark", "light"}), ToStringIs("dark light"));
  EXPECT_THAT(Schemes({"light"}, true), ToStringIs("light only"));
  EXPECT_THAT(Schemes({"dark", "Sepia"}), ToStringIs("dark Sepia"));
  EXPECT_THAT(Schemes({"light", "light"}, true), ToStringIs("light light only"));
}

/// @test The used scheme for each preference.
TEST(SupportedColorSchemesTest, UsedScheme) {
  struct Case {
    SupportedColorSchemes schemes;
    ColorScheme preferLight;
    ColorScheme preferDark;
    bool hasSupportedScheme = true;
  };
  const Case cases[] = {
      {{}, ColorScheme::Light, ColorScheme::Light, false},
      {Schemes({"light"}), ColorScheme::Light, ColorScheme::Light},
      {Schemes({"dark"}), ColorScheme::Dark, ColorScheme::Dark},
      {Schemes({"DARK"}, true), ColorScheme::Dark, ColorScheme::Dark},
      {Schemes({"light", "dark"}), ColorScheme::Light, ColorScheme::Dark},
      {Schemes({"dark", "light"}), ColorScheme::Light, ColorScheme::Dark},
      {Schemes({"sepia", "dark"}), ColorScheme::Dark, ColorScheme::Dark},
      {Schemes({"light", "sepia", "dark"}), ColorScheme::Light, ColorScheme::Dark},
      {Schemes({"dark", "dark", "light"}), ColorScheme::Light, ColorScheme::Dark},
      {Schemes({"sepia"}), ColorScheme::Light, ColorScheme::Light, false},
  };
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testing::PrintToString(testCase.schemes));
    EXPECT_EQ(testCase.schemes.usedScheme(ColorScheme::Light), testCase.preferLight);
    EXPECT_EQ(testCase.schemes.usedScheme(ColorScheme::Dark), testCase.preferDark);
    EXPECT_THAT(
        testCase.schemes.supportedScheme(ColorScheme::Dark),
        Eq(testCase.hasSupportedScheme ? std::optional(testCase.preferDark) : std::nullopt));
    EXPECT_THAT(testCase.schemes.dependsOnPreference(),
                Eq(testCase.preferLight != testCase.preferDark));
  }
}

/// @test Only a list with an unknown or a repeated name allocates.
TEST(SupportedColorSchemesTest, KeepsNamesOnlyIfNeeded) {
  EXPECT_THAT(SupportedColorSchemes().names, IsNull());
  EXPECT_THAT(Schemes({"light"}).names, IsNull());
  EXPECT_THAT(Schemes({"dark", "LIGHT"}, true).names, IsNull());
  EXPECT_THAT(Schemes({"light", "sepia"}).names, Pointee(ElementsAre("light", "sepia")));
  EXPECT_THAT(Schemes({"dark", "dark"}).names, Pointee(ElementsAre("dark", "dark")));
}

/// @test Values are equal if their lists and `only` are.
TEST(SupportedColorSchemesTest, Equality) {
  EXPECT_THAT(Schemes({"light"}), Eq(Schemes({"LIGHT"})));
  EXPECT_THAT(Schemes({"light"}), Ne(Schemes({"light"}, true)));
  EXPECT_THAT(Schemes({"light", "dark"}), Ne(Schemes({"dark", "light"})));
  EXPECT_THAT(Schemes({"light", "sepia"}), Eq(Schemes({"light", "sepia"})));
  EXPECT_THAT(Schemes({"light", "sepia"}), Ne(Schemes({"sepia", "light"})));
  EXPECT_THAT(Schemes({"light", "sepia"}), Ne(Schemes({"light"})));
}

}  // namespace donner::svg
