#include "donner/css/Color.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/tests/BaseTestUtils.h"

namespace donner::css {

using ::testing::AllOf;
using ::testing::DoubleNear;
using ::testing::Eq;
using ::testing::Ge;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Optional;

/// @test \ref RGBA::toHexString for various colors.
TEST(RGBA, ToHexString) {
  EXPECT_THAT(RGBA().toHexString(), "#ffffff");
  EXPECT_THAT(RGBA(0, 0, 0, 0).toHexString(), "#00000000");
  EXPECT_THAT(RGBA(0, 0, 0, 255).toHexString(), "#000000");
  EXPECT_THAT(RGBA(255, 255, 255, 255).toHexString(), "#ffffff");
  EXPECT_THAT(RGBA(255, 255, 255, 0).toHexString(), "#ffffff00");
  EXPECT_THAT(RGBA(0, 0, 0, 128).toHexString(), "#00000080");
  EXPECT_THAT(RGBA(255, 0, 0, 255).toHexString(), "#ff0000");
}

/// @test \ref Color::operator==
TEST(Color, OperatorEquality) {
  // Same RGBA
  EXPECT_TRUE(Color(RGBA(0, 0, 0, 255)) == Color(RGBA(0, 0, 0, 255)));
  EXPECT_FALSE(Color(RGBA(0, 0, 0, 255)) == Color(RGBA(1, 0, 0, 255)));

  // RGBA vs HSLA are never "==" unless they store the exact same variant & values.
  // Even if visually identical, the variant types differ.
  EXPECT_FALSE(Color(RGBA(255, 0, 0, 255)) == Color(HSLA::HSL(0, 1.0f, 0.5f)));

  // Same HSLA
  EXPECT_TRUE(Color(HSLA::HSL(120, 0.5f, 0.5f)) == Color(HSLA::HSL(120, 0.5f, 0.5f)));
  EXPECT_FALSE(Color(HSLA::HSL(120, 0.5f, 0.5f)) == Color(HSLA::HSL(120, 0.6f, 0.5f)));

  // currentColor vs currentColor
  EXPECT_TRUE(Color(Color::CurrentColor()) == Color(Color::CurrentColor()));
  EXPECT_FALSE(Color(Color::CurrentColor()) == Color(RGBA()));

  // RGBA to/from Color
  {
    Color rgbaColor(RGBA(10, 20, 30, 40));
    // Color == RGBA
    EXPECT_EQ(rgbaColor, RGBA(10, 20, 30, 40));
    EXPECT_NE(rgbaColor, RGBA(11, 20, 30, 40));
    // RGBA == Color (using the friend operator)
    EXPECT_EQ(RGBA(10, 20, 30, 40), rgbaColor);
    EXPECT_NE(RGBA(11, 20, 30, 40), rgbaColor);
  }

  // HSLA to/from Color
  {
    Color hslaColor(HSLA::HSL(120, 0.5f, 0.5f));
    // Color == HSLA
    EXPECT_EQ(hslaColor, HSLA::HSL(120, 0.5f, 0.5f));
    EXPECT_NE(hslaColor, HSLA::HSL(120, 0.6f, 0.5f));
    // HSLA == Color (using the friend operator)
    EXPECT_EQ(HSLA::HSL(120, 0.5f, 0.5f), hslaColor);
    EXPECT_NE(HSLA::HSL(120, 0.6f, 0.5f), hslaColor);
  }

  // currentColor comparisons
  {
    Color currentColor(Color::CurrentColor{});
    // Color == CurrentColor
    EXPECT_EQ(currentColor, Color::CurrentColor());
    // currentColor should not equal an RGBA or HSLA value.
    EXPECT_NE(currentColor, RGBA(255, 255, 255, 255));
    EXPECT_NE(currentColor, HSLA::HSL(0, 0.5f, 0.5f));
  }
}

/// @test \ref Color::ByName
TEST(Color, ByName) {
  // A known color
  auto maybeRed = Color::ByName("red");
  ASSERT_TRUE(maybeRed.has_value());
  EXPECT_TRUE(maybeRed->hasRGBA());
  EXPECT_EQ(maybeRed->rgba(), RGBA(255, 0, 0, 255));

  // CSS Color 4 named color rebeccapurple (#663399)
  auto maybeRebeccaPurple = Color::ByName("rebeccapurple");
  ASSERT_TRUE(maybeRebeccaPurple.has_value());
  EXPECT_TRUE(maybeRebeccaPurple->hasRGBA());
  EXPECT_EQ(maybeRebeccaPurple->rgba(), RGBA(102, 51, 153, 255));

  // currentcolor should parse
  auto maybeCurrent = Color::ByName("currentcolor");
  ASSERT_TRUE(maybeCurrent.has_value());
  EXPECT_TRUE(maybeCurrent->isCurrentColor());

  // Non-existent color
  EXPECT_FALSE(Color::ByName("thisColorDoesNotExist").has_value());
}

/// @test The system colors of CSS Color 4 stay system colors, and have a value for each scheme.
TEST(Color, ByNameSystemColors) {
  struct Case {
    std::string_view name;
    SystemColor color;
    Color light;
    Color dark;
  };
  for (const auto& [name, systemColor, light, dark] : std::to_array<Case>({
           {"accentcolor", SystemColor::AccentColor, RgbHex(0x0060DF), RgbHex(0x0060DF)},
           {"accentcolortext", SystemColor::AccentColorText, RgbHex(0xFFFFFF), RgbHex(0xFFFFFF)},
           {"activetext", SystemColor::ActiveText, RgbHex(0xEE0000), RgbHex(0xFF0000)},
           {"buttonborder", SystemColor::ButtonBorder, RgbHex(0x000000), RgbHex(0xFFFFFF)},
           {"buttonface", SystemColor::ButtonFace, RgbHex(0xEFEFEF), RgbHex(0x6B6B6B)},
           {"buttontext", SystemColor::ButtonText, RgbHex(0x000000), RgbHex(0xFFFFFF)},
           {"canvas", SystemColor::Canvas, RgbHex(0xFFFFFF), RgbHex(0x121212)},
           {"canvastext", SystemColor::CanvasText, RgbHex(0x000000), RgbHex(0xFFFFFF)},
           {"field", SystemColor::Field, RgbHex(0xFFFFFF), RgbHex(0x3B3B3B)},
           {"fieldtext", SystemColor::FieldText, RgbHex(0x000000), RgbHex(0xFFFFFF)},
           {"graytext", SystemColor::GrayText, RgbHex(0x6D6D6D), RgbHex(0xB0B0B0)},
           {"highlight", SystemColor::Highlight, RgbHex(0x1967D2), RgbHex(0x1967D2)},
           {"highlighttext", SystemColor::HighlightText, RgbHex(0xFFFFFF), RgbHex(0xFFFFFF)},
           {"linktext", SystemColor::LinkText, RgbHex(0x0000EE), RgbHex(0x9E9EFF)},
           {"mark", SystemColor::Mark, RgbHex(0xFFFF00), RgbHex(0xFFFF00)},
           {"marktext", SystemColor::MarkText, RgbHex(0x000000), RgbHex(0x000000)},
           {"selecteditem", SystemColor::SelectedItem, RgbHex(0x1967D2), RgbHex(0x99C8FF)},
           {"selecteditemtext", SystemColor::SelectedItemText, RgbHex(0xFFFFFF), RgbHex(0x3B3B3B)},
           {"visitedtext", SystemColor::VisitedText, RgbHex(0x551A8B), RgbHex(0xD0ADF0)},
       })) {
    SCOPED_TRACE(name);
    const std::optional<Color> color = Color::ByName(name);
    ASSERT_THAT(color, Optional(Color(systemColor)));
    EXPECT_THAT(color->resolveSystemColor(ColorScheme::Light), Eq(light));
    EXPECT_THAT(color->resolveSystemColor(ColorScheme::Dark), Eq(dark));
    EXPECT_THAT(testing::PrintToString(*color), testing::HasSubstr(std::string(name)));
  }
}

/// @test A system color has its light value where the color scheme is not known.
TEST(Color, SystemColorWithoutAScheme) {
  const Color linkText(SystemColor::LinkText);
  EXPECT_THAT(linkText.asRGBA(), Eq(RGBA(0, 0, 0xEE, 0xFF)));
  EXPECT_THAT(linkText.resolve(RGBA(1, 2, 3, 0xFF), 1.0f), Eq(RGBA(0, 0, 0xEE, 0xFF)));
  EXPECT_THAT(linkText, Ne(RgbHex(0x0000EE)));
  EXPECT_THAT(linkText, Ne(RGBA(0, 0, 0xEE, 0xFF)));
  EXPECT_THAT(linkText, Ne(Color(SystemColor::VisitedText)));
}

/// @test Resolving a system color does not change other colors.
TEST(Color, ResolveSystemColorKeepsOtherColors) {
  for (const Color& color :
       {RgbHex(0x123456), Color(Color::CurrentColor()), Color(HSLA(180.0f, 0.5f, 0.25f, 0x80))}) {
    EXPECT_THAT(color.resolveSystemColor(ColorScheme::Dark), Eq(color));
  }
}

/// Contrast ratio of two opaque colors, https://www.w3.org/TR/WCAG22/#dfn-contrast-ratio.
double ContrastRatio(RGBA first, RGBA second) {
  const auto luminance = [](RGBA color) {
    const auto linear = [](uint8_t channel) {
      const double value = channel / 255.0;
      return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b);
  };
  const auto [darker, lighter] = std::minmax({luminance(first), luminance(second)});
  return (lighter + 0.05) / (darker + 0.05);
}

/// Contrast ratio of two system colors in one color scheme.
double SystemColorContrast(SystemColor first, SystemColor second, ColorScheme scheme) {
  return ContrastRatio(SystemColorValue(first, scheme), SystemColorValue(second, scheme));
}

/// @test Text and its background have a contrast of at least 4.5:1 in both color schemes.
///
/// `GrayText` on `ButtonFace` is checked separately, since its contrast is lower. CSS Color 4
/// allows this.
TEST(Color, ContrastOfSystemColors) {
  struct Case {
    SystemColor background;
    SystemColor foreground;
    double light;
    double dark;
  };
  for (const auto& [background, foreground, light, dark] : std::to_array<Case>({
           {SystemColor::Canvas, SystemColor::CanvasText, 21.0, 18.73},
           {SystemColor::Canvas, SystemColor::LinkText, 9.40, 7.84},
           {SystemColor::Canvas, SystemColor::VisitedText, 11.01, 9.74},
           {SystemColor::Canvas, SystemColor::ActiveText, 4.53, 4.69},
           {SystemColor::Canvas, SystemColor::ButtonBorder, 21.0, 18.73},
           {SystemColor::Canvas, SystemColor::GrayText, 5.17, 8.64},
           {SystemColor::ButtonFace, SystemColor::ButtonText, 18.26, 5.33},
           {SystemColor::Field, SystemColor::FieldText, 21.0, 11.20},
           {SystemColor::Field, SystemColor::GrayText, 5.17, 5.17},
           {SystemColor::Mark, SystemColor::MarkText, 19.56, 19.56},
           {SystemColor::Highlight, SystemColor::HighlightText, 5.37, 5.37},
           {SystemColor::SelectedItem, SystemColor::SelectedItemText, 5.37, 6.43},
           {SystemColor::AccentColor, SystemColor::AccentColorText, 5.62, 5.62},
       })) {
    SCOPED_TRACE(testing::Message() << foreground << " on " << background);
    EXPECT_THAT(SystemColorContrast(background, foreground, ColorScheme::Light),
                AllOf(DoubleNear(light, 0.01), Ge(4.5)));
    EXPECT_THAT(SystemColorContrast(background, foreground, ColorScheme::Dark),
                AllOf(DoubleNear(dark, 0.01), Ge(4.5)));
  }

  EXPECT_THAT(
      SystemColorContrast(SystemColor::ButtonFace, SystemColor::GrayText, ColorScheme::Light),
      DoubleNear(4.50, 0.01));
  EXPECT_THAT(
      SystemColorContrast(SystemColor::ButtonFace, SystemColor::GrayText, ColorScheme::Dark),
      DoubleNear(2.46, 0.01));
}

/// @test Each deprecated system color has the value of the system color that replaces it.
TEST(Color, ByNameDeprecatedSystemColors) {
  for (const auto& [name, replacement] :
       std::to_array<std::pair<std::string_view, std::string_view>>({
           {"activeborder", "buttonborder"},
           {"activecaption", "canvas"},
           {"appworkspace", "canvas"},
           {"background", "canvas"},
           {"buttonhighlight", "buttonface"},
           {"buttonshadow", "buttonface"},
           {"captiontext", "canvastext"},
           {"inactiveborder", "buttonborder"},
           {"inactivecaption", "canvas"},
           {"inactivecaptiontext", "graytext"},
           {"infobackground", "canvas"},
           {"infotext", "canvastext"},
           {"menu", "canvas"},
           {"menutext", "canvastext"},
           {"scrollbar", "canvas"},
           {"threeddarkshadow", "buttonborder"},
           {"threedface", "buttonface"},
           {"threedhighlight", "buttonborder"},
           {"threedlightshadow", "buttonborder"},
           {"threedshadow", "buttonborder"},
           {"window", "canvas"},
           {"windowframe", "buttonborder"},
           {"windowtext", "canvastext"},
       })) {
    EXPECT_THAT(Color::ByName(name), AllOf(Ne(std::nullopt), Eq(Color::ByName(replacement))))
        << name << " and " << replacement;
  }
}

/// @test Color accessors, such as isCurrentColor, hasRGBA, rgba, hasHSLA, hsla
TEST(Color, Accessors) {
  {
    Color c(RGBA(10, 20, 30, 255));
    EXPECT_TRUE(c.hasRGBA());
    EXPECT_FALSE(c.hasHSLA());
    EXPECT_FALSE(c.isCurrentColor());
    EXPECT_EQ(c.rgba(), RGBA(10, 20, 30, 255));
  }
  {
    Color c(HSLA::HSL(120, 0.5f, 0.5f));
    EXPECT_FALSE(c.hasRGBA());
    EXPECT_TRUE(c.hasHSLA());
    EXPECT_FALSE(c.isCurrentColor());
    EXPECT_EQ(c.hsla(), HSLA::HSL(120, 0.5f, 0.5f));
  }
  {
    Color c(Color::CurrentColor{});
    EXPECT_FALSE(c.hasRGBA());
    EXPECT_FALSE(c.hasHSLA());
    EXPECT_TRUE(c.isCurrentColor());
  }
}

TEST(Color, RoundToChannel) {
  EXPECT_THAT(RoundToChannel(195.5), Eq(196));
  EXPECT_THAT(RoundToChannel(std::nextafter(195.5, 0.0)), Eq(196));
  EXPECT_THAT(RoundToChannel(195.4999), Eq(195));
  EXPECT_THAT(RoundToChannel(-1.0), Eq(0));
  EXPECT_THAT(RoundToChannel(300.0), Eq(255));
  EXPECT_THAT(RoundToChannel(std::numeric_limits<double>::infinity()), Eq(255));
  EXPECT_THAT(RoundToChannel(std::numeric_limits<double>::quiet_NaN()), Eq(0));
}

/// @test Whole-number HSL colors against the same conversion in integer arithmetic, so that every
/// channel that is half way between two values is covered.
TEST(Color, HslRoundsHalfwayChannelsTowardsPositiveInfinity) {
  // Each channel is a fraction of kDenominator: the hue contributes in 30ths, and the saturation
  // and lightness in 100ths.
  constexpr int64_t kDenominator = 30 * 100 * 100;
  const auto exactChannel = [](int64_t hue, int64_t saturation, int64_t lightness, int64_t n) {
    const int64_t k = (n * 30 + hue) % 360;
    const int64_t factor =
        std::max<int64_t>(-30, std::min<int64_t>({k - 90, 270 - k, int64_t(30)}));
    const int64_t numerator =
        255 * (lightness * 3000 - saturation * std::min(lightness, 100 - lightness) * factor);
    return static_cast<uint8_t>((2 * numerator + kDenominator) / (2 * kDenominator));
  };

  std::vector<std::string> mismatches;
  for (int hue = 0; hue < 360; ++hue) {
    for (int saturation = 0; saturation <= 100; saturation += 5) {
      for (int lightness = 0; lightness <= 100; lightness += 5) {
        const HSLA hsl = HSLA::HSL(hue, saturation / 100.0f, lightness / 100.0f);
        const RGBA converted = HslToRGBA(hue, saturation / 100.0, lightness / 100.0);
        const RGBA expected = RGBA::RGB(exactChannel(hue, saturation, lightness, 0),
                                        exactChannel(hue, saturation, lightness, 8),
                                        exactChannel(hue, saturation, lightness, 4));
        if (converted != expected || hsl.toRGBA() != expected) {
          std::ostringstream message;
          message << hsl << " is " << converted << " from doubles and " << hsl.toRGBA()
                  << " from HSLA, expected " << expected;
          mismatches.push_back(message.str());
        }
      }
    }
  }
  EXPECT_THAT(mismatches, IsEmpty());
}

/// @test \ref HSLA stores `float`, and 0.9f is slightly less than 0.9, so 0.9 * 255 = 229.5 only
/// rounds up if the decimal value is restored first.
TEST(Color, HslaRoundsHalfwayChannelsDespiteFloatStorage) {
  EXPECT_THAT(HSLA::HSL(0.0f, 0.0f, 0.9f).toRGBA(), Eq(RGBA(230, 230, 230, 255)));
  EXPECT_THAT(HSLA::HSL(0.0f, 0.0f, 0.7f).toRGBA(), Eq(RGBA(179, 179, 179, 255)));
}

/// @test HSL conversion to RGBA
TEST(Color, asRGBA) {
  EXPECT_EQ(HSLA::HSL(0.0f, 0.5f, 0.1f).toRGBA(), RGBA(38, 13, 13, 255));
  EXPECT_EQ(HSLA::HSL(90.0f, 0.5f, 0.5f).toRGBA(), RGBA(128, 191, 64, 255));
  EXPECT_EQ(HSLA::HSL(180.0f, 0.5f, 0.5f).toRGBA(), RGBA(64, 191, 191, 255));
  EXPECT_EQ(HSLA::HSL(270.0f, 0.5f, 0.9f).toRGBA(), RGBA(230, 217, 242, 255));
  EXPECT_EQ(HSLA::HSL(360.0f, 0.9f, 0.3f).toRGBA(), RGBA(145, 8, 8, 255));

  // With degrees outside of 0-360
  EXPECT_EQ(HSLA::HSL(-90.0f, 0.5f, 0.9f).toRGBA(), RGBA(230, 217, 242, 255));
  EXPECT_EQ(HSLA::HSL(450.0f, 0.5f, 0.5f).toRGBA(), RGBA(128, 191, 64, 255));

  EXPECT_EQ(HSLA::HSL(120.0f, 0.5f, 0.5f).toRGBA(), RGBA(64, 191, 64, 255));
  EXPECT_EQ(HSLA::HSL(240.0f, 0.5f, 0.5f).toRGBA(), RGBA(64, 64, 191, 255));

  // No-op conversion if already RGBA
  {
    Color c(RGBA(10, 20, 30, 128));
    EXPECT_EQ(c.asRGBA(), RGBA(10, 20, 30, 128));
  }

  // Death test for currentColor
  EXPECT_DEATH(
      {
        Color c(Color::CurrentColor{});
        // This triggers an assertion from asRGBA()
        std::ignore = c.asRGBA();
      },
      "Cannot convert currentColor to RGBA");
}

/// @test Tests for \ref Color::resolve.
TEST(Color, Resolve) {
  // Resolving an RGBA color
  {
    Color c(RGBA(100, 150, 200, 128));
    // Opacity = 1 => same alpha
    EXPECT_EQ(c.resolve(RGBA(0, 0, 0, 255), 1.f), RGBA(100, 150, 200, 128));
    // Opacity = 0.5 => alpha halved
    EXPECT_EQ(c.resolve(RGBA(0, 0, 0, 255), 0.5f), RGBA(100, 150, 200, 64));
  }

  // Resolving currentColor
  {
    Color c(Color::CurrentColor{});
    // Must substitute the given "currentColor" and multiply alpha by the given opacity
    EXPECT_EQ(c.resolve(RGBA(10, 20, 30, 128), 1.f), RGBA(10, 20, 30, 128));
    EXPECT_EQ(c.resolve(RGBA(10, 20, 30, 128), 0.25f), RGBA(10, 20, 30, 32));
  }

  // Resolving HSLA
  {
    // HSLA(0, 1.0, 0.5) is red (#ff0000). Then alpha multiplied by opacity.
    Color c(HSLA::HSL(0, 1.0f, 0.5f));
    EXPECT_EQ(c.resolve(RGBA(0, 0, 0, 255), 1.f), RGBA(255, 0, 0, 255));
    EXPECT_EQ(c.resolve(RGBA(0, 0, 0, 255), 0.3f), RGBA(255, 0, 0, 76));
  }
}

/// @test Hex helper functions for constructing \ref Color.
TEST(Color, HexHelpers) {
  // RgbHex(0xFF0000) => red (opaque)
  EXPECT_EQ(RgbHex(0xFF0000), RGBA(255, 0, 0, 255));
  // RgbHex(0x0000FF) => blue (opaque)
  EXPECT_EQ(RgbHex(0x0000FF), RGBA(0, 0, 255, 255));
  // RgbaHex(0x00FF00FF) => green at 0xFF alpha (fully opaque green)
  EXPECT_EQ(RgbaHex(0x00FF00FF), RGBA(0, 255, 0, 255));
  // RgbaHex(0xFF000080) => red at half alpha
  EXPECT_EQ(RgbaHex(0xFF000080), RGBA(255, 0, 0, 128));
  // RgbaHex(0x11223344) => direct channel check
  EXPECT_EQ(RgbaHex(0x11223344), RGBA(0x11, 0x22, 0x33, 0x44));
}

/// @test Ostream output \c operator<< for \ref Color.
TEST(Color, OstreamOutput) {
  EXPECT_THAT(Color(RGBA()), ToStringIs("rgba(255, 255, 255, 255)"));
  EXPECT_THAT(Color(RGBA(0, 0, 0, 0)), ToStringIs("rgba(0, 0, 0, 0)"));
  EXPECT_THAT(Color(RGBA(0, 0, 0, 255)), ToStringIs("rgba(0, 0, 0, 255)"));
  EXPECT_THAT(Color(RGBA(255, 255, 255, 255)), ToStringIs("rgba(255, 255, 255, 255)"));
  EXPECT_THAT(Color(RGBA(255, 255, 255, 0)), ToStringIs("rgba(255, 255, 255, 0)"));
  EXPECT_THAT(Color(RGBA(0, 0, 0, 128)), ToStringIs("rgba(0, 0, 0, 128)"));
  EXPECT_THAT(Color(RGBA(255, 0, 0, 255)), ToStringIs("rgba(255, 0, 0, 255)"));
  EXPECT_THAT(Color(RGBA(0x11, 0x22, 0x33, 0x44)), ToStringIs("rgba(17, 34, 51, 68)"));

  // Test currentColor
  EXPECT_THAT(Color(Color::CurrentColor()), ToStringIs("currentColor"));

  // Test HSLA
  EXPECT_THAT(Color(HSLA::HSL(240, 1.0f, 0.5f)), ToStringIs("hsla(240, 100%, 50%, 255)"));

  EXPECT_THAT(RgbHex(0xFFFFFF), ToStringIs("rgba(255, 255, 255, 255)"));
  EXPECT_THAT(RgbHex(0x000000), ToStringIs("rgba(0, 0, 0, 255)"));
  EXPECT_THAT(RgbHex(0x123456), ToStringIs("rgba(18, 52, 86, 255)"));

  EXPECT_THAT(RgbaHex(0xFFFFFF00), ToStringIs("rgba(255, 255, 255, 0)"));
  EXPECT_THAT(RgbaHex(0x000000CC), ToStringIs("rgba(0, 0, 0, 204)"));
  EXPECT_THAT(RgbaHex(0x12345678), ToStringIs("rgba(18, 52, 86, 120)"));
}

}  // namespace donner::css
