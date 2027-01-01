#include "donner/svg/properties/PropertySerialization.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/css/CSS.h"
#include "donner/css/parser/ColorParser.h"
#include "donner/css/parser/ValueParser.h"
#include "donner/svg/core/Display.h"
#include "donner/svg/parser/LengthPercentageParser.h"
#include "donner/svg/properties/PropertyParsing.h"
#include "donner/svg/properties/PropertyRegistry.h"

using testing::Eq;

namespace donner::svg {
namespace {

css::Declaration Parse(std::string_view name, std::string_view value) {
  const std::string text = std::string(name) + ":" + std::string(value);
  std::vector<css::Declaration> parsed = css::CSS::ParseStyleAttribute(text);
  EXPECT_THAT(parsed, testing::SizeIs(1)) << text;
  return parsed.empty() ? css::Declaration(RcString(name)) : parsed.front();
}

std::string Canonical(std::string_view name, std::string_view value) {
  return SerializePropertyValue(Parse(name, value));
}

PropertyRegistry Registry(std::string_view name, std::string_view value) {
  PropertyRegistry registry;
  const auto error = registry.parseProperty(Parse(name, value), css::Specificity::StyleAttribute());
  EXPECT_THAT(error, Eq(std::nullopt)) << name << ": " << value;
  return registry;
}

struct TextCase {
  std::string_view name;
  std::string_view value;
  std::string_view text;
};

void PrintTo(const TextCase& value, std::ostream* os) {
  *os << value.name << ": " << value.value;
}

/// The value of `clip` that Donner parses, where zero always has the unit `px`.
std::string ParsedClip(std::string_view value) {
  ClipRect rect = Registry("clip", value).clip.get().value_or(ClipRect());
  for (std::optional<Lengthd>* side : {&rect.top, &rect.right, &rect.bottom, &rect.left}) {
    if (*side == Lengthd(0)) {
      *side = Lengthd(0, Lengthd::Unit::Px);
    }
  }
  return testing::PrintToString(rect);
}

/// The value that Donner parses, as text that does not depend on how the value was written.
std::string ParsedValue(std::string_view name, std::string_view value) {
  constexpr std::string_view kLengths[] = {"cx",          "cy",          "height",
                                           "inline-size", "path-length", "r",
                                           "rx",          "ry",          "text-underline-offset",
                                           "width",       "x",           "y"};
  const css::Declaration declaration = Parse(name, value);
  if (std::ranges::find(kLengths, name) != std::end(kLengths)) {
    const auto length =
        parser::ParseLengthPercentageOrAuto(declaration.values, /*allowUserUnits=*/true);
    EXPECT_THAT(length, NoParseError()) << value;
    return length.hasError()                ? "error"
           : !length.result()               ? "auto"
           : *length.result() == Lengthd(0) ? "0px"
           : length.result()->unit == Lengthd::Unit::None
               ? testing::PrintToString(Lengthd(length.result()->value, Lengthd::Unit::Px))
               : testing::PrintToString(*length.result());
  }
  if (name == "stop-opacity" || name == "flood-opacity") {
    return testing::PrintToString(parser::ParseAlphaValue(declaration.values));
  }
  if (name == "clip") {
    return ParsedClip(value);
  }
  std::ostringstream registry;
  registry << Registry(name, value);
  return registry.str();
}

/// Checks the text of a value, that this text is its own canonical text, and that it parses as the
/// same value again.
class CanonicalTextTest : public testing::TestWithParam<TextCase> {};

TEST_P(CanonicalTextTest, IsStable) {
  const auto& [name, value, text] = GetParam();
  EXPECT_THAT(PropertyRegistry::supportsStyleAttributeDeclaration(Parse(name, value)), Eq(true));
  EXPECT_THAT(Canonical(name, value), Eq(text));
  EXPECT_THAT(Canonical(name, text), Eq(text));
  EXPECT_THAT(ParsedValue(name, text), Eq(ParsedValue(name, value)));
}

INSTANTIATE_TEST_SUITE_P(ZeroLength, CanonicalTextTest,
                         testing::Values(TextCase{"cx", "0", "0px"}, TextCase{"cy", "-0", "0px"},
                                         TextCase{"r", "0.0", "0px"}, TextCase{"rx", "0", "0px"},
                                         TextCase{"ry", "0", "0px"}, TextCase{"x", "0", "0px"},
                                         TextCase{"y", "0", "0px"}, TextCase{"width", "0", "0px"},
                                         TextCase{"height", "0", "0px"},
                                         TextCase{"path-length", "0", "0px"},
                                         TextCase{"inline-size", "0", "0px"},
                                         TextCase{"text-underline-offset", "0", "0px"},
                                         TextCase{"cx", "0.0%", "0%"}));

INSTANTIATE_TEST_SUITE_P(SizeWithoutAUnit, CanonicalTextTest,
                         testing::Values(TextCase{"width", "100", "100px"},
                                         TextCase{"height", "1.5", "1.5px"},
                                         TextCase{"width", "1e2", "100px"},
                                         TextCase{"width", "1e308", "1e308px"}));

INSTANTIATE_TEST_SUITE_P(
    Unit, CanonicalTextTest,
    testing::Values(TextCase{"stroke-dashoffset", "40Q", "40q"},
                    TextCase{"stroke-width", "2PX", "2px"}, TextCase{"r", "2Em", "2em"},
                    TextCase{"font-size", "+1.50PX", "1.5px"},
                    TextCase{"font-style", "oblique 10DEG", "oblique 10deg"},
                    TextCase{"font-style", "oblique +10.50DEG", "oblique 10.5deg"},
                    TextCase{"stroke-width", "1e20px", "1e+20px"},
                    TextCase{"r", "1e-7em", "1e-07em"}, TextCase{"width", "AUTO", "auto"}));

INSTANTIATE_TEST_SUITE_P(NumberInsteadOfLength, CanonicalTextTest,
                         testing::Values(TextCase{"stroke-width", "0", "0"},
                                         TextCase{"stroke-dashoffset", "-.50", "-0.5"},
                                         TextCase{"stroke-dasharray", "0", "0"}));

INSTANTIATE_TEST_SUITE_P(
    Opacity, CanonicalTextTest,
    testing::Values(TextCase{"fill-opacity", "50%", "0.5"}, TextCase{"opacity", "33.3%", "0.333"},
                    TextCase{"stroke-opacity", "-100%", "-1"},
                    TextCase{"stop-opacity", "300%", "3"}, TextCase{"flood-opacity", "20%", "0.2"},
                    TextCase{"fill-opacity", "0%", "0"}, TextCase{"fill-opacity", ".250", "0.25"}));

INSTANTIATE_TEST_SUITE_P(
    PaintOrder, CanonicalTextTest,
    testing::Values(TextCase{"paint-order", "NORMAL", "normal"},
                    TextCase{"paint-order", "fill", "fill"},
                    TextCase{"paint-order", "fill stroke", "fill"},
                    TextCase{"paint-order", "stroke fill markers", "stroke"},
                    TextCase{"paint-order", "Fill Markers Stroke", "fill markers"},
                    TextCase{"paint-order", "markers stroke", "markers stroke"}));

INSTANTIATE_TEST_SUITE_P(
    Display, CanonicalTextTest,
    testing::Values(TextCase{"display", "NONE", "none"}, TextCase{"display", "Flow", "block"},
                    TextCase{"display", "INLINE Flex", "inline-flex"},
                    TextCase{"display", "inline/**/flex", "inline-flex"},
                    TextCase{"display", "List-Item BLOCK flow", "list-item"},
                    TextCase{"display", "-Webkit-Flex", "flex"},
                    TextCase{"display", "-webkit-inline-flex", "inline-flex"},
                    TextCase{"display", "-Webkit-Box", "-webkit-box"},
                    TextCase{"display", "-webkit-inline-box", "-webkit-inline-box"},
                    TextCase{"display", "INHERIT", "inherit"},
                    TextCase{"display", "var(--A) Flex", "var(--A) Flex"}));

INSTANTIATE_TEST_SUITE_P(
    Color, CanonicalTextTest,
    testing::Values(TextCase{"stop-color", "#FFF", "rgb(255, 255, 255)"},
                    TextCase{"flood-color", "#01020380", "rgba(1, 2, 3, 0.5)"},
                    TextCase{"lighting-color", "rgba(1,2,3,1.0)", "rgb(1, 2, 3)"},
                    TextCase{"color", "hsla(0deg, 100%, 100%, 0.4)", "rgba(255, 255, 255, 0.4)"},
                    TextCase{"fill", "hwb(120 0% 0%)", "rgb(0, 255, 0)"},
                    TextCase{"stroke", "url(#A) #00f", "url(\"#A\") rgb(0, 0, 255)"},
                    TextCase{"fill", "url(\"a b\") #F00", "url(\"a b\") rgb(255, 0, 0)"},
                    TextCase{"fill", "RGB(1 2 3 / 0)", "rgba(1, 2, 3, 0)"},
                    TextCase{"text-emphasis-color", "#F00", "rgb(255, 0, 0)"},
                    TextCase{"stop-color", "Red", "red"},
                    TextCase{"fill", "currentColor", "currentcolor"},
                    TextCase{"stroke", "Transparent", "transparent"}));

INSTANTIATE_TEST_SUITE_P(
    Keyword, CanonicalTextTest,
    testing::Values(TextCase{"pointer-events", "visiblePainted", "visiblepainted"},
                    TextCase{"text-rendering", "optimizeSpeed", "optimizespeed"},
                    TextCase{"white-space-collapse", "Preserve-Breaks", "preserve-breaks"},
                    TextCase{"font-variant-caps", "Small-Caps", "small-caps"},
                    TextCase{"stroke-linecap", "INHERIT", "inherit"}));

INSTANTIATE_TEST_SUITE_P(Dasharray, CanonicalTextTest,
                         testing::Values(TextCase{"stroke-dasharray", "10pt 20% 30PC 40in",
                                                  "10pt, 20%, 30pc, 40in"},
                                         TextCase{"stroke-dasharray", "1,2 3", "1, 2, 3"},
                                         TextCase{"stroke-dasharray", "None", "none"}));

INSTANTIATE_TEST_SUITE_P(
    Clip, CanonicalTextTest,
    testing::Values(TextCase{"clip", "AUTO", "auto"},
                    TextCase{"clip", "RECT(0, AUTO, 1.50PX, -2Em)", "rect(0px, auto, 1.5px, -2em)"},
                    TextCase{"clip", "rect(1px 2px 3px 4px)", "rect(1px, 2px, 3px, 4px)"},
                    TextCase{"clip", "rect( 1px,2px , 3px,4px )", "rect(1px, 2px, 3px, 4px)"},
                    TextCase{"clip", "rect(calc(1px + 2px), 2px, calc(1px + 1em), 4px)",
                             "rect(calc(3px), 2px, calc(1px + 1em), 4px)"}));

INSTANTIATE_TEST_SUITE_P(
    ConstantMath, CanonicalTextTest,
    testing::Values(TextCase{"stroke-width", "calc(2 + 1)", "calc(3)"},
                    TextCase{"stroke-dashoffset", "calc(2 + (7 - 5))", "calc(4)"},
                    TextCase{"stroke-dasharray", "calc(2 + 1) 5PX", "calc(3), 5px"},
                    TextCase{"path-length", "calc(1px + 2px)", "calc(3px)"},
                    TextCase{"r", "calc(1in - 100px)", "calc(-4px)"},
                    TextCase{"cx", "min(1px, 0.1px * 3)", "calc(0.3px)"},
                    TextCase{"width", "calc(1px / 3)", "calc(0.333333333333333px)"}));

INSTANTIATE_TEST_SUITE_P(OtherMath, CanonicalTextTest,
                         testing::Values(TextCase{"r", "calc(2em + 3ex)", "calc(2em + 3ex)"},
                                         TextCase{"x", "calc(10% + 20%)", "calc(10% + 20%)"},
                                         TextCase{"stroke-width", "calc(1px / 0)", "calc(1px / 0)"},
                                         TextCase{"fill-opacity", "calc(0.2 + 0.1)",
                                                  "calc(0.2 + 0.1)"}));

/// Values without a rule, and parts that have no canonical text here.
INSTANTIATE_TEST_SUITE_P(AsWritten, CanonicalTextTest,
                         testing::Values(TextCase{"stop-color", "lab(50% 10 20)", "lab(50% 10 20)"},
                                         TextCase{"stop-color", "rgb(none 0 0)", "rgb(none 0 0)"},
                                         TextCase{"r", "calc(10px + 2em)", "calc(10px + 2em)"},
                                         TextCase{"fill", "var(--A, #FFF)", "var(--A, #FFF)"},
                                         TextCase{"fill-opacity", "var(--A)", "var(--A)"},
                                         TextCase{"--a", "#FFF 0 50% RED", "#FFF 0 50% RED"},
                                         TextCase{"font-family", "Arial, 'B'", "Arial, \"B\""},
                                         TextCase{"fill", "var(--A, url(#a))", "var(--A, url(#a))"},
                                         TextCase{"--a", "url(#a)", "url(#a)"}));

INSTANTIATE_TEST_SUITE_P(
    Url, CanonicalTextTest,
    testing::Values(TextCase{"fill", "url( #a )", R"(url("#a"))"},
                    TextCase{"stroke", "URL('#a') none", R"(url("#a") none)"},
                    TextCase{"marker", "url(#a)", R"(url("#a"))"},
                    TextCase{"marker-start", "url(#Aa)", R"(url("#Aa"))"},
                    TextCase{"clip-path", "url(#a)", R"(url("#a"))"},
                    TextCase{"mask", "url(#a)", R"(url("#a"))"},
                    TextCase{"mask-image", "url(#a), url(#b)", R"(url("#a"), url("#b"))"},
                    TextCase{"filter", "url(#a) blur(1px)", R"(url("#a") blur(1px))"}));

/// The escapes are those of a string, not those of a URL without quotes.
INSTANTIATE_TEST_SUITE_P(EscapedUrl, CanonicalTextTest,
                         testing::Values(TextCase{"fill", R"(url(#a\"b))", R"(url("#a\"b"))"},
                                         TextCase{"fill", R"(url('#a"b'))", R"(url("#a\"b"))"},
                                         TextCase{"fill", R"(url(#a\\b))", R"(url("#a\\b"))"},
                                         TextCase{"fill", R"(url(#a\)b\ c))", R"(url("#a)b c"))"},
                                         TextCase{"fill", R"(url("#a'b"))", R"(url("#a'b"))"},
                                         TextCase{"fill", R"(url("#a\a b"))", R"(url("#a\a b"))"}));

/// The attribute can have a property that Donner does not know, or a value that a parser refuses.
TEST(PropertySerializationTest, UnreadableValueStaysAsWritten) {
  EXPECT_THAT(Canonical("other", "#FFF 0 50% RED"), Eq("#FFF 0 50% RED"));
  EXPECT_THAT(Canonical("other", "url(#a)"), Eq("url(#a)"));
  EXPECT_THAT(Canonical("fill", "rgb(1)"), Eq("rgb(1)"));
  EXPECT_THAT(Canonical("stop-color", "#12345"), Eq("#12345"));
  EXPECT_THAT(Canonical("paint-order", "fill fill"), Eq("fill fill"));
  EXPECT_THAT(Canonical("clip", "inset(0)"), Eq("inset(0)"));
  EXPECT_THAT(Canonical("stroke-width", "calc(1px"), Eq("calc(1px)"));
  EXPECT_THAT(Canonical("stroke-width", "1e999px"), Eq("1e999px"));
  EXPECT_THAT(Canonical("stroke-width", "1e999"), Eq("1e999"));
  EXPECT_THAT(Canonical("stroke-width", "1.7976931348623157e308%"), Eq("1.7976931348623157e308%"));
}

TEST(PropertySerializationTest, NegativeZeroIsZero) {
  EXPECT_THAT(Canonical("cx", "-0.0%"), Eq("0%"));
  EXPECT_THAT(Canonical("fill-opacity", "-0%"), Eq("0"));
}

TEST(PropertySerializationTest, LengthsKeepTheirValue) {
  const auto parse = [](std::string_view value) {
    return parser::ParseLengthPercentage(css::parser::ValueParser::Parse(value),
                                         /*allowUserUnits=*/true);
  };
  for (const std::string_view value : {"0", "100", "-1.25", "1e-3", "40Q", "2EM", "3.5%", "7vMin",
                                       "calc(1in - 1px)", "calc(1px / 8)"}) {
    const auto before = parse(value);
    const auto after = parse(Canonical("width", value));
    ASSERT_THAT(before, NoParseError()) << value;
    ASSERT_THAT(after, NoParseError()) << value;
    EXPECT_THAT(after.result().value, testing::DoubleEq(before.result().value)) << value;
  }
}

TEST(PropertySerializationTest, OpacityKeepsItsValue) {
  for (int i = -10; i <= 1100; ++i) {
    const std::string value = std::format("{}.{}%", i / 10, i < 0 ? -i % 10 : i % 10);
    const auto before = parser::ParseAlphaValue(css::parser::ValueParser::Parse(value));
    const auto after =
        parser::ParseAlphaValue(css::parser::ValueParser::Parse(Canonical("fill-opacity", value)));
    ASSERT_THAT(before, NoParseError()) << value;
    ASSERT_THAT(after, NoParseError()) << value;
    EXPECT_THAT(after.result(), testing::DoubleEq(before.result())) << value;
  }
}

TEST(PropertySerializationTest, ColorsKeepTheirValue) {
  for (int alpha = 0; alpha <= 255; ++alpha) {
    const std::string value = std::format("#0a80ff{:02x}", alpha);
    const std::string text = Canonical("stop-color", value);
    EXPECT_THAT(text, testing::StartsWith("rgb")) << value;
    EXPECT_THAT(css::parser::ColorParser::ParseString(text),
                ParseResultIs(css::RGBA(0x0A, 0x80, 0xFF, static_cast<uint8_t>(alpha))))
        << value;
  }
}

TEST(PropertySerializationTest, PaintOrderNormalIsNotAList) {
  for (const std::string_view value : {"normal", "fill"}) {
    EXPECT_THAT(SerializePaintOrder(Registry("paint-order", value).paintOrder.get().value()),
                Eq(value));
  }
}

TEST(PropertySerializationTest, PaintOrderKeepsItsValueInTheShortestText) {
  std::array<std::string_view, 3> names = {"fill", "markers", "stroke"};
  do {
    std::string value;
    for (const std::string_view name : names) {
      value += (value.empty() ? "" : " ") + std::string(name);
      const std::string text = Canonical("paint-order", value);
      EXPECT_THAT(Registry("paint-order", text).paintOrder.get(),
                  Eq(Registry("paint-order", value).paintOrder.get()))
          << value << " became " << text;
      EXPECT_THAT(std::ranges::count(text, ' '), testing::Le(1)) << value;
    }
  } while (std::ranges::next_permutation(names).found);
}

/// The short text is from the table in CSS Display 3 section 2. The list items that are not in the
/// table follow CSSOM: keywords without effect are left out, the others have the order of the
/// grammar.
TEST(PropertySerializationTest, DisplayHasTheShortestTextInEveryOrder) {
  struct Case {
    std::vector<std::string_view> keywords;
    std::string_view text;
  };
  const Case cases[] = {
      {{"block", "flow"}, "block"},
      {{"block", "flow-root"}, "flow-root"},
      {{"block", "table"}, "table"},
      {{"block", "flex"}, "flex"},
      {{"block", "grid"}, "grid"},
      {{"block", "ruby"}, "block ruby"},
      {{"inline", "flow"}, "inline"},
      {{"inline", "flow-root"}, "inline-block"},
      {{"inline", "table"}, "inline-table"},
      {{"inline", "flex"}, "inline-flex"},
      {{"inline", "grid"}, "inline-grid"},
      {{"inline", "ruby"}, "ruby"},
      {{"run-in", "flow"}, "run-in"},
      {{"run-in", "flow-root"}, "run-in flow-root"},
      {{"run-in", "table"}, "run-in table"},
      {{"run-in", "flex"}, "run-in flex"},
      {{"run-in", "grid"}, "run-in grid"},
      {{"run-in", "ruby"}, "run-in ruby"},
      {{"list-item", "block"}, "list-item"},
      {{"list-item", "inline"}, "inline list-item"},
      {{"list-item", "run-in"}, "run-in list-item"},
      {{"list-item", "flow"}, "list-item"},
      {{"list-item", "flow-root"}, "flow-root list-item"},
      {{"list-item", "block", "flow"}, "list-item"},
      {{"list-item", "block", "flow-root"}, "flow-root list-item"},
      {{"list-item", "inline", "flow"}, "inline list-item"},
      {{"list-item", "inline", "flow-root"}, "inline flow-root list-item"},
      {{"list-item", "run-in", "flow"}, "run-in list-item"},
      {{"list-item", "run-in", "flow-root"}, "run-in flow-root list-item"},
  };
  for (auto [keywords, text] : cases) {
    std::ranges::sort(keywords);
    do {
      std::string value;
      for (const std::string_view keyword : keywords) {
        value += (value.empty() ? "" : " ") + std::string(keyword);
      }
      EXPECT_THAT(Canonical("display", value), Eq(text)) << value;
    } while (std::ranges::next_permutation(keywords).found);
  }
}

/// The parser and the text of the enum are separate, so each text must parse as its own value.
TEST(PropertySerializationTest, EveryDisplayValueHasATextThatKeepsIt) {
  for (int i = 0; i <= static_cast<int>(Display::WebkitInlineBox); ++i) {
    const auto display = static_cast<Display>(i);
    const std::string text = testing::PrintToString(display);
    EXPECT_THAT(Registry("display", text).display.get(), testing::Optional(display)) << text;
    EXPECT_THAT(Canonical("display", text), Eq(text));
  }
}

TEST(PropertySerializationTest, KeywordsKeepTheirValue) {
  for (const std::string_view name : PropertyRegistry::supportedPropertyNames()) {
    for (const std::string_view keyword : PropertyRegistry::keywordValues(name)) {
      std::string upper(keyword);
      std::ranges::transform(upper, upper.begin(), [](char c) {
        return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
      });
      const css::Declaration declaration = Parse(name, upper);
      if (PropertyRegistry::supportsStyleAttributeDeclaration(declaration)) {
        // Only `flow` of `display` has another keyword for the same value.
        EXPECT_THAT(SerializePropertyValue(declaration), Eq(keyword == "flow" ? "block" : keyword))
            << name;
      }
    }
  }
}

TEST(PropertySerializationTest, DashesKeepTheirValue) {
  const auto dashes = [](std::string_view value) {
    const std::optional<StrokeDasharray> parsed =
        Registry("stroke-dasharray", value).strokeDasharray.get();
    return parsed ? std::vector<Lengthd>(parsed->begin(), parsed->end()) : std::vector<Lengthd>();
  };
  EXPECT_THAT(dashes("10PT 20% 30pc,40Q"), testing::SizeIs(4));
  for (const std::string_view value :
       {"10PT 20% 30pc,40Q", "1, 2 3", "none", "0 calc(1px + 2em)"}) {
    EXPECT_THAT(dashes(Canonical("stroke-dasharray", value)), Eq(dashes(value))) << value;
  }
}

/// The time limit of a script cannot interrupt the function.
TEST(PropertySerializationTest, WorkForALongValueIsLinear) {
  constexpr std::size_t kCount = 20000;
  std::string value;
  for (std::size_t i = 0; i < kCount; ++i) {
    value += "1PX ";
  }
  const css::Declaration declaration = Parse("stroke-dasharray", value);
  const std::uint64_t before = PropertySerializationReadsForTesting();
  EXPECT_THAT(SerializePropertyValue(declaration), testing::SizeIs(kCount * 5 - 2));
  EXPECT_THAT(PropertySerializationReadsForTesting() - before, Eq(kCount));
}

}  // namespace
}  // namespace donner::svg
