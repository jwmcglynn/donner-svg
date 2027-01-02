#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Utf8.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/OptionalTestUtils.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/tests/ParserTestUtils.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

using testing::DoubleNear;
using testing::ElementsAre;
using testing::Gt;
using testing::Pair;

namespace donner::svg {
namespace {

/// Replace every letter from `A` to `V` that is outside tags and character references with a Hebrew
/// letter, so that a test shows right-to-left text as capitals and stays readable in any editor.
std::string WithHebrewCapitals(std::string_view markup) {
  std::string result;
  char closing = 0;
  for (const char ch : markup) {
    if (closing == 0 && (ch == '<' || ch == '&')) {
      closing = ch == '<' ? '>' : ';';
    } else if (ch == closing) {
      closing = 0;
    }
    if (closing == 0 && ch >= 'A' && ch <= 'V') {
      Utf8::Append(static_cast<char32_t>(0x05D0 + (ch - 'A')), std::back_inserter(result));
    } else {
      result.push_back(ch);
    }
  }
  return result;
}

/// The advance cell of one character, from the public DOM geometry of a text element.
struct Cell {
  Vector2d start;
  Vector2d end;
};

/// The public geometry of the characters of one text element.
struct TextGeometry {
  std::vector<Cell> cells;
  bool vertical = false;
  /// Whether vertical lines stack from right to left.
  bool leftwardLines = false;

  /// The smaller and larger inline edge of the characters from \p first to \p first + \p count.
  std::pair<double, double> inlineSpan(std::size_t first, std::size_t count) const {
    std::vector<double> edges;
    for (std::size_t index = first; index < std::min(first + count, cells.size()); ++index) {
      edges.push_back(vertical ? cells[index].start.y : cells[index].start.x);
      edges.push_back(vertical ? cells[index].end.y : cells[index].end.x);
    }
    if (edges.empty()) {
      ADD_FAILURE() << "No characters at " << first;
      return {};
    }
    const auto [minimum, maximum] = std::minmax_element(edges.begin(), edges.end());
    return {*minimum, *maximum};
  }

  double inlineLength(std::size_t first, std::size_t count) const {
    const auto [minimum, maximum] = inlineSpan(first, count);
    return maximum - minimum;
  }

  double inlineCenter(std::size_t index) const {
    const auto [minimum, maximum] = inlineSpan(index, 1);
    return (minimum + maximum) / 2.0;
  }

  /// The characters of each line, from left to right (from top to bottom in vertical text), named
  /// by the letters of \p labels, one for each character. Lines are in block order and leave out
  /// spaces, whose place at a line end is not visible.
  std::vector<std::string> visualLines(std::string_view labels) const {
    EXPECT_THAT(cells, testing::SizeIs(labels.size()));
    struct Placed {
      double block;
      double center;
      char label;
    };
    std::vector<Placed> placed;
    for (std::size_t index = 0; index < std::min(labels.size(), cells.size()); ++index) {
      if (labels[index] != ' ') {
        const Vector2d start = cells[index].start;
        const double block = vertical ? (leftwardLines ? -start.x : start.x) : start.y;
        placed.push_back({block, inlineCenter(index), labels[index]});
      }
    }
    std::stable_sort(placed.begin(), placed.end(),
                     [](const Placed& a, const Placed& b) { return a.block < b.block; });
    std::vector<std::string> lines;
    for (std::size_t first = 0; first < placed.size();) {
      // Lines are a full line height apart, faces on one line only a baseline offset.
      std::size_t end = first + 1;
      while (end < placed.size() && placed[end].block - placed[end - 1].block < 10.0) {
        ++end;
      }
      std::stable_sort(placed.begin() + static_cast<std::ptrdiff_t>(first),
                       placed.begin() + static_cast<std::ptrdiff_t>(end),
                       [](const Placed& a, const Placed& b) { return a.center < b.center; });
      std::string& line = lines.emplace_back();
      for (; first < end; ++first) {
        line.push_back(placed[first].label);
      }
    }
    return lines;
  }
};

/// A document with the text element `#t` at 20px in the default face, with a horizontal path `#p`
/// and a closed path `#closed` available to its content.
/// @param attributes Attributes of the text element.
/// @param content Markup inside it. Capitals outside tags stand for Hebrew letters.
/// @param rules Style sheet of the document.
SVGDocument MakeTextDocument(std::string_view attributes, std::string_view content,
                             std::string_view rules = "") {
  return instantiateSubtree(
      "<style>" + std::string(rules) +
      "</style><path id='p' d='M100 150H400'/><path id='closed' d='M100 150H200V250H100Z'/>"
      "<g style='font-size:20px;line-height:24px'><text id='t' " +
      std::string(attributes) + ">" + WithHebrewCapitals(content) + "</text></g>");
}

/// Lay out the text element of \ref MakeTextDocument.
TextGeometry LayOut(std::string_view attributes, std::string_view content,
                    std::string_view rules = "") {
  SVGDocument document = MakeTextDocument(attributes, content, rules);
  const auto element = document.querySelector("#t");
  if (!element) {
    ADD_FAILURE() << "The fixture has no text element";
    return {};
  }
  const auto text = element->cast<SVGTextElement>();
  TextGeometry result;
  result.vertical = attributes.find("vertical-") != std::string_view::npos ||
                    attributes.find("sideways-") != std::string_view::npos;
  result.leftwardLines = attributes.find("s-rl") != std::string_view::npos ||
                         attributes.find("l-rl") != std::string_view::npos;
  for (std::size_t index = 0; index < static_cast<std::size_t>(text.getNumberOfChars()); ++index) {
    result.cells.push_back({ValueOrTestFailure(text.getStartPositionOfChar(index)),
                            ValueOrTestFailure(text.getEndPositionOfChar(index))});
  }
  return result;
}

/// A `style` attribute that wraps text at \p measure and a tolerance less than any letter.
std::string WrapStyle(double measure, std::string_view declarations = "") {
  EXPECT_THAT(measure, Gt(1.0)) << "the measured text has advances";
  return "style='inline-size:" + std::to_string(measure + 1.0) + "px;" + std::string(declarations) +
         "'";
}

/// Text whose `::first-line` has twice the font size and a line height of 60px, next to the same
/// lines without a pseudo-element. The first line has room for the next word in the smaller font
/// only, so that word may not move up when it loses the style of the first line.
struct LargerFirstLine {
  static constexpr std::string_view kFirst = "AB cd";
  static constexpr std::string_view kRest = "EF gh IJ kl MN op ab CD";

  TextGeometry text;   //!< Both parts with a space between them.
  TextGeometry first;  //!< The first line on its own, in the larger font.
  TextGeometry rest;   //!< The other lines on their own.

  /// @param layOut Lays out text from its attributes, its content and a style sheet.
  template <typename LayOutText>
  static LargerFirstLine Make(const LayOutText& layOut, const std::string& attributes) {
    const std::string content = std::string(kFirst) + " " + std::string(kRest);
    const TextGeometry natural = layOut(attributes, content, "");
    const std::string style = attributes + " " +
                              WrapStyle(natural.inlineLength(0, kFirst.size()) * 2.0 +
                                        natural.inlineLength(kFirst.size() + 1, 2) * 1.5);
    return {layOut(style, content, "#t::first-line { font-size: 40px; line-height: 60px; }"),
            layOut(attributes + " style='font-size:40px'", kFirst, ""), layOut(style, kRest, "")};
  }

  /// Expects the lines of \ref text at the inline positions of the lines on their own, and the
  /// second line at \p distance from the first, in both axes.
  void expectSameLines(const Vector2d& distance) const {
    ASSERT_THAT(text.cells, testing::SizeIs(kFirst.size() + 1 + kRest.size()));
    ASSERT_THAT(rest.visualLines(kRest), testing::SizeIs(Gt(1u))) << "the rest has several lines";
    for (std::size_t index = 0; index < kFirst.size(); ++index) {
      SCOPED_TRACE(testing::Message() << "character " << index << " of the first line");
      const auto [begin, end] = first.inlineSpan(index, 1);
      EXPECT_THAT(text.inlineSpan(index, 1), Pair(DoubleNear(begin, 1e-3), DoubleNear(end, 1e-3)));
    }
    for (std::size_t index = 0; index < kRest.size(); ++index) {
      if (kRest[index] == ' ') {
        continue;
      }
      SCOPED_TRACE(testing::Message() << "character " << index << " of the other lines");
      const Cell& actual = text.cells[kFirst.size() + 1 + index];
      const Cell& expected = rest.cells[index];
      EXPECT_THAT(actual.start.x, DoubleNear(expected.start.x + distance.x, 1e-3));
      EXPECT_THAT(actual.start.y, DoubleNear(expected.start.y + distance.y, 1e-3));
      EXPECT_THAT(actual.end.x, DoubleNear(expected.end.x + distance.x, 1e-3));
      EXPECT_THAT(actual.end.y, DoubleNear(expected.end.y + distance.y, 1e-3));
    }
  }
};

/// A vertical `writing-mode`. Lines run from top to bottom, or are mirrored to do so.
class DownwardVerticalBidiTest : public testing::TestWithParam<std::string_view> {
protected:
  static TextGeometry layOut(std::string_view attributes, std::string_view content,
                             std::string_view rules = "") {
    TextGeometry result = LayOut(
        "writing-mode='" + std::string(GetParam()) + "' x='200' y='100' " + std::string(attributes),
        content, rules);
    if (GetParam() == "sideways-lr") {
      // These lines run from bottom to top. Mirror them at the start of the text.
      for (Cell& cell : result.cells) {
        cell.start.y = 200.0 - cell.start.y;
        cell.end.y = 200.0 - cell.end.y;
      }
    }
    return result;
  }
};

TEST_P(DownwardVerticalBidiTest, RtlTextStartsAtItsLowerEdge) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto [ltrTop, ltrBottom] = layOut("", "ab").inlineSpan(0, 2);
  ASSERT_THAT(ltrBottom - ltrTop, Gt(1.0)) << "the letters have advances";
  EXPECT_THAT(ltrTop, DoubleNear(100.0, 1e-6));

  EXPECT_THAT(layOut("direction='rtl'", "ab").inlineSpan(0, 2).second, DoubleNear(100.0, 1e-6))
      << "`start` is the lower edge";
  EXPECT_THAT(layOut("direction='rtl' text-anchor='end'", "ab").inlineSpan(0, 2).first,
              DoubleNear(100.0, 1e-6))
      << "`end` is the upper edge";
  const auto [top, bottom] = layOut("direction='rtl' text-anchor='middle'", "ab").inlineSpan(0, 2);
  EXPECT_THAT((top + bottom) / 2.0, DoubleNear(100.0, 1e-6));
}

TEST_P(DownwardVerticalBidiTest, RtlBaseOrdersRunsFromTheBottom) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  EXPECT_THAT(layOut("", "ab CD").visualLines("ab CD"), ElementsAre("abDC"));
  EXPECT_THAT(layOut("direction='rtl'", "ab CD").visualLines("ab CD"), ElementsAre("DCab"));
}

TEST_P(DownwardVerticalBidiTest, RtlChunkWithoutAbsoluteYContinuesUpward) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const TextGeometry rtl = layOut("direction='rtl'", "ab<tspan x='150'>cd</tspan>");
  EXPECT_THAT(rtl.inlineSpan(0, 2).second, DoubleNear(100.0, 1e-6));
  EXPECT_THAT(rtl.inlineSpan(2, 2).second, DoubleNear(rtl.inlineSpan(0, 2).first, 1e-6))
      << "cd ends where the rtl pen left ab";

  const TextGeometry ltr = layOut("", "ab<tspan x='150'>cd</tspan>");
  EXPECT_THAT(ltr.inlineSpan(2, 2).first, DoubleNear(ltr.inlineSpan(0, 2).second, 1e-6));
}

TEST_P(DownwardVerticalBidiTest, UnicodeBidiAppliesToVerticalLines) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  EXPECT_THAT(layOut("direction='rtl' unicode-bidi='bidi-override'", "abc").visualLines("abc"),
              ElementsAre("cba"));
  EXPECT_THAT(layOut("", "ab<tspan direction='rtl' unicode-bidi='bidi-override'>cd</tspan>ef")
                  .visualLines("abcdef"),
              ElementsAre("abdcef"));
  // The detected direction of the paragraph replaces `direction` for its anchor.
  EXPECT_THAT(layOut("unicode-bidi='plaintext'", "AB").inlineSpan(0, 2).second,
              DoubleNear(100.0, 1e-6));
  EXPECT_THAT(layOut("direction='rtl' unicode-bidi='plaintext'", "ab").inlineSpan(0, 2).first,
              DoubleNear(100.0, 1e-6));
}

TEST_P(DownwardVerticalBidiTest, WrappedLinesAreOrderedOnTheirOwn) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const std::string style = WrapStyle(layOut("", "ab AB ab AB").inlineLength(0, 5));
  EXPECT_THAT(layOut(style, "ab AB ab AB").visualLines("ab CD ef GH"), ElementsAre("abDC", "efHG"));

  const TextGeometry rtl = layOut("direction='rtl' " + style, "ab AB ab AB");
  EXPECT_THAT(rtl.visualLines("ab CD ef GH"), ElementsAre("DCab", "HGef"));
  EXPECT_THAT(rtl.inlineSpan(0, 5).second, DoubleNear(100.0, 1e-6));
  EXPECT_THAT(rtl.inlineSpan(6, 5).second, DoubleNear(100.0, 1e-6));
}

TEST_P(DownwardVerticalBidiTest, FirstLineStyleEndsAtTheLogicalBreak) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string attributes : {"", "direction='rtl'"}) {
    SCOPED_TRACE(attributes);
    const LargerFirstLine lines = LargerFirstLine::Make(layOut, attributes);
    lines.expectSameLines(Vector2d(lines.text.leftwardLines ? -60.0 : 60.0, 0.0));
  }
}

TEST_P(DownwardVerticalBidiTest, TextLengthKeepsTheVisualOrder) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string adjust : {"spacing", "spacingAndGlyphs"}) {
    SCOPED_TRACE(adjust);
    const std::string length = "textLength='200' lengthAdjust='" + adjust + "'";
    const TextGeometry ltr = layOut(length, "ab CD");
    EXPECT_THAT(ltr.visualLines("ab CD"), ElementsAre("abDC"));
    EXPECT_THAT(ltr.inlineSpan(0, 5), Pair(DoubleNear(100.0, 1e-6), DoubleNear(300.0, 1e-6)));

    const TextGeometry rtl = layOut("direction='rtl' " + length, "ab CD");
    EXPECT_THAT(rtl.visualLines("ab CD"), ElementsAre("DCab"));
    EXPECT_THAT(rtl.inlineSpan(0, 5), Pair(DoubleNear(-100.0, 1e-6), DoubleNear(100.0, 1e-6)));
  }
}

TEST_P(DownwardVerticalBidiTest, TextLengthMovesTheChunkAfterAnAbsoluteX) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string adjust : {"spacing", "spacingAndGlyphs"}) {
    SCOPED_TRACE(adjust);
    // An absolute x starts a chunk and keeps the inline position.
    const TextGeometry text =
        layOut("textLength='200' lengthAdjust='" + adjust + "'", "ab<tspan x='150'>CD</tspan>");
    EXPECT_THAT(text.inlineSpan(0, 4), Pair(DoubleNear(100.0, 1e-6), DoubleNear(300.0, 1e-6)));
    EXPECT_THAT(text.inlineCenter(3), testing::Lt(text.inlineCenter(2))) << "D is above C";
  }
}

INSTANTIATE_TEST_SUITE_P(Modes, DownwardVerticalBidiTest,
                         testing::Values("vertical-rl", "vertical-lr", "sideways-rl",
                                         "sideways-lr"),
                         [](const testing::TestParamInfo<std::string_view>& info) {
                           std::string name(info.param);
                           std::replace(name.begin(), name.end(), '-', '_');
                           return name;
                         });

TEST(SVGBidiTextTests, UprightTextIsLeftToRight) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto layOut = [](std::string_view attributes, std::string_view content) {
    return LayOut("writing-mode='vertical-rl' x='200' y='100' " + std::string(attributes), content);
  };
  constexpr std::string_view kUpright = "text-orientation='upright'";
  EXPECT_THAT(layOut(kUpright, "ABC").visualLines("ABC"), ElementsAre("ABC"));

  // The used `direction` is `ltr`, so the anchor stays at the top edge.
  EXPECT_THAT(layOut("direction='rtl' " + std::string(kUpright), "ab").inlineSpan(0, 2),
              Pair(DoubleNear(layOut(kUpright, "ab").inlineSpan(0, 2).first, 1e-6),
                   DoubleNear(layOut(kUpright, "ab").inlineSpan(0, 2).second, 1e-6)));

  // Only the box that is upright changes: the sideways letters after it still run upward. The
  // reported cell of an upright letter starts at its glyph origin, below the start of its advance,
  // so this compares advances and not the cells of the two orientations.
  const TextGeometry mixed = layOut("", "<tspan text-orientation='upright'>AB</tspan>CD");
  ASSERT_THAT(mixed.cells, testing::SizeIs(4));
  EXPECT_THAT(mixed.inlineCenter(0), testing::Lt(mixed.inlineCenter(1)));
  EXPECT_THAT(mixed.inlineCenter(3), testing::Lt(mixed.inlineCenter(2)));
  EXPECT_THAT(mixed.inlineSpan(2, 2).first, DoubleNear(100.0 + mixed.inlineLength(0, 2), 1e-6))
      << "D starts where the upright letters end";
}

TEST(SVGBidiTextTests, RtlTextOnAnOpenPathRunsTowardThePathStart) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // `startOffset` 100 is x 200 on the path.
  const auto layOut = [](std::string_view attributes) {
    return LayOut(attributes, "<textPath href='#p' startOffset='100'>ab</textPath>")
        .inlineSpan(0, 2);
  };
  ASSERT_THAT(layOut("").first, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(layOut("direction='rtl'").second, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(layOut("direction='rtl' text-anchor='end'").first, DoubleNear(200.0, 1e-6));
  const auto [left, right] = layOut("direction='rtl' text-anchor='middle'");
  EXPECT_THAT((left + right) / 2.0, DoubleNear(200.0, 1e-6));
}

TEST(SVGBidiTextTests, PlaintextOnAPathAnchorsInTheDetectedDirection) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto layOut = [](std::string_view attributes, std::string_view content) {
    return LayOut("unicode-bidi='plaintext' " + std::string(attributes),
                  "<textPath href='#p' startOffset='100'>" + std::string(content) + "</textPath>")
        .inlineSpan(0, 2);
  };
  EXPECT_THAT(layOut("", "AB").second, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(layOut("direction='rtl'", "ab").first, DoubleNear(200.0, 1e-6));
}

TEST(SVGBidiTextTests, RtlTextOnAClosedPathEndsAtItsStart) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // The path starts at (100, 150), and its last side runs up to that point from (100, 250).
  const TextGeometry text = LayOut("direction='rtl'", "<textPath href='#closed'>ab</textPath>");
  ASSERT_THAT(text.cells, testing::SizeIs(2));
  EXPECT_THAT(text.cells[1].end, Vector2Near(100.0, 150.0));
  EXPECT_THAT(text.cells[0].start.x, DoubleNear(100.0, 1e-6));
  EXPECT_THAT(text.cells[0].start.y, Gt(text.cells[1].start.y));
  EXPECT_THAT(text.cells[1].start.y, Gt(150.0));
}

TEST(SVGBidiTextTests, TextBesideAPathIsReordered) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // The path is at y 150 and ends at (400, 150).
  const auto layOut = [](std::string_view attributes) {
    return LayOut("x='50' y='40' " + std::string(attributes),
                  "ab CD<textPath href='#p'>EF</textPath>GH ij");
  };
  EXPECT_THAT(layOut("").visualLines("ab CDEFGH ij"), ElementsAre("abDC", "FEHGij"));
  EXPECT_THAT(layOut("direction='rtl'").inlineSpan(0, 5).second, DoubleNear(50.0, 1e-6))
      << "the text before the path anchors on its own";
}

TEST(SVGBidiTextTests, FirstCharacterAfterAPathStartsAtThePathEnd) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // SVG 2 places the first character after the path in logical order, here `G`, whose cell starts
  // at its right edge.
  const TextGeometry text = LayOut("x='50' y='40'", "<textPath href='#p'>ab</textPath>GH ij");
  EXPECT_THAT(text.cells[2].end, Vector2Near(400.0, 150.0));
  EXPECT_THAT(text.cells[3].start.x, DoubleNear(400.0, 1e-6)) << "H is left of G";
}

TEST(SVGBidiTextTests, ShiftsAroundAPathMatchLeftToRightText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // An absolute y keeps the flat pen's x, which passes the text on the path. The trailing capital
  // letter turns on reordering without changing the text before it.
  const auto layOut = [](std::string_view tail) {
    return LayOut(
        "x='50' y='40' dx='3'",
        "ab<textPath href='#p'><tspan dx='5' dy='7'>cd</tspan></textPath><tspan y='80' dx='11'>ef" +
            std::string(tail) + "</tspan>");
  };
  const TextGeometry plain = layOut("");
  const TextGeometry mixed = layOut("G");
  ASSERT_THAT(plain.cells, testing::SizeIs(6));
  ASSERT_THAT(mixed.cells, testing::SizeIs(7));
  for (std::size_t index = 0; index < plain.cells.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_THAT(mixed.cells[index].start,
                Vector2Near(plain.cells[index].start.x, plain.cells[index].start.y));
  }
}

TEST(SVGBidiTextTests, TextLengthIncludesTextOnAPathAndBesideIt) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent = "ab CD<textPath href='#p'>EF</textPath>GH ij";
  // The text before the path, on the path and after it.
  const auto lengths = [](const TextGeometry& text) {
    return std::vector<double>{text.inlineLength(0, 5), text.inlineLength(5, 2),
                               text.inlineLength(7, 5)};
  };
  const std::vector<double> natural = lengths(LayOut("x='50' y='40'", kContent));
  const double total = natural[0] + natural[1] + natural[2];
  ASSERT_THAT(total, Gt(1.0)) << "the letters have advances";
  const TextGeometry scaled = LayOut("x='50' y='40' lengthAdjust='spacingAndGlyphs' textLength='" +
                                         std::to_string(2.0 * total) + "'",
                                     kContent);
  EXPECT_THAT(scaled.visualLines("ab CDEFGH ij"), ElementsAre("abDC", "FEHGij"));
  EXPECT_THAT(lengths(scaled),
              ElementsAre(DoubleNear(2.0 * natural[0], 1e-3), DoubleNear(2.0 * natural[1], 1e-3),
                          DoubleNear(2.0 * natural[2], 1e-3)));
  EXPECT_THAT(LayOut("x='50' y='40' textLength='" + std::to_string(2.0 * total) + "'", kContent)
                  .visualLines("ab CDEFGH ij"),
              ElementsAre("abDC", "FEHGij"));
}

TEST(SVGBidiTextTests, NestedTextLengthMayBeSplitByReordering) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // The child holds `b` and `C`, and `D` lies between them.
  constexpr std::string_view kContent = "a<tspan textLength='90'>bC</tspan>De";
  const TextGeometry child = LayOut("x='50' y='40'", kContent);
  EXPECT_THAT(child.visualLines("abCDe"), ElementsAre("abDCe"));
  EXPECT_THAT(child.inlineLength(1, 2), DoubleNear(90.0, 1e-6));

  const auto check = [&](std::string_view attributes, std::string_view content) {
    for (const std::string adjust : {"spacing", "spacingAndGlyphs"}) {
      SCOPED_TRACE(testing::Message() << content << ": " << adjust);
      const TextGeometry nested = LayOut(
          std::string(attributes) + " textLength='250' lengthAdjust='" + adjust + "'", content);
      EXPECT_THAT(nested.visualLines("abCDe"), ElementsAre("abDCe"));
      EXPECT_THAT(nested.inlineSpan(0, 5), Pair(DoubleNear(100.0, 1e-6), DoubleNear(350.0, 1e-6)));
    }
  };
  check("x='100' y='40'", kContent);
  check("", "<textPath href='#p'>" + std::string(kContent) + "</textPath>");
}

TEST(SVGBidiTextTests, SplitTextLengthKeepsTheSpacingOfOtherText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // The child holds `b` and `C`, and the spaced letters `D` and `E` lie between them.
  const auto layOut = [](std::string_view length) {
    return LayOut("x='50' y='40'", "a<tspan " + std::string(length) +
                                       ">bC</tspan><tspan letter-spacing='5'>DE</tspan>f");
  };
  const TextGeometry natural = layOut("");
  const TextGeometry adjusted = layOut("textLength='90' lengthAdjust='spacingAndGlyphs'");
  EXPECT_THAT(adjusted.visualLines("abCDEf"), ElementsAre("abEDCf"));
  EXPECT_THAT(adjusted.inlineLength(1, 2), DoubleNear(90.0, 1e-6));
  EXPECT_THAT(adjusted.inlineLength(3, 2), DoubleNear(natural.inlineLength(3, 2), 1e-6))
      << "the distance between D and E";
  EXPECT_THAT(adjusted.inlineSpan(2, 1).first - adjusted.inlineSpan(3, 1).second,
              DoubleNear(natural.inlineSpan(2, 1).first - natural.inlineSpan(3, 1).second, 1e-6))
      << "the distance between D and C";
}

TEST(SVGBidiTextTests, NestedTextLengthMayMoveBackward) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // The shift moves the Hebrew letters of the child back over its first letter.
  constexpr std::string_view kContent = "ab<tspan textLength='90' dx='0 -3'>cDE</tspan> f";
  for (const std::string adjust : {"spacing", "spacingAndGlyphs"}) {
    SCOPED_TRACE(adjust);
    const TextGeometry text =
        LayOut("x='50' y='40' textLength='250' lengthAdjust='" + adjust + "'", kContent);
    EXPECT_THAT(text.visualLines("abcDE f"), ElementsAre("abcEDf"));
    EXPECT_THAT(text.inlineLength(2, 3), DoubleNear(90.0, 1e-6)) << "the parent keeps the child";
    EXPECT_THAT(text.inlineSpan(0, 7), Pair(DoubleNear(50.0, 1e-6), DoubleNear(300.0, 1e-6)));
  }
}

TEST(SVGBidiTextTests, ShiftOfAnEarlierRtlChunkIsNotRepeated) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const TextGeometry text =
      LayOut("direction='rtl' x='200' y='20' dx='5'", "ab<tspan y='60'>cd</tspan>");
  EXPECT_THAT(text.inlineSpan(0, 2).second, DoubleNear(205.0, 1e-6));
  EXPECT_THAT(text.inlineSpan(2, 2).second, DoubleNear(text.inlineSpan(0, 2).first, 1e-6));
}

/// Lay out horizontal text whose first line starts at (200, 40).
TextGeometry LayOutLines(std::string_view attributes, std::string_view content,
                         std::string_view rules = "") {
  return LayOut("x='200' y='40' " + std::string(attributes), content, rules);
}

TEST(SVGBidiTextTests, WrappedLinesAreOrderedOnTheirOwn) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent = "ab AB ab AB";
  constexpr std::string_view kLabels = "ab CD ef GH";
  const std::string style = WrapStyle(LayOutLines("", kContent).inlineLength(0, 5));
  EXPECT_THAT(LayOutLines(style, kContent).visualLines(kLabels), ElementsAre("abDC", "efHG"));

  const TextGeometry rtl = LayOutLines("direction='rtl' " + style, kContent);
  EXPECT_THAT(rtl.visualLines(kLabels), ElementsAre("DCab", "HGef"));
  EXPECT_THAT(rtl.inlineSpan(0, 5).second, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(rtl.inlineSpan(6, 5).second, DoubleNear(200.0, 1e-6)) << "every line has the anchor";

  const TextGeometry end = LayOutLines("direction='rtl' text-anchor='end' " + style, kContent);
  EXPECT_THAT(end.inlineSpan(0, 5).first, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(end.inlineSpan(6, 5).first, DoubleNear(200.0, 1e-6));
}

TEST(SVGBidiTextTests, FirstLineStyleEndsAtTheLogicalBreak) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string attributes :
       {"", "direction='rtl'", "text-anchor='middle'", "direction='rtl' text-anchor='end'"}) {
    SCOPED_TRACE(attributes);
    LargerFirstLine::Make(LayOutLines, attributes).expectSameLines(Vector2d(0.0, 60.0));
  }
}

TEST(SVGBidiTextTests, PseudoElementColorsDoNotMoveWrappedText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kColors =
      "#t::first-line { fill: red; } #t::first-letter { fill: blue; }";
  for (const std::string attributes : {"", "direction='rtl'"}) {
    for (const std::string content :
         {"ab AB cd CD ef EF", "abCDEFGHij", "ABCDEFGH",
          "ab <tspan direction='rtl' unicode-bidi='bidi-override'>cdef ghij</tspan> kl"}) {
      SCOPED_TRACE(testing::Message() << attributes << ": " << content);
      const std::string style =
          attributes + " " +
          WrapStyle(LayOutLines("", content).inlineLength(0, 5), "overflow-wrap:anywhere");
      const TextGeometry expected = LayOutLines(style, content);
      const TextGeometry actual = LayOutLines(style, content, kColors);
      ASSERT_THAT(actual.cells, testing::SizeIs(expected.cells.size()));
      EXPECT_THAT(expected.cells.back().start.y, Gt(expected.cells.front().start.y));
      for (std::size_t index = 0; index < expected.cells.size(); ++index) {
        SCOPED_TRACE(index);
        const Cell& cell = expected.cells[index];
        EXPECT_THAT(actual.cells[index].start, Vector2Near(cell.start.x, cell.start.y));
        EXPECT_THAT(actual.cells[index].end, Vector2Near(cell.end.x, cell.end.y));
      }
    }
  }
}

TEST(SVGBidiTextTests, FirstLetterOfRtlTextIsTheLogicalFirstLetter) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent = "AB cd";
  const TextGeometry natural = LayOutLines("direction='rtl'", kContent);
  const TextGeometry styled =
      LayOutLines("direction='rtl'", kContent, "#t::first-letter { font-size: 40px; }");
  EXPECT_THAT(styled.visualLines(kContent), ElementsAre("cdBA"));
  EXPECT_THAT(
      styled.inlineSpan(0, 1),
      Pair(DoubleNear(200.0 - natural.inlineLength(0, 1) * 2.0, 1e-3), DoubleNear(200.0, 1e-3)));
  for (std::size_t index = 1; index < kContent.size(); ++index) {
    EXPECT_THAT(styled.inlineLength(index, 1), DoubleNear(natural.inlineLength(index, 1), 1e-3))
        << "character " << index;
  }
}

TEST(SVGBidiTextTests, RtlPhraseWrapsInLogicalOrder) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // On one line the second word is left of the first. The first line still gets the first word.
  const std::string style = WrapStyle(LayOutLines("", "AB AB").inlineLength(0, 2));
  EXPECT_THAT(LayOutLines("", "AB AB").visualLines("AB CD"), ElementsAre("DCBA"));
  EXPECT_THAT(LayOutLines(style, "AB AB").visualLines("AB CD"), ElementsAre("BA", "DC"));
}

TEST(SVGBidiTextTests, SupplementaryRtlTextWraps) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Cypriot letters are right to left and take two UTF-16 units each.
  constexpr std::string_view kContent = "&#x10800;&#x10801; ab";
  const std::string style = WrapStyle(LayOutLines("", kContent).inlineLength(0, 4));
  EXPECT_THAT(LayOutLines(style, kContent).visualLines("AABB ab"), ElementsAre("BBAA", "ab"));
}

TEST(SVGBidiTextTests, EmergencyBreakSplitsMixedTextInLogicalOrder) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const TextGeometry whole = LayOutLines("", "ABab");
  ASSERT_THAT(whole.visualLines("ABab"), ElementsAre("BAab"));
  const std::string style = WrapStyle(whole.inlineLength(0, 3), "overflow-wrap:anywhere");
  EXPECT_THAT(LayOutLines(style, "ABab").visualLines("ABab"), ElementsAre("BAa", "b"));
}

TEST(SVGBidiTextTests, InlineOverrideContinuesOnTheNextLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent =
      "ab<tspan direction='rtl' unicode-bidi='bidi-override'>cd cd</tspan>";
  const TextGeometry whole = LayOutLines("", kContent);
  const std::string style = WrapStyle(whole.inlineLength(0, 2) + whole.inlineLength(2, 2));
  EXPECT_THAT(whole.visualLines("abcd ef"), ElementsAre("abfedc"));
  EXPECT_THAT(LayOutLines(style, kContent).visualLines("abcd ef"), ElementsAre("abdc", "fe"));
}

TEST(SVGBidiTextTests, CharacterQueriesFollowTheWrappedLines) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent =
      "ab<tspan direction='rtl' unicode-bidi='bidi-override'>cd cd</tspan>";
  constexpr std::string_view kLabels = "abcd ef";
  const TextGeometry whole = LayOutLines("", kContent);
  const std::string attributes =
      "x='200' y='40' " + WrapStyle(whole.inlineLength(0, 2) + whole.inlineLength(2, 2));
  const TextGeometry wrapped = LayOut(attributes, kContent);
  ASSERT_THAT(wrapped.visualLines(kLabels), ElementsAre("abdc", "fe"));

  SVGDocument document = MakeTextDocument(attributes, kContent);
  const auto element = document.querySelector("#t");
  ASSERT_THAT(element, testing::Optional(testing::_));
  const auto text = element->cast<SVGTextElement>();
  for (std::size_t index = 0; index < kLabels.size(); ++index) {
    if (kLabels[index] != ' ') {
      const Box2d extent = ValueOrTestFailure(text.getExtentOfChar(index));
      EXPECT_THAT(text.getCharNumAtPosition((extent.topLeft + extent.bottomRight) * 0.5),
                  testing::Eq(static_cast<long>(index)));
    }
  }
  // Both sides of the override, the characters around the line break, and all of them.
  const std::vector<std::pair<std::size_t, std::size_t>> ranges = {{1, 2}, {3, 3}, {0, 7}};
  for (const auto& [first, count] : ranges) {
    double advances = 0.0;
    for (std::size_t index = first; index < first + count; ++index) {
      advances += wrapped.inlineLength(index, 1);
    }
    EXPECT_THAT(ValueOrTestFailure(text.getSubStringLength(first, count)),
                DoubleNear(advances, 1e-6))
        << "from " << first;
  }
}

TEST(SVGBidiTextTests, UnmatchedControlsAndALoneMarkWrap) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto lines = [](double measure, std::string_view content, std::string_view labels) {
    return LayOutLines(WrapStyle(measure), content).visualLines(labels);
  };
  const double words = LayOutLines("", "ab cd").inlineLength(0, 5);
  EXPECT_THAT(lines(words, "ab &#x202E;cd ef", "ab cd ef"), ElementsAre("abdc", "fe"))
      << "an open override lasts until the end of the paragraph";
  EXPECT_THAT(lines(LayOutLines("", "ab CD").inlineLength(0, 5), "ab&#x2069; CD ef", "ab CD ef"),
              ElementsAre("abDC", "ef"))
      << "an isolate that ends without a start has no effect";

  constexpr std::string_view kLoneMark = "&#x301;AB cd";
  EXPECT_THAT(lines(LayOutLines("", kLoneMark).inlineLength(0, 3), kLoneMark, " AB cd"),
              ElementsAre("BA", "cd"));
}

TEST(SVGBidiTextTests, IndentIsAtTheStartEdgeOfTheFirstRtlLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent = "ab AB ab AB";
  const double measure = LayOutLines("", kContent).inlineLength(0, 5);
  const TextGeometry text =
      LayOutLines("direction='rtl' " + WrapStyle(measure + 10.0, "text-indent:10px"), kContent);
  EXPECT_THAT(text.visualLines("ab CD ef GH"), ElementsAre("DCab", "HGef"));
  EXPECT_THAT(text.inlineSpan(0, 5).second, DoubleNear(190.0, 1e-6));
  EXPECT_THAT(text.inlineSpan(6, 5).second, DoubleNear(200.0, 1e-6));
}

TEST(SVGBidiTextTests, PreservedLineFeedSeparatesParagraphs) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent = "ab CD&#10;EF gh";
  constexpr std::string_view kLabels = "ab CD EF gh";
  EXPECT_THAT(LayOutLines("style='white-space:pre'", kContent).visualLines(kLabels),
              ElementsAre("abDC", "FEgh"));
  const TextGeometry rtl = LayOutLines("direction='rtl' style='white-space:pre'", kContent);
  EXPECT_THAT(rtl.visualLines(kLabels), ElementsAre("DCab", "ghFE"));
  EXPECT_THAT(rtl.inlineSpan(0, 5).second, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(rtl.inlineSpan(6, 5).second, DoubleNear(200.0, 1e-6));
}

TEST(SVGBidiTextTests, PlaintextDetectsTheDirectionAfterEachLineFeed) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const TextGeometry text =
      LayOutLines("unicode-bidi='plaintext' style='white-space:pre'", "ab&#10;CD&#10;ef");
  EXPECT_THAT(text.visualLines("ab CD ef"), ElementsAre("ab", "DC", "ef"));
  EXPECT_THAT(text.inlineSpan(0, 2).first, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(text.inlineSpan(3, 2).second, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(text.inlineSpan(6, 2).first, DoubleNear(200.0, 1e-6));
}

TEST(SVGBidiTextTests, PreservedTabSeparatesRtlText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kPre = "style='white-space:pre'";
  const double stop = LayOutLines(kPre, "&#9;B").inlineLength(0, 1);
  // The tab has the paragraph direction, so it keeps the words on both sides in that order.
  const TextGeometry ltr = LayOutLines(kPre, "A&#9;B");
  EXPECT_THAT(ltr.visualLines("A B"), ElementsAre("AB"));
  EXPECT_THAT(ltr.inlineSpan(2, 1).first, DoubleNear(200.0 + stop, 1e-6));

  const TextGeometry rtl = LayOutLines("direction='rtl' " + std::string(kPre), "A&#9;B");
  EXPECT_THAT(rtl.visualLines("A B"), ElementsAre("BA"));
  EXPECT_THAT(rtl.inlineSpan(0, 1).second, DoubleNear(200.0, 1e-6));
  EXPECT_THAT(rtl.inlineSpan(2, 1).second, DoubleNear(200.0 - stop, 1e-6));
}

TEST(SVGBidiTextTests, HebrewMaqafHasOwnPositionsAndBreaksPositionLists) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = MakeTextDocument("x='100' y='50'", "&#x5D0;&#x5BE;&#x5D1;");
  const auto element = document.querySelector("#t");
  ASSERT_THAT(element, testing::Optional(testing::_));
  const auto text = element->cast<SVGTextElement>();
  ASSERT_THAT(text.getNumberOfChars(), testing::Eq(3));

  const double alefWidth = ValueOrTestFailure(text.getSubStringLength(0, 1));
  const double maqafWidth = ValueOrTestFailure(text.getSubStringLength(1, 1));
  EXPECT_THAT(alefWidth, Gt(0.0));
  EXPECT_THAT(maqafWidth, Gt(0.0));

  const Vector2d start0 = ValueOrTestFailure(text.getStartPositionOfChar(0));
  const Vector2d end0 = ValueOrTestFailure(text.getEndPositionOfChar(0));
  const Vector2d start1 = ValueOrTestFailure(text.getStartPositionOfChar(1));
  const Vector2d end1 = ValueOrTestFailure(text.getEndPositionOfChar(1));
  const Vector2d start2 = ValueOrTestFailure(text.getStartPositionOfChar(2));
  EXPECT_THAT(end0, Vector2Near(start0.x - alefWidth, 50.0));
  EXPECT_THAT(start1, Vector2Near(end0.x, end0.y));
  EXPECT_THAT(end1, Vector2Near(start1.x - maqafWidth, 50.0));
  EXPECT_THAT(start2, Vector2Near(end1.x, end1.y));

  const TextGeometry positioned = LayOut("x='100 60 20' y='50'", "&#x5D0;&#x5BE;&#x5D1;");
  ASSERT_THAT(positioned.cells, testing::SizeIs(3));
  EXPECT_THAT(positioned.inlineSpan(0, 1).first, DoubleNear(100.0, 1e-6));
  EXPECT_THAT(positioned.inlineSpan(1, 1).first, DoubleNear(60.0, 1e-6));
  EXPECT_THAT(positioned.inlineSpan(2, 1).first, DoubleNear(20.0, 1e-6));
}

}  // namespace
}  // namespace donner::svg
