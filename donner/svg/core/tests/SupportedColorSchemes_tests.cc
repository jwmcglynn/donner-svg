/**
 * Tests for \ref donner::svg::SupportedColorSchemes.
 */

#include "donner/svg/core/SupportedColorSchemes.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "donner/base/tests/BaseTestUtils.h"

namespace donner::svg {

using css::ColorScheme;

/// @test Ostream output \c operator<<.
TEST(SupportedColorSchemesTest, OstreamOutput) {
  EXPECT_THAT(SupportedColorSchemes(), ToStringIs("normal"));
  EXPECT_THAT(SupportedColorSchemes({.names = {"dark", "sepia"}}), ToStringIs("dark sepia"));
  EXPECT_THAT(SupportedColorSchemes({.names = {"light"}, .only = true}), ToStringIs("light only"));
}

/// @test The used scheme for each preference.
TEST(SupportedColorSchemesTest, UsedScheme) {
  struct Case {
    SupportedColorSchemes schemes;
    ColorScheme preferLight;
    ColorScheme preferDark;
  };
  const Case cases[] = {
      {{}, ColorScheme::Light, ColorScheme::Light},
      {{.names = {"light"}}, ColorScheme::Light, ColorScheme::Light},
      {{.names = {"dark"}}, ColorScheme::Dark, ColorScheme::Dark},
      {{.names = {"DARK"}, .only = true}, ColorScheme::Dark, ColorScheme::Dark},
      {{.names = {"light", "dark"}}, ColorScheme::Light, ColorScheme::Dark},
      {{.names = {"dark", "light"}}, ColorScheme::Light, ColorScheme::Dark},
      {{.names = {"sepia", "dark"}}, ColorScheme::Dark, ColorScheme::Dark},
      {{.names = {"sepia"}}, ColorScheme::Light, ColorScheme::Light},
  };
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testing::PrintToString(testCase.schemes));
    EXPECT_EQ(testCase.schemes.usedScheme(ColorScheme::Light), testCase.preferLight);
    EXPECT_EQ(testCase.schemes.usedScheme(ColorScheme::Dark), testCase.preferDark);
  }
}

}  // namespace donner::svg
