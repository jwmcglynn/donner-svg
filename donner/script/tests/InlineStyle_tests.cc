#include "donner/script/InlineStyle.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

#include "donner/css/parser/DeclarationListParser.h"
#include "donner/svg/properties/PropertySerialization.h"

using testing::Eq;

namespace donner::script {
namespace {

TEST(InlineStyleTest, KeepsTheDeclarationsInOrder) {
  EXPECT_THAT(InlineStyle("FILL:red ; stroke : url( #a )").toText(),
              Eq(R"(fill: red; stroke: url("#a");)"));
}

TEST(InlineStyleTest, LastDeclarationOfAPropertyApplies) {
  EXPECT_THAT(InlineStyle("fill: red; stroke: blue; fill: green").toText(),
              Eq("stroke: blue; fill: green;"));
}

/// The time limit of a script cannot interrupt the constructor.
TEST(InlineStyleTest, WorkForManyPropertiesIsNotQuadratic) {
  // The parser accepts no more declarations.
  constexpr std::size_t kCount = css::parser::DeclarationListParser::kMaximumDeclarations;
  std::string text;
  for (const std::string_view value : {"1", "2"}) {
    for (std::size_t i = 0; i < kCount / 2; ++i) {
      text += "--p" + std::to_string(i) + ":" + std::string(value) + ";";
    }
  }
  const std::uint64_t before = InlineStyle::NameComparisonsForTesting();
  const InlineStyle style(text);
  EXPECT_THAT(style.declarations(), testing::SizeIs(kCount / 2));
  EXPECT_THAT(style.valueOf("--p0"), Eq("2"));
  EXPECT_THAT(InlineStyle::NameComparisonsForTesting() - before, testing::Lt(100 * kCount));
}

/// A change to a style.
struct ChangeCase {
  std::string_view name;
  bool (*change)(InlineStyle& style);
  bool result;  ///< What the change returns.
};

std::ostream& operator<<(std::ostream& os, const ChangeCase& value) {
  return os << value.name;
}

class InlineStyleChangeCostTest : public testing::TestWithParam<ChangeCase> {};

/// A script chooses the name, and the time limit cannot interrupt the change.
TEST_P(InlineStyleChangeCostTest, LooksUpTheNameOnceForAnyNumberOfDeclarations) {
  for (const std::size_t count : {std::size_t{1}, std::size_t{1000}}) {
    std::string text;
    for (std::size_t i = 0; i < count; ++i) {
      text += "--p" + std::to_string(i) + ":1;";
    }
    InlineStyle style(text);
    ASSERT_THAT(style.declarations(), testing::SizeIs(count));
    const std::uint64_t before = InlineStyle::NameComparisonsForTesting();
    EXPECT_THAT(GetParam().change(style), Eq(GetParam().result));
    EXPECT_THAT(InlineStyle::NameComparisonsForTesting() - before, Eq(1)) << count;
  }
}

INSTANTIATE_TEST_SUITE_P(
    Changes, InlineStyleChangeCostTest,
    testing::Values(
        ChangeCase{"Remove", [](InlineStyle& style) { return style.remove("unknown"); }, false},
        ChangeCase{"SetToNothing",
                   [](InlineStyle& style) { return style.set("unknown", "", false); }, false},
        ChangeCase{"SetCustomProperty",
                   [](InlineStyle& style) { return style.set("--new", "1", false); }, true}),
    [](const auto& info) { return std::string(info.param.name); });

TEST(InlineStyleTest, DeclarationWithoutAValueDoesNotApply) {
  EXPECT_THAT(InlineStyle("stroke-dasharray: 4; stroke-dasharray: ;").toText(),
              Eq("stroke-dasharray: 4;"));
}

TEST(InlineStyleTest, ImportantDeclarationApplies) {
  EXPECT_THAT(InlineStyle("fill: red !important; fill: green").toText(),
              Eq("fill: red !important;"));
}

TEST(InlineStyleTest, SetKeepsThePlaceOfTheProperty) {
  InlineStyle style("fill: red; stroke: blue");
  EXPECT_TRUE(style.set("Fill", " green ", true));
  EXPECT_THAT(style.toText(), Eq("fill: green !important; stroke: blue;"));
}

TEST(InlineStyleTest, NamesOfCustomPropertiesAreCaseSensitive) {
  InlineStyle style("--a: 1");
  EXPECT_TRUE(style.set("--A", "2", false));
  EXPECT_THAT(style.toText(), Eq("--a: 1; --A: 2;"));
}

TEST(InlineStyleTest, KeepsEscapedTextOfOtherProperties) {
  InlineStyle style(R"(font-family: 'A"B', Two\ Words; --a\ b: 'c\\d')");
  EXPECT_TRUE(style.set("fill", "red", false));
  const std::string text = style.toText();
  EXPECT_THAT(text, Eq(R"(font-family: "A\"B", Two\ Words; --a\ b: "c\\d"; fill: red;)"));
  EXPECT_THAT(InlineStyle(text).toText(), Eq(text));
}

/// A space or a backslash at the end of a value must not reach the next declaration.
TEST(InlineStyleTest, KeepsTheDeclarationAfterAnEscape) {
  InlineStyle style("font-family: a\\ ; stroke: blue");
  EXPECT_TRUE(style.set("fill", "red", false));
  EXPECT_THAT(style.toText(), Eq("font-family: a\\ ; stroke: blue; fill: red;"));

  InlineStyle backslash("fill: red; --a: \\");
  EXPECT_TRUE(backslash.set("stroke", "blue", false));
  EXPECT_THAT(backslash.toText(), Eq("fill: red; --a: \\\n; stroke: blue;"));
  EXPECT_THAT(InlineStyle(backslash.toText()).toText(), Eq(backslash.toText()));
}

TEST(InlineStyleTest, KeepsRelativeUnits) {
  EXPECT_THAT(InlineStyle("font-size: 2em").toText(), Eq("font-size: 2em;"));
}

/// A value cannot add another declaration or end the one that it belongs to.
class InlineStyleInvalidTest : public testing::TestWithParam<std::string_view> {};

TEST_P(InlineStyleInvalidTest, DoesNotChangeTheStyle) {
  InlineStyle style("fill: red");
  EXPECT_FALSE(style.set("fill", GetParam(), false));
  EXPECT_THAT(style.toText(), Eq("fill: red;"));
}

INSTANTIATE_TEST_SUITE_P(Values, InlineStyleInvalidTest,
                         testing::Values("blue; stroke: red", "blue;", "blue !important",
                                         "not a color", "url(", "blue}", " ", "\t\n", "/**/"));

/// CSS needs a unit for a length, and a radius or a size cannot be negative.
class InlineStyleGeometryTest
    : public testing::TestWithParam<std::pair<std::string_view, std::string_view>> {};

TEST_P(InlineStyleGeometryTest, DoesNotTakeAnInvalidValue) {
  const auto& [name, value] = GetParam();
  InlineStyle style("");
  EXPECT_FALSE(style.set(name, value, false));
  EXPECT_THAT(style.toText(), Eq(""));
}

INSTANTIATE_TEST_SUITE_P(
    Values, InlineStyleGeometryTest,
    testing::Values(std::pair("cx", "10"), std::pair("cy", "10"), std::pair("r", "10"),
                    std::pair("rx", "10"), std::pair("ry", "10"), std::pair("x", "10"),
                    std::pair("y", "10"), std::pair("width", "10"), std::pair("height", "10"),
                    std::pair("r", "-1px"), std::pair("rx", "-1px"), std::pair("ry", "-10%"),
                    std::pair("width", "-1px"), std::pair("height", "-1px"),
                    std::pair("inline-size", "20"), std::pair("inline-size", "-10px")));

TEST(InlineStyleTest, InvalidGeometryDeclarationsDoNotCount) {
  InlineStyle style("r: 5px; r: -5px; cx: 10; rx: -1%; fill: red");
  EXPECT_THAT(style.toText(), Eq("r: 5px; fill: red;"));
  EXPECT_TRUE(style.set("fill", "blue", false));
  EXPECT_THAT(style.toText(), Eq("r: 5px; fill: blue;"));
}

// The attribute may give a size without a unit, which counts as pixels.
TEST(InlineStyleTest, GivesASizeWithoutAUnitItsUnit) {
  InlineStyle style("width: 100; height: -5; fill: red");
  EXPECT_TRUE(style.set("fill", "blue", false));
  EXPECT_THAT(style.toText(), Eq("width: 100px; fill: blue;"));
  EXPECT_THAT(InlineStyle("width: 1.5 !important; height: 0").toText(),
              Eq("width: 1.5px !important; height: 0px;"));
}

TEST(InlineStyleTest, HasTheCanonicalTextOfValues) {
  InlineStyle style("fill: #F00; stroke-dasharray: 1 2; other: #F00 50%; --a: #F00");
  EXPECT_THAT(style.valueOf("fill"), Eq("rgb(255, 0, 0)"));
  EXPECT_TRUE(style.set("fill-opacity", "50%", false));
  EXPECT_THAT(style.toText(), Eq("fill: rgb(255, 0, 0); stroke-dasharray: 1, 2; "
                                 "other: #F00 50%; --a: #F00; fill-opacity: 0.5;"));
  EXPECT_THAT(InlineStyle(style.toText()).toText(), Eq(style.toText()));
}

TEST(InlineStyleTest, HasTheShortestTextOfDisplayValues) {
  InlineStyle style("display: flow-root inline; fill: red");
  EXPECT_THAT(style.valueOf("display"), Eq("inline-block"));
  EXPECT_TRUE(style.set("display", "inline flex", false));
  EXPECT_THAT(style.toText(), Eq("display: inline-flex; fill: red;"));
}

/// Each access to `element.style` reads the whole attribute, but needs few of its values.
TEST(InlineStyleTest, ReadingTheAttributeMakesNoText) {
  const std::uint64_t before = svg::PropertySerializationReadsForTesting();
  const InlineStyle style("fill: #F00; stroke-dasharray: 1 2 3; r: 5px; width: 100");
  EXPECT_THAT(style.declarations(), testing::SizeIs(4));
  EXPECT_THAT(svg::PropertySerializationReadsForTesting() - before, Eq(0));
  EXPECT_THAT(style.toText(),
              Eq("fill: rgb(255, 0, 0); stroke-dasharray: 1, 2, 3; r: 5px; width: 100px;"));
  EXPECT_THAT(svg::PropertySerializationReadsForTesting() - before, Eq(6));
}

/// Writing a property to a style, and the text of the style after it.
struct ShorthandCase {
  std::string_view attribute;
  std::string_view name;
  std::string_view value;
  std::string_view text;
};

void PrintTo(const ShorthandCase& value, std::ostream* os) {
  *os << value.attribute << " with " << value.name << ": " << value.value;
}

class InlineStyleShorthandTest : public testing::TestWithParam<ShorthandCase> {};

TEST_P(InlineStyleShorthandTest, WrittenValueApplies) {
  const auto& [attribute, name, value, text] = GetParam();
  InlineStyle style(attribute);
  EXPECT_THAT(style.set(name, value, false), Eq(true));
  EXPECT_THAT(style.toText(), Eq(text));
}

INSTANTIATE_TEST_SUITE_P(
    Shorthands, InlineStyleShorthandTest,
    testing::Values(
        ShorthandCase{"font-size: 10px; fill: red", "font", "20px serif",
                      "fill: red; font: 20px serif;"},
        ShorthandCase{"font: 10px serif; font-kerning: none; font-size: 5px", "font", "20px serif",
                      "font: 20px serif;"},
        ShorthandCase{"line-height: 2 !important; fill: red", "font", "20px serif",
                      "fill: red; font: 20px serif;"},
        ShorthandCase{"marker: none; marker-mid: none; fill: red", "marker", "none",
                      "marker: none; fill: red;"},
        ShorthandCase{"mask-image: none; mask-size: auto", "mask", "none", "mask: none;"},
        ShorthandCase{"text-decoration-color: red; text-decoration-line: overline",
                      "text-decoration", "underline", "text-decoration: underline;"},
        ShorthandCase{"baseline-shift: 1px; alignment-baseline: middle", "vertical-align",
                      "baseline", "vertical-align: baseline;"},
        ShorthandCase{"white-space-collapse: preserve; fill: red", "white-space", "nowrap",
                      "fill: red; white-space: nowrap;"},
        ShorthandCase{"font-variant-caps: small-caps; fill: red", "font-variant", "normal",
                      "fill: red; font-variant: normal;"},
        ShorthandCase{"font-variant-caps: small-caps", "font", "20px serif", "font: 20px serif;"},
        ShorthandCase{"text-emphasis-color: red; text-emphasis-style: dot", "text-emphasis",
                      "open circle", "text-emphasis: open circle;"},
        ShorthandCase{"text-emphasis-position: under", "text-emphasis", "dot",
                      "text-emphasis-position: under; text-emphasis: dot;"},
        ShorthandCase{"text-underline-offset: 2px", "text-decoration", "underline",
                      "text-underline-offset: 2px; text-decoration: underline;"},
        ShorthandCase{"text-orientation: upright", "glyph-orientation-vertical", "auto",
                      "glyph-orientation-vertical: auto;"}));

INSTANTIATE_TEST_SUITE_P(
    LonghandsAfterShorthand, InlineStyleShorthandTest,
    testing::Values(ShorthandCase{"font-size: 5px; font: 20px serif", "font-size", "10px",
                                  "font: 20px serif; font-size: 10px;"},
                    ShorthandCase{"font: 20px serif; font-size: 5px; fill: red", "font-size",
                                  "10px", "font: 20px serif; font-size: 10px; fill: red;"},
                    ShorthandCase{"font: 20px serif; fill: red", "font-size", "10px",
                                  "font: 20px serif; fill: red; font-size: 10px;"},
                    ShorthandCase{"white-space-collapse: collapse; white-space: pre",
                                  "white-space-collapse", "discard",
                                  "white-space: pre; white-space-collapse: discard;"},
                    ShorthandCase{"text-emphasis-color: red; text-emphasis: dot",
                                  "text-emphasis-color", "blue",
                                  "text-emphasis: dot; text-emphasis-color: blue;"},
                    ShorthandCase{"overflow-wrap: normal; word-wrap: normal", "overflow-wrap",
                                  "anywhere", "word-wrap: normal; overflow-wrap: anywhere;"}));

INSTANTIATE_TEST_SUITE_P(Removed, InlineStyleShorthandTest,
                         testing::Values(ShorthandCase{"font-size: 10px; fill: red", "font", "",
                                                       "fill: red;"},
                                         ShorthandCase{"marker: none; marker-mid: none; fill: red",
                                                       "marker", "", "fill: red;"}));

TEST(InlineStyleTest, InvalidShorthandChangesNothing) {
  InlineStyle style("font-size: 10px; fill: red");
  EXPECT_THAT(style.set("font", "bogus", false), Eq(false));
  EXPECT_THAT(style.toText(), Eq("font-size: 10px; fill: red;"));
}

TEST(InlineStyleTest, OnlyTheEmptyStringRemovesAProperty) {
  InlineStyle style("fill: red; --a: 1; font-family: a; stroke-dasharray: 1");
  EXPECT_FALSE(style.set("font-family", " ", false));
  EXPECT_FALSE(style.set("stroke-dasharray", " ", false));
  EXPECT_TRUE(style.set("fill", "", false));
  EXPECT_THAT(style.toText(), Eq("--a: 1; font-family: a; stroke-dasharray: 1;"));
}

TEST(InlineStyleTest, CustomPropertyCanHaveABlankValue) {
  InlineStyle style("--a: 1; fill: red");
  EXPECT_TRUE(style.set("--a", " ", false));
  EXPECT_THAT(style.toText(), Eq("--a: ; fill: red;"));
  EXPECT_THAT(InlineStyle(style.toText()).toText(), Eq(style.toText()));
}

TEST(InlineStyleTest, RejectsNamesThatAreNotProperties) {
  InlineStyle style("");
  EXPECT_FALSE(style.set("not-a-property", "1", false));
  EXPECT_FALSE(style.set("", "1", false));
  EXPECT_FALSE(style.set("fill:red;stroke", "red", false));
  EXPECT_THAT(style.toText(), Eq(""));
}

TEST(InlineStyleTest, ScriptNames) {
  EXPECT_THAT(ScriptNameOfProperty("fill"), Eq("fill"));
  EXPECT_THAT(ScriptNameOfProperty("stroke-width"), Eq("strokeWidth"));
  EXPECT_THAT(ScriptNameOfProperty("marker-mid"), Eq("markerMid"));
}

}  // namespace
}  // namespace donner::script
