#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/OptionalTestUtils.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/tests/ParserTestUtils.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

using testing::AllOf;
using testing::DoubleNear;
using testing::Field;
using testing::Gt;
using testing::Not;
using testing::Pointwise;
using testing::SizeIs;

namespace donner::svg {
namespace {

/// Public DOM geometry of one UTF-16 code unit of a text element.
struct CharacterGeometry {
  Vector2d start;
  Vector2d end;
  double rotation = 0.0;

  friend std::ostream& operator<<(std::ostream& os, const CharacterGeometry& value) {
    return os << "{start " << value.start << ", end " << value.end << ", rotation "
              << value.rotation << "}";
  }
};

MATCHER(SameCharacterGeometry, "") {
  const auto& [actual, expected] = arg;
  return testing::ExplainMatchResult(
      AllOf(Field("start", &CharacterGeometry::start,
                  Vector2Near(expected.start.x, expected.start.y)),
            Field("end", &CharacterGeometry::end, Vector2Near(expected.end.x, expected.end.y)),
            Field("rotation", &CharacterGeometry::rotation, DoubleNear(expected.rotation, 1e-6))),
      actual, result_listener);
}

/// Lay out a `text` element in the default face and return the geometry of each of its characters.
/// @param style CSS declarations of the `text` element.
/// @param attributes Attributes of the `text` element.
/// @param content Markup inside the `text` element, which may refer to the path `#p`.
std::vector<CharacterGeometry> LayoutText(std::string_view style, std::string_view attributes,
                                          std::string_view content) {
  SVGDocument document = instantiateSubtree(
      "<path id='p' d='M10 150H400'/><text id='t' font-size='20' style='" + std::string(style) +
      "' " + std::string(attributes) + ">" + std::string(content) + "</text>");
  const auto element = document.querySelector("#t");
  if (!element) {
    ADD_FAILURE() << "The fixture has no text element";
    return {};
  }
  const auto text = element->cast<SVGTextElement>();
  std::vector<CharacterGeometry> result;
  for (std::size_t index = 0; index < static_cast<std::size_t>(text.getNumberOfChars()); ++index) {
    result.push_back({ValueOrTestFailure(text.getStartPositionOfChar(index)),
                      ValueOrTestFailure(text.getEndPositionOfChar(index)),
                      ValueOrTestFailure(text.getRotationOfChar(index))});
  }
  return result;
}

/// Auto-wrapped markup that carries positioning, and the same markup without the ignored part.
struct IgnoredPositionCase {
  std::string_view name;
  std::string_view style;
  std::string_view attributes;
  std::string_view content;
  std::string_view equivalentAttributes;
  std::string_view equivalentContent;

  friend std::ostream& operator<<(std::ostream& os, const IgnoredPositionCase& value) {
    return os << value.name;
  }
};

class WrappedTextIgnoredPositionTest : public testing::TestWithParam<IgnoredPositionCase> {};

TEST_P(WrappedTextIgnoredPositionTest, MatchesTheSameTextWithoutThem) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const IgnoredPositionCase& input = GetParam();
  const auto expected =
      LayoutText(input.style, input.equivalentAttributes, input.equivalentContent);
  ASSERT_THAT(expected, SizeIs(Gt(1u)));

  EXPECT_THAT(LayoutText(input.style, input.attributes, input.content),
              Pointwise(SameCharacterGeometry(), expected));
}

INSTANTIATE_TEST_SUITE_P(
    AutoWrapped, WrappedTextIgnoredPositionTest,
    testing::Values(
        IgnoredPositionCase{"LaterAbsolutePosition", "inline-size:60px", "x='10' y='20'",
                            "AAA <tspan x='200' y='300'>BBB</tspan> CCC", "x='10' y='20'",
                            "AAA <tspan>BBB</tspan> CCC"},
        IgnoredPositionCase{"LaterAbsolutePositionWithMiddleAnchor",
                            "inline-size:60px;text-anchor:middle", "x='100' y='20'",
                            "AAA <tspan x='200' y='300'>BBB</tspan> CCC", "x='100' y='20'",
                            "AAA <tspan>BBB</tspan> CCC"},
        IgnoredPositionCase{"RestOfThePositionLists", "inline-size:60px",
                            "x='10 50 90 130 170' y='20 40 60'", "AAA BBB CCC", "x='10' y='20'",
                            "AAA BBB CCC"},
        IgnoredPositionCase{"RelativePositionFromTheFirstCharacter", "inline-size:60px",
                            "x='10' y='20' dx='7 5 3' dy='9 1'", "AAA BBB CCC", "x='10' y='20'",
                            "AAA BBB CCC"},
        IgnoredPositionCase{"LaterRelativePosition", "inline-size:60px", "x='10' y='20'",
                            "AAA <tspan dx='15' dy='25'>BBB</tspan> CCC", "x='10' y='20'",
                            "AAA <tspan>BBB</tspan> CCC"},
        IgnoredPositionCase{"Rotation", "inline-size:60px", "x='10' y='20' rotate='30 45'",
                            "AAA BBB CCC", "x='10' y='20'", "AAA BBB CCC"},
        IgnoredPositionCase{"TextThatFitsOnOneLine", "inline-size:1000px", "x='10' y='20'",
                            "AAA <tspan x='200' y='300' dx='5' rotate='30'>BBB</tspan>",
                            "x='10' y='20'", "AAA <tspan>BBB</tspan>"},
        IgnoredPositionCase{"PreformattedLines", "inline-size:1000px;white-space:pre",
                            "x='10' y='20'", "AAA&#10;<tspan x='200' y='300'>BBB</tspan>",
                            "x='10' y='20'", "AAA&#10;<tspan>BBB</tspan>"},
        IgnoredPositionCase{"VerticalRl", "inline-size:60px;writing-mode:vertical-rl",
                            "x='200' y='20' dx='4' dy='6' rotate='30'",
                            "AAA <tspan x='100' y='300'>BBB</tspan> CCC", "x='200' y='20'",
                            "AAA <tspan>BBB</tspan> CCC"},
        IgnoredPositionCase{"VerticalLr", "inline-size:60px;writing-mode:vertical-lr",
                            "x='20' y='20' dx='4' dy='6' rotate='30'",
                            "AAA <tspan x='100' y='300'>BBB</tspan> CCC", "x='20' y='20'",
                            "AAA <tspan>BBB</tspan> CCC"},
        IgnoredPositionCase{"SupplementaryCharacters", "inline-size:60px",
                            "x='10 50 90' y='20' rotate='0 45'",
                            "&#x1F600;<tspan x='200'>&#x1F601; B</tspan>", "x='10' y='20'",
                            "&#x1F600;<tspan>&#x1F601; B</tspan>"},
        IgnoredPositionCase{"FlatTextAfterAPath", "inline-size:300px", "",
                            "<textPath href='#p'>AAA</textPath><tspan x='20' y='300'>BBB</tspan>",
                            "", "<textPath href='#p'>AAA</textPath><tspan>BBB</tspan>"}),
    [](const testing::TestParamInfo<IgnoredPositionCase>& info) {
      return std::string(info.param.name);
    });

TEST(SVGWrappedTextTest, FirstRenderedCharacterSetsTheInitialPosition) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto expected =
      LayoutText("inline-size:60px", "x='30' y='40'", "<tspan>AAA</tspan> BBB CCC");
  ASSERT_THAT(expected, SizeIs(11));
  EXPECT_THAT(expected.front().start, Vector2Near(30, 40));
  EXPECT_THAT(expected.back().start.y, Gt(expected.front().start.y));

  EXPECT_THAT(LayoutText("inline-size:60px", "x='10' y='20'",
                         "<tspan x='30 80' y='40 90'>AAA</tspan> BBB CCC"),
              Pointwise(SameCharacterGeometry(), expected));
  EXPECT_THAT(LayoutText("inline-size:60px", "",
                         "<tspan style='display:none'>ZZ</tspan>"
                         "<tspan x='30' y='40'>AAA</tspan> BBB CCC"),
              Pointwise(SameCharacterGeometry(), expected));
}

TEST(SVGWrappedTextTest, TextOnAPathKeepsItsPositioning) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kPositioned =
      "<textPath href='#p'>AA<tspan dx='20' dy='-5' rotate='30'>BB</tspan></textPath>";
  const auto expected = LayoutText("", "", kPositioned);
  ASSERT_THAT(expected, SizeIs(4));
  ASSERT_THAT(LayoutText("", "", "<textPath href='#p'>AA<tspan>BB</tspan></textPath>"),
              Not(Pointwise(SameCharacterGeometry(), expected)));

  EXPECT_THAT(LayoutText("inline-size:300px", "", kPositioned),
              Pointwise(SameCharacterGeometry(), expected));
}

TEST(SVGWrappedTextTest, ZeroInlineSizeKeepsPositioning) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kPositioned =
      "AAA <tspan x='200' y='300' dx='5' rotate='30'>BBB</tspan>";
  const auto expected = LayoutText("", "x='10' y='20'", kPositioned);
  ASSERT_THAT(expected, SizeIs(7));
  EXPECT_THAT(expected[4].start, Vector2Near(205, 300));

  EXPECT_THAT(LayoutText("inline-size:0", "x='10' y='20'", kPositioned),
              Pointwise(SameCharacterGeometry(), expected));
}

/// Number of UTF-16 code units on each line when text wraps at every opportunity, because no
/// character fits the measure. The result does not depend on the advances of the font.
std::vector<std::size_t> LineLengths(std::string_view style, std::string_view content) {
  constexpr double kMinimumLineDistance = 10.0;
  const auto characters =
      LayoutText("inline-size:1px;" + std::string(style), "x='200' y='20'", content);
  const bool vertical = style.find("vertical") != std::string_view::npos;
  const auto blockPosition = [vertical](const CharacterGeometry& character) {
    return vertical ? character.start.x : character.start.y;
  };
  std::vector<std::size_t> result;
  for (std::size_t index = 0; index < characters.size(); ++index) {
    if (index == 0 || std::abs(blockPosition(characters[index]) -
                               blockPosition(characters[index - 1])) > kMinimumLineDistance) {
      result.push_back(0);
    }
    ++result.back();
  }
  return result;
}

struct LineBreakCase {
  std::string_view name;
  std::string_view style;
  std::string_view content;
  std::vector<std::size_t> lineLengths;

  friend std::ostream& operator<<(std::ostream& os, const LineBreakCase& value) {
    return os << value.name;
  }
};

class WrappedTextLineBreakTest : public testing::TestWithParam<LineBreakCase> {};

TEST_P(WrappedTextLineBreakTest, BreaksOnlyAtOpportunities) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  EXPECT_THAT(LineLengths(GetParam().style, GetParam().content),
              testing::ElementsAreArray(GetParam().lineLengths));
}

INSTANTIATE_TEST_SUITE_P(
    AutoWrapped, WrappedTextLineBreakTest,
    testing::Values(
        LineBreakCase{"Words", "", "one two", {4, 3}},
        LineBreakCase{"Ideographs", "", "漢字かな", {1, 1, 1, 1}},
        LineBreakCase{"IdeographsVerticalRl", "writing-mode:vertical-rl", "漢字。漢", {1, 2, 1}},
        LineBreakCase{"IdeographsVerticalLr", "writing-mode:vertical-lr", "漢字。漢", {1, 2, 1}},
        LineBreakCase{"SupplementaryIdeographs", "", "&#x20000;&#x20001;。", {2, 3}},
        LineBreakCase{"ClosingPunctuation", "", "漢字。漢", {1, 2, 1}},
        LineBreakCase{"BracketedText", "", "漢「字」漢", {1, 3, 1}},
        LineBreakCase{"NoBreakSpaceBetweenIdeographs", "", "漢&#xA0;字漢", {3, 1}},
        LineBreakCase{"NoBreakSpaceBetweenWords", "", "a&#xA0;b c", {4, 1}},
        LineBreakCase{"WordJoiner", "", "漢&#x2060;字漢", {3, 1}},
        LineBreakCase{"ZeroWidthSpace", "", "ab&#x200B;cd", {3, 2}},
        LineBreakCase{"Hyphen", "", "ab-cd", {3, 2}},
        LineBreakCase{"SoftHyphen", "", "ab&#xAD;cd", {3, 2}},
        LineBreakCase{"SpaceBeforeExclamationMark", "", "foo !", {4, 1}},
        LineBreakCase{"SpaceBeforeSlash", "", "check /etc", {6, 1, 3}},
        LineBreakCase{"SpaceBeforeIdeographicFullStop", "", "漢 。", {2, 1}},
        LineBreakCase{"TabBeforePunctuation", "white-space:pre-wrap", "a&#9;!", {2, 1}},
        LineBreakCase{"SpaceBeforeSpanWithPunctuation", "", "a <tspan>!</tspan>", {2, 1}},
        LineBreakCase{"SpaceBeforeZeroWidthSpace", "", "a &#x200B;b", {3, 1}},
        LineBreakCase{"SpaceBeforeWordJoiner", "", "a &#x2060;b", {4}},
        LineBreakCase{"ThaiLetters", "", "ภาษา", {1, 1, 1, 1}},
        LineBreakCase{"ThaiMarksStayWithTheirBase", "", "ที่นี่", {3, 3}},
        LineBreakCase{"ThaiPunctuation", "", "กข! abc", {1, 3, 3}},
        LineBreakCase{"ThaiWordJoiner", "", "ก&#x2060;ข", {3}},
        LineBreakCase{"LaoLetters", "", "ລາວ", {1, 1, 1}},
        LineBreakCase{"KhmerSubscriptConsonant", "", "ខ្មែរ", {4, 1}},
        LineBreakCase{"MyanmarVowelSignStaysWithItsBase", "", "မြန်မာ", {2, 2, 2}},
        LineBreakCase{"SpanBoundaryAllowsABreak", "", "漢<tspan>字</tspan>漢", {1, 1, 1}},
        LineBreakCase{"SpanBoundaryForbidsABreak", "", "漢字<tspan>。</tspan>漢", {1, 2, 1}},
        LineBreakCase{
            "HiddenSpanIsIgnored", "", "漢<tspan style='display:none'>字</tspan>。漢", {2, 1}},
        LineBreakCase{
            "NowrapSpan", "", "漢<tspan style='white-space:nowrap'>字漢</tspan>字", {1, 2, 1}},
        LineBreakCase{"Nowrap", "white-space:nowrap", "漢字 漢", {4}},
        LineBreakCase{"Pre", "white-space:pre", "漢字 漢", {4}},
        LineBreakCase{"PreWrapSpaces", "white-space:pre-wrap", "漢  字", {3, 1}},
        LineBreakCase{"BreakSpaces", "white-space:break-spaces", "漢  字", {2, 1, 1}},
        LineBreakCase{"PreLine", "white-space:pre-line", "漢字&#10;漢", {1, 2, 1}},
        LineBreakCase{"UntransformedLetters", "", "ABC", {3}},
        LineBreakCase{"FullWidthLetters", "text-transform:full-width", "ABC", {1, 1, 1}},
        LineBreakCase{"OverflowWrapNormal", "overflow-wrap:normal", "abc漢", {3, 1}},
        LineBreakCase{"OverflowWrapAnywhere", "overflow-wrap:anywhere", "abc漢", {1, 1, 1, 1}}),
    [](const testing::TestParamInfo<LineBreakCase>& info) { return std::string(info.param.name); });

}  // namespace
}  // namespace donner::svg
