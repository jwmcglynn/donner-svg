/// @file
/// Baseline alignment, vertical orientation and letter spacing of parsed text, on both text
/// backends. Positions follow from Source Sans Pro's own metrics: 1000 units per em, ascent 1024,
/// descent -400, and a `BASE` table whose ideographic baseline is -170 and whose roman baseline
/// is 0. At `font-size: 100px` one unit is 0.1px.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/Runfiles.h"
#include "donner/css/FontFace.h"
#include "donner/svg/SVG.h"
#include "donner/svg/components/text/ComputedTextGeometryComponent.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/text/TextBackendFull.h"
#include "donner/svg/text/TextBackendSimple.h"
#include "donner/svg/text/TextEngine.h"

namespace donner::svg {
namespace {

using ::testing::DoubleNear;
using ::testing::ElementsAre;
using ::testing::Pair;
using ::testing::Pointwise;
using ::testing::SizeIs;

constexpr double kTolerance = 0.02;

constexpr std::string_view kSourceSans = "SourceSansPro-Regular.ttf";
constexpr std::string_view kMplus = "MPLUS1p-Regular.ttf";
constexpr std::string_view kAmiri = "Amiri-Regular.ttf";
constexpr std::string_view kTwemoji =
    "case-scoped/text/color-font/svg-font/TwitterColorEmoji.subset.ttf";

enum class Backend : uint8_t { Simple, Full };

/// Origin and rotation of a placed glyph.
struct Placement {
  Vector2d origin;
  double degrees = 0;

  friend std::ostream& operator<<(std::ostream& os, const Placement& value) {
    return os << value.origin << " rotated " << value.degrees;
  }
};

MATCHER_P(PlacedNear, tolerance, "") {
  const Placement& actual = std::get<0>(arg);
  const Placement& expected = std::get<1>(arg);
  *result_listener << "actual " << actual << ", expected " << expected;
  return (actual.origin - expected.origin).length() <= tolerance &&
         std::abs(actual.degrees - expected.degrees) <= 1e-6;
}

struct LaidOutText {
  std::vector<TextGlyph> glyphs;
  /// Start of every character with its rotation, then the end of every character.
  std::vector<Placement> characterEdges;
  /// Ink bounds of every character. Unlike the start position, they do not depend on the direction
  /// of the character or on the glyph origin of its orientation.
  std::vector<Box2d> characterInk;

  std::vector<Placement> placements() const {
    std::vector<Placement> result;
    for (const TextGlyph& glyph : glyphs) {
      result.push_back({Vector2d(glyph.xPosition, glyph.yPosition), glyph.rotateDegrees});
    }
    return result;
  }

  std::vector<int> glyphIndices() const {
    std::vector<int> result;
    for (const TextGlyph& glyph : glyphs) {
      result.push_back(glyph.glyphIndex);
    }
    return result;
  }

  std::vector<double> rotations() const {
    std::vector<double> result;
    for (const TextGlyph& glyph : glyphs) {
      result.push_back(glyph.rotateDegrees);
    }
    return result;
  }

  std::vector<double> yPositions() const {
    std::vector<double> result;
    for (const TextGlyph& glyph : glyphs) {
      result.push_back(glyph.yPosition);
    }
    return result;
  }
};

class TextBaselineOrientationTest : public testing::TestWithParam<Backend> {
protected:
  /// Lays out \p text, the first `<text>` element of a document, in \p fontFile.
  LaidOutText layout(std::string_view text, std::string_view fontFile = kSourceSans) const {
    const std::string source =
        "<svg xmlns='http://www.w3.org/2000/svg' width='800' height='800' font-family='Test Face'>"
        "<path id='line' d='M0 0H500'/>" +
        std::string(text) + "</svg>";
    ParseWarningSink warnings;
    auto parsed = parser::SVGParser::ParseSVG(source, warnings);
    if (parsed.hasError()) {
      ADD_FAILURE() << parsed.error();
      return {};
    }
    SVGDocument document = std::move(parsed).result();
    Registry& registry = document.registry();
    FontManager fonts(registry);
    addFace(fonts, fontFile);
    TextEngine engine(fonts, registry, makeBackend(fonts, registry));

    const EntityHandle root = document.querySelector("text")->unsafeEntityHandle();
    engine.prepareForElement(root, warnings);
    const auto& geometry = engine.ensureComputedTextGeometryComponent(root);
    LaidOutText result;
    for (const TextRun& run : geometry.runs) {
      result.glyphs.insert(result.glyphs.end(), run.glyphs.begin(), run.glyphs.end());
    }
    for (const auto& character : geometry.characters) {
      result.characterEdges.push_back({character.startPosition, character.rotation});
      result.characterInk.push_back(character.extent);
    }
    for (const auto& character : geometry.characters) {
      result.characterEdges.push_back({character.endPosition, character.rotation});
    }
    return result;
  }

private:
  static std::unique_ptr<TextBackend> makeBackend(FontManager& fonts, Registry& registry) {
    if (GetParam() == Backend::Full) {
      return std::make_unique<TextBackendFull>(fonts, registry);
    }
    return std::make_unique<TextBackendSimple>(fonts, registry);
  }

  static void addFace(FontManager& fonts, std::string_view fontFile) {
    const std::string path = Runfiles::instance().Rlocation("third_party/resvg-test-suite/fonts/" +
                                                            std::string(fontFile));
    std::ifstream input(path, std::ios::binary);
    auto data = std::make_shared<const std::vector<uint8_t>>(std::istreambuf_iterator<char>(input),
                                                             std::istreambuf_iterator<char>());
    ASSERT_THAT(*data, testing::Not(testing::IsEmpty())) << path;

    css::FontFaceSource source;
    source.kind = css::FontFaceSource::Kind::Data;
    source.payload = std::move(data);
    source.trusted = true;
    css::FontFace face;
    face.familyName = "Test Face";
    face.sources.push_back(std::move(source));
    fonts.addFontFace(face);
  }
};

INSTANTIATE_TEST_SUITE_P(Backends, TextBaselineOrientationTest,
                         testing::Values(Backend::Simple, Backend::Full), [](const auto& info) {
                           return info.param == Backend::Full ? "Full" : "Simple";
                         });

TEST_P(TextBaselineOrientationTest, IdeographicBaselineComesFromTheFont) {
  EXPECT_THAT(layout("<text font-size='100' dominant-baseline='ideographic'>A</text>").yPositions(),
              ElementsAre(DoubleNear(-17.0, kTolerance)));
  EXPECT_THAT(layout("<text font-size='100'><tspan alignment-baseline='ideographic'>A</tspan>"
                     "</text>")
                  .yPositions(),
              ElementsAre(DoubleNear(-17.0, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, CentralBaselineIsHalfAnEmAboveTheIdeographicOne) {
  EXPECT_THAT(layout("<text font-size='100' dominant-baseline='central'>A</text>").yPositions(),
              ElementsAre(DoubleNear(33.0, kTolerance)));
  EXPECT_THAT(layout("<text font-size='100'><tspan alignment-baseline='central'>A</tspan></text>")
                  .yPositions(),
              ElementsAre(DoubleNear(33.0, kTolerance)));
}

/// Text of `A` at 100px, whose line spans [-102.4, 40], followed by a 50px `b`.
std::string LineRelativeText(std::string_view shift) {
  return "<text font-size='100'>A<tspan font-size='50' baseline-shift='" + std::string(shift) +
         "'>b</tspan></text>";
}

TEST_P(TextBaselineOrientationTest, BaselineShiftTopAlignsWithTheLineOverEdge) {
  EXPECT_THAT(layout(LineRelativeText("top")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-51.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, BaselineShiftCenterAlignsWithTheLineCenter) {
  EXPECT_THAT(layout(LineRelativeText("center")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-15.6, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, BaselineShiftBottomAlignsWithTheLineUnderEdge) {
  EXPECT_THAT(layout(LineRelativeText("bottom")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(20.0, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, LineRelativeShiftMovesNestedContentAsOneUnit) {
  EXPECT_THAT(layout("<text font-size='100'>A<tspan font-size='50' baseline-shift='top'>b"
                     "<tspan font-size='20'>c</tspan></tspan></text>")
                  .yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-51.2, kTolerance),
                          DoubleNear(-51.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, TallLineRelativeContentGrowsTheLineAwayFromItsEdge) {
  const auto tall = [](std::string_view shift) {
    return "<text font-size='50'>a<tspan font-size='100' baseline-shift='" + std::string(shift) +
           "'>B</tspan></text>";
  };
  EXPECT_THAT(layout(tall("top")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(51.2, kTolerance)));
  EXPECT_THAT(layout(tall("bottom")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-20.0, kTolerance)));
  EXPECT_THAT(layout(tall("center")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(15.6, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, RelativePositionsKeepLineRelativeContentOnItsLine) {
  EXPECT_THAT(
      layout("<text font-size='100'>A<tspan dy='30' font-size='50' baseline-shift='top'>b</tspan>"
             "</text>")
          .yPositions(),
      ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-21.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, LineRelativeShiftAppliesOnATextPath) {
  EXPECT_THAT(layout("<text font-size='100'><textPath href='#line'>A<tspan font-size='50' "
                     "baseline-shift='top'>b</tspan></textPath></text>")
                  .yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-51.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, LineRelativeShiftMeasuresVerticalLinesFromTheCentralBaseline) {
  const auto x = [&](std::string_view shift) {
    const auto text = layout(
        "<text font-size='100' writing-mode='vertical-rl'>A<tspan font-size='50' baseline-shift='" +
        std::string(shift) + "'>b</tspan></text>");
    return text.glyphs.size() == 2 ? text.glyphs[1].xPosition : NAN;
  };
  // Relative to the central baseline the line spans [-73, 69.4] and `b` spans [-36.5, 34.7].
  const double unshifted = x("0");
  EXPECT_THAT(x("top") - unshifted, DoubleNear(34.7, kTolerance));
  EXPECT_THAT(x("bottom") - unshifted, DoubleNear(-36.5, kTolerance));
}

TEST_P(TextBaselineOrientationTest, MixedOrientationFollowsTheUnicodeProperty) {
  // U+00A9 and U+2460 are upright (U); U+FF71 and U+2190 are rotated (R).
  EXPECT_THAT(layout("<text font-size='20' writing-mode='vertical-rl'>&#xA9;&#x2460;&#xFF71;"
                     "&#x2190;</text>",
                     kMplus)
                  .rotations(),
              ElementsAre(0.0, 0.0, 90.0, 90.0));
}

TEST_P(TextBaselineOrientationTest, BracketsRotateWithoutAVerticalAlternate) {
  // U+300C is `Tr`. The font has a `vert` alternate for it, which only the full backend applies.
  const double expected = GetParam() == Backend::Full ? 0.0 : 90.0;
  EXPECT_THAT(
      layout("<text font-size='20' writing-mode='vertical-rl'>&#x300C;</text>", kMplus).rotations(),
      ElementsAre(expected));
}

TEST_P(TextBaselineOrientationTest, RightToLeftRunsReverseWhetherOrNotTheirBracketsRotate) {
  // U+202E overrides the direction of the text up to U+202C. Only the full backend has upright
  // brackets here. The second text has an upright character between them on both backends.
  for (const auto& [middle, middleName] :
       {std::pair{std::string_view("A"), std::string_view("A")},
        std::pair{std::string_view("&#x65E5;"), std::string_view("U+65E5")}}) {
    SCOPED_TRACE(middleName);
    const auto text = layout("<text font-size='20' writing-mode='vertical-rl'>&#x202E;&#x3008;" +
                                 std::string(middle) + "&#x3009;&#x202C;</text>",
                             kMplus);
    ASSERT_THAT(text.characterInk, SizeIs(3));
    std::vector<std::pair<double, std::string_view>> topToBottom;
    for (const std::string_view name :
         {std::string_view("U+3008"), middleName, std::string_view("U+3009")}) {
      const Box2d& ink = text.characterInk[topToBottom.size()];
      topToBottom.emplace_back((ink.topLeft.y + ink.bottomRight.y) / 2, name);
    }
    std::sort(topToBottom.begin(), topToBottom.end());
    EXPECT_THAT(topToBottom, ElementsAre(Pair(testing::_, "U+3009"), Pair(testing::_, middleName),
                                         Pair(testing::_, "U+3008")));
  }
}

/// Text content and attributes that `sideways-*` lays out like horizontal text.
struct SidewaysCase {
  std::string_view attributes;
  std::string_view content;
};

constexpr SidewaysCase kSidewaysCases[] = {
    {"", "AVAT"},
    {"text-orientation='upright'", "AVAT"},
    {"text-anchor='middle'", "AVAT"},
    {"text-anchor='end'", "AVAT"},
    {"letter-spacing='7'", "AVAT"},
    {"textLength='400'", "AVAT"},
    {"textLength='400' lengthAdjust='spacingAndGlyphs'", "AVAT"},
    {"dominant-baseline='hanging'", "AVAT"},
    {"dominant-baseline='central'", "AVAT"},
    {"", "A<tspan fill='red'>V</tspan>AT"},
    {"", "A<tspan font-size='50' baseline-shift='super'>V</tspan>T"},
    {"", "A<tspan font-size='50' baseline-shift='top'>V</tspan>T"},
    {"", "A<tspan font-size='50' baseline-shift='bottom'>V</tspan>T"},
};

/// Lays out horizontal text at the origin and maps every placement with \p map.
template <typename Map>
std::vector<Placement> MapPlacements(std::vector<Placement> placements, const Map& map) {
  for (Placement& placement : placements) {
    placement = map(placement);
  }
  return placements;
}

TEST_P(TextBaselineOrientationTest, SidewaysRlIsHorizontalTextTurnedClockwise) {
  const auto turn = [](const Placement& from) {
    return Placement{Vector2d(300 - from.origin.y, 200 + from.origin.x), from.degrees + 90};
  };
  for (const auto& [attributes, content] : kSidewaysCases) {
    SCOPED_TRACE(std::string(attributes) + " " + std::string(content));
    const std::string rest =
        " font-size='100' " + std::string(attributes) + ">" + std::string(content) + "</text>";
    const auto horizontal = layout("<text" + rest);
    const auto sideways = layout("<text x='300' y='200' writing-mode='sideways-rl'" + rest);
    EXPECT_THAT(sideways.placements(),
                Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.placements(), turn)));
    EXPECT_THAT(sideways.characterEdges,
                Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.characterEdges, turn)));
  }
}

TEST_P(TextBaselineOrientationTest, SidewaysLrIsHorizontalTextTurnedCounterclockwise) {
  const auto turn = [](const Placement& from) {
    return Placement{Vector2d(300 + from.origin.y, 200 - from.origin.x), from.degrees - 90};
  };
  for (const auto& [attributes, content] : kSidewaysCases) {
    SCOPED_TRACE(std::string(attributes) + " " + std::string(content));
    const std::string rest =
        " font-size='100' " + std::string(attributes) + ">" + std::string(content) + "</text>";
    const auto horizontal = layout("<text" + rest);
    const auto sideways = layout("<text x='300' y='200' writing-mode='sideways-lr'" + rest);
    EXPECT_THAT(sideways.placements(),
                Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.placements(), turn)));
    EXPECT_THAT(sideways.characterEdges,
                Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.characterEdges, turn)));
  }
}

/// Text over several lines, or with a line start or a span boundary inside a word. Each line of
/// `sideways-*` text must have the glyphs, anchor and indent of the same line of horizontal text.
constexpr SidewaysCase kSidewaysLineCases[] = {
    {"style='inline-size:250px'", "AVAT To AV"},
    {"style='inline-size:250px' text-anchor='middle'", "AVAT To AV"},
    {"style='inline-size:250px' text-anchor='end'", "AVAT To AV"},
    {"style='inline-size:250px;line-height:150px'", "AVAT To AV"},
    {"style='inline-size:300px;text-indent:60px'", "AVAT To AV"},
    {"style='inline-size:300px;text-indent:60px' text-anchor='middle'", "AVAT To AV"},
    {"style='inline-size:300px;text-indent:60px' text-anchor='end'", "AVAT To AV"},
    {"style='inline-size:250px;text-indent:-60px' text-anchor='middle'", "AVAT To AV"},
    {"style='inline-size:300px;letter-spacing:7px;word-spacing:20px'", "AVAT To AV"},
    {"style='white-space:pre'", "AV&#10;To&#9;A&#10;AVAT"},
    {"style='white-space:pre' text-anchor='end'", "AV&#10;To&#9;A&#10;AVAT"},
    {"style='white-space:pre;inline-size:500px;text-indent:60px' text-anchor='middle'",
     "AV&#10;To&#9;A&#10;AVAT"},
    {"style='white-space:pre-wrap;inline-size:250px' text-anchor='middle'", "AV  To   AVAT"},
    {"style='white-space:break-spaces;inline-size:250px' text-anchor='end'", "AV  To   AVAT"},
    {"style='overflow-wrap:anywhere;inline-size:150px'", "AVATAVAT To"},
    {"style='overflow-wrap:anywhere;inline-size:150px;text-indent:40px' text-anchor='middle'",
     "AVATAVAT To"},
    {"style='overflow-wrap:anywhere;inline-size:150px'", "To AV<tspan>ATAV</tspan>AT"},
    {"style='inline-size:250px' text-anchor='middle'",
     "AV A<tspan fill='red'>V</tspan>AT <tspan font-size='50'>To</tspan> AV"},
    {"style='inline-size:250px'", "AV A<tspan style='text-orientation:upright'>V</tspan>AT To AV"},
    {"style='inline-size:250px'",
     "AVAT <tspan font-size='50' baseline-shift='top'>To</tspan> AVAT"},
    {"style='inline-size:250px' dominant-baseline='hanging'", "AVAT To AV"},
};

/// Spans and per-character attributes on one line that `sideways-*` lays out like horizontal text.
constexpr SidewaysCase kSidewaysSpanCases[] = {
    {"", "A<tspan style='text-orientation:upright'>V</tspan>AT"},
    {"style='text-orientation:upright'", "A<tspan style='text-orientation:mixed'>V</tspan>AT"},
    {"", "of<tspan fill='red'>f</tspan><tspan style='text-orientation:upright'>i</tspan>ce"},
    {"text-anchor='middle'", "A<tspan textLength='200'>VA</tspan>T"},
    {"", "A<tspan textLength='200' lengthAdjust='spacingAndGlyphs'>VA</tspan>T"},
    {"rotate='30'", "AVA"},
};

/// A `sideways-*` mode and how it turns horizontal text about the origin.
struct SidewaysTurn {
  std::string_view mode;
  double clockwise;  //!< 1 for a clockwise quarter turn, -1 for a counterclockwise one.

  /// Where \p from ends up in text at (300, 200).
  Placement operator()(const Placement& from) const {
    return {Vector2d(300 - clockwise * from.origin.y, 200 + clockwise * from.origin.x),
            from.degrees + clockwise * 90};
  }
};

constexpr SidewaysTurn kSidewaysTurns[] = {{"sideways-rl", 1}, {"sideways-lr", -1}};

/// Expects \p sideways to have the glyphs and character edges of \p horizontal, turned.
void ExpectTurned(const LaidOutText& sideways, const LaidOutText& horizontal,
                  const SidewaysTurn& turn) {
  EXPECT_THAT(sideways.glyphIndices(), testing::ElementsAreArray(horizontal.glyphIndices()));
  EXPECT_THAT(sideways.placements(),
              Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.placements(), turn)));
  EXPECT_THAT(sideways.characterEdges,
              Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.characterEdges, turn)));
}

TEST_P(TextBaselineOrientationTest, SidewaysLinesAreHorizontalLinesTurned) {
  for (const auto& [attributes, content] : kSidewaysLineCases) {
    SCOPED_TRACE(std::string(attributes) + " " + std::string(content));
    const std::string rest =
        " font-size='100' " + std::string(attributes) + ">" + std::string(content) + "</text>";
    const auto horizontal = layout("<text" + rest);
    // The case covers more than one line.
    ASSERT_THAT(horizontal.yPositions(), testing::Contains(testing::Gt(100.0)));
    for (const SidewaysTurn& turn : kSidewaysTurns) {
      SCOPED_TRACE(turn.mode);
      ExpectTurned(
          layout("<text x='300' y='200' writing-mode='" + std::string(turn.mode) + "'" + rest),
          horizontal, turn);
    }
  }
}

TEST_P(TextBaselineOrientationTest, SidewaysSpansAreHorizontalSpansTurned) {
  for (const auto& [attributes, content] : kSidewaysSpanCases) {
    SCOPED_TRACE(std::string(attributes) + " " + std::string(content));
    const std::string rest =
        " font-size='100' " + std::string(attributes) + ">" + std::string(content) + "</text>";
    const auto horizontal = layout("<text" + rest);
    for (const SidewaysTurn& turn : kSidewaysTurns) {
      SCOPED_TRACE(turn.mode);
      ExpectTurned(
          layout("<text x='300' y='200' writing-mode='" + std::string(turn.mode) + "'" + rest),
          horizontal, turn);
    }
  }
}

TEST_P(TextBaselineOrientationTest, SidewaysLinesTurnAuthoredPositionsAndOffsets) {
  // Position attributes keep the document's axes, so each mode needs its own values to reach the
  // turned position.
  struct Case {
    std::string_view horizontal;
    std::string_view sidewaysRl;
    std::string_view sidewaysLr;
  };
  for (const Case& c : {Case{"dx='20' dy='30'", "dx='-30' dy='20'", "dx='30' dy='-20'"},
                        Case{"x='40'", "y='240'", "y='160'"}, Case{"y='250'", "x='50'", "x='550'"},
                        Case{"x='40' y='250'", "x='50' y='240'", "x='550' y='160'"}}) {
    for (const std::string_view anchor : {"start", "middle", "end"}) {
      SCOPED_TRACE(std::string(c.horizontal) + " " + std::string(anchor));
      const auto place = [&](std::string_view attributes, std::string_view position) {
        return layout("<text " + std::string(attributes) +
                      " font-size='100' style='inline-size:250px' text-anchor='" +
                      std::string(anchor) + "'>AV <tspan " + std::string(position) +
                      ">AT</tspan> To AV</text>");
      };
      const auto horizontal = place("", c.horizontal);
      ASSERT_THAT(horizontal.yPositions(), testing::Contains(testing::Gt(100.0)));
      for (const SidewaysTurn& turn : kSidewaysTurns) {
        SCOPED_TRACE(turn.mode);
        ExpectTurned(place("x='300' y='200' writing-mode='" + std::string(turn.mode) + "'",
                           turn.clockwise > 0 ? c.sidewaysRl : c.sidewaysLr),
                     horizontal, turn);
      }
    }
  }
}

TEST_P(TextBaselineOrientationTest, SidewaysTextKeepsAuthoredPositions) {
  const auto place = [&](std::string_view mode) {
    return layout("<text font-size='100' x='30 60' y='300 250' writing-mode='" + std::string(mode) +
                  "'>AV</text>")
        .placements();
  };
  EXPECT_THAT(place("sideways-rl"),
              Pointwise(PlacedNear(kTolerance),
                        std::vector<Placement>{{Vector2d(30, 300), 90}, {Vector2d(60, 250), 90}}));
  EXPECT_THAT(place("sideways-lr"),
              Pointwise(PlacedNear(kTolerance), std::vector<Placement>{{Vector2d(30, 300), -90},
                                                                       {Vector2d(60, 250), -90}}));
}

TEST_P(TextBaselineOrientationTest, SidewaysOffsetsMoveAlongDocumentAxes) {
  for (const std::string_view mode : {"sideways-rl", "sideways-lr"}) {
    SCOPED_TRACE(mode);
    const auto place = [&](std::string_view offsets) {
      return layout("<text font-size='100' x='30' y='300' writing-mode='" + std::string(mode) +
                    "'>A<tspan " + std::string(offsets) + ">V</tspan></text>")
          .placements();
    };
    const auto moved = MapPlacements(place("dx='0' dy='0'"), [](Placement from) {
      if (from.origin.y != 300) {
        from.origin += Vector2d(5, 11);
      }
      return from;
    });
    ASSERT_THAT(moved, SizeIs(2));
    EXPECT_THAT(std::abs(moved.front().degrees), DoubleNear(90.0, 1e-6));
    EXPECT_THAT(place("dx='5' dy='11'"), Pointwise(PlacedNear(kTolerance), moved));
  }
}

/// Only the full backend applies ligatures.
class TextLetterSpacingLigatureTest : public TextBaselineOrientationTest {};

INSTANTIATE_TEST_SUITE_P(FullBackend, TextLetterSpacingLigatureTest, testing::Values(Backend::Full),
                         [](const auto&) { return "Full"; });

TEST_P(TextLetterSpacingLigatureTest, SpacedCharactersDoNotFormOptionalLigatures) {
  const auto glyphs = [&](std::string_view attributes, std::string_view content) {
    return layout("<text font-size='20' " + std::string(attributes) + ">" + std::string(content) +
                      "</text>",
                  kAmiri)
        .glyphIndices();
  };
  EXPECT_THAT(glyphs("", "fi"), SizeIs(1));
  const auto spaced = glyphs("letter-spacing='2'", "fi");
  EXPECT_THAT(spaced, SizeIs(2));
  EXPECT_THAT(glyphs("letter-spacing='-1'", "fi"), testing::ElementsAreArray(spaced));
  EXPECT_THAT(glyphs("letter-spacing='2'", "f<tspan fill='red'>i</tspan>"),
              testing::ElementsAreArray(spaced));
}

TEST_P(TextLetterSpacingLigatureTest, SpacingKeepsEmojiSequencesWhole) {
  // A rainbow flag: U+1F3F3 U+200D U+1F308, which this font composes with `liga`.
  const auto glyphs = [&](std::string_view attributes) {
    return layout("<text font-size='20' " + std::string(attributes) +
                      ">&#x1F3F3;&#x200D;&#x1F308;</text>",
                  kTwemoji)
        .glyphIndices();
  };
  const auto normal = glyphs("");
  EXPECT_THAT(normal, SizeIs(1));
  EXPECT_THAT(glyphs("letter-spacing='2'"), testing::ElementsAreArray(normal));
}

}  // namespace
}  // namespace donner::svg
